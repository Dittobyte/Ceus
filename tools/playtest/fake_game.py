#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Tiny fake Ceus bridge server (Interface 2) for testing the playtest tools.

ONLY for testing tools/playtest/ without launching the real game.
Supports:
  - Levels: --lab=code, --lab=frozen:FILE, --lab (full), or --play (hidden)
  - Core commands: help, ping, state, log.tail, batch, quit
  - Lab commands: lab.reset, lab.info, lab.step, lab.pause, lab.run, lab.seed,
                  lab.save, lab.load, lab.freeze
  - Deterministic mock commands across code / frozen / full levels so scenarios
    and unit tests can exercise every runner feature end-to-end
  - Fault-injection flags/commands: crash, hang, drop, log-error, bad-value,
    out-of-order replies, result-too-large overflow, missing commands
"""
from __future__ import annotations

import argparse
import json
import os
import shlex
import socket
import sys
import threading
import time
from typing import Any

# Mirror bridge.py protocol limits
MAX_CMD_BYTES = 4095
MAX_RESULT_BYTES = 32768
MAX_BATCH_BYTES = 256 * 1024
MAX_BATCH_CMDS = 1024
MAX_BATCH_RESULT_BYTES = 4 * 1024 * 1024

LEVEL_NUM = {"code": 1, "frozen": 2, "full": 3}

FLAG_GAME_THREAD = 1
FLAG_ANY_THREAD = 2
FLAG_CHEAT = 4
FLAG_NEEDS_WORLD = 8
FLAG_NEEDS_TICKS = 16


def _cmd_spec(name: str, args: str, help_text: str, level: str, *, cheat: bool = False) -> dict[str, Any]:
    flags = FLAG_ANY_THREAD if level == "code" else FLAG_GAME_THREAD
    if cheat:
        flags |= FLAG_CHEAT
    if level == "frozen":
        flags |= FLAG_NEEDS_WORLD
    elif level == "full":
        flags |= FLAG_NEEDS_TICKS
    return {"name": name, "args": args, "help": help_text, "flags": flags, "level": level}


class FakeGameServer:
    """In-process or subprocess fake Ceus bridge server."""

    def __init__(
        self,
        *,
        port: int = 0,
        level: str = "code",
        log_path: str | None = None,
        echo_log: bool = False,
        max_result_bytes: int = MAX_RESULT_BYTES,
        max_batch_result_bytes: int = MAX_BATCH_RESULT_BYTES,
        faults: dict[str, Any] | None = None,
        disabled_commands: set[str] | None = None,
    ) -> None:
        if level not in LEVEL_NUM:
            raise ValueError(f"invalid level: {level!r}")
        self.requested_port = int(port)
        self.level = level
        self.log_path = log_path
        self.echo_log = bool(echo_log)
        self.max_result_bytes = int(max_result_bytes)
        self.max_batch_result_bytes = int(max_batch_result_bytes)
        self.faults: dict[str, Any] = dict(faults or {})
        self.disabled_commands: set[str] = set(disabled_commands or ())

        self.port = 0
        self._sock: socket.socket | None = None
        self._stop = threading.Event()
        self._thread: threading.Thread | None = None
        self._lock = threading.Lock()
        self._log_lines: list[str] = []
        self._log_file = None
        self.exit_code = 0
        self._reset_state()

    def _reset_state(self) -> None:
        self.tick = 0
        self.paused = self.level != "full"
        self.seed = 1
        self.phase = self.level if self.level in ("code", "frozen") else "field"
        self.area = "obsidian_fieldlands"
        self.pos = [100.0, 20.0, 300.0]
        self.bag: dict[str, int] = {"1": 5, "17": 10}
        self.time_hour = 12.0
        self.weather = "sunny"
        self.quests: dict[str, str] = {}
        self.battle_active = False
        self.battle_turns = 0
        self.spawned: list[dict[str, Any]] = []
        self.options_page = 0
        self.snapshots: dict[str, dict[str, Any]] = {}
        self.mods_loaded = self._scan_mods_env()

    @staticmethod
    def _scan_mods_env() -> list[str]:
        mods_dir = os.environ.get("CEUS_MODS_DIR", "")
        if not mods_dir or not os.path.isdir(mods_dir):
            return []
        names = []
        for entry in sorted(os.listdir(mods_dir)):
            if entry.startswith(".") or entry.startswith("_"):
                continue
            full = os.path.join(mods_dir, entry)
            if os.path.isdir(full) or entry.endswith((".pkmod", ".zip")):
                names.append(entry)
        return names

    def _snapshot_dict(self) -> dict[str, Any]:
        return {
            "tick": self.tick,
            "phase": self.phase,
            "area": self.area,
            "pos": list(self.pos),
            "bag": dict(self.bag),
            "time_hour": self.time_hour,
            "weather": self.weather,
            "quests": dict(self.quests),
            "battle_active": self.battle_active,
            "battle_turns": self.battle_turns,
            "spawned": [dict(s) for s in self.spawned],
            "options_page": self.options_page,
        }

    def _restore_dict(self, snap: dict[str, Any]) -> None:
        self.tick = snap["tick"]
        self.phase = snap["phase"]
        self.area = snap["area"]
        self.pos = list(snap["pos"])
        self.bag = dict(snap["bag"])
        self.time_hour = snap["time_hour"]
        self.weather = snap["weather"]
        self.quests = dict(snap["quests"])
        self.battle_active = snap["battle_active"]
        self.battle_turns = snap["battle_turns"]
        self.spawned = [dict(s) for s in snap["spawned"]]
        self.options_page = snap["options_page"]

    def log(self, line: str) -> None:
        with self._lock:
            self._log_lines.append(line)
            if self._log_file is not None:
                self._log_file.write(line + "\n")
                self._log_file.flush()
            elif self.echo_log:
                print(line, flush=True)

    def _all_specs(self) -> list[dict[str, Any]]:
        specs = [
            _cmd_spec("help", "", "List available commands", "code"),
            _cmd_spec("ping", "", "Respond with pong", "code"),
            _cmd_spec("state", "", "Current game phase, area, and tick", "code"),
            _cmd_spec("log.tail", "[N]", "Last N lines of the log", "code"),
            _cmd_spec("batch", "<json_list>", "Run multiple commands in one call", "code"),
            _cmd_spec("quit", "", "Exit cleanly with status 0", "code"),
            _cmd_spec("lab.reset", "", "Restore starting state between cases", "code"),
            _cmd_spec("lab.info", "", "Lab mode, ticks/s, and memory stats", "code"),
            _cmd_spec("lab.seed", "<N>", "Set deterministic RNG seed", "code"),
            _cmd_spec("lab.pause", "", "Pause virtual tick loop", "full"),
            _cmd_spec("lab.run", "", "Resume virtual tick loop", "full"),
            _cmd_spec("lab.step", "<N>", "Advance exactly N ticks", "full"),
            _cmd_spec("lab.speed", "<X>", "Set virtual tick speed", "full"),
            _cmd_spec("lab.save", "<NAME>", "Save in-memory snapshot", "frozen"),
            _cmd_spec("lab.load", "<NAME>", "Restore in-memory snapshot", "frozen"),
            _cmd_spec("lab.freeze", "<FILE>", "Write frozen world snapshot", "full"),
            # Level 1 (code): pure game-data/function test commands (matching runtime/console_game.c)
            _cmd_spec("data.species", "SPECIES [FORM]", "Look up base stats and catch rate", "code"),
            _cmd_spec("calc.stats", "SPECIES LEVEL [EFFORT NATURE FORM]", "Compute all six stats", "code"),
            _cmd_spec("calc.exp", "BASE ENEMY_LEVEL OWN_LEVEL [FOUGHT FRIENDSHIP CAP]", "Compute battle experience", "code"),
            _cmd_spec("calc.damage", "POWER LEVEL ATTACK DEFENCE [ATK_RANK DEF_RANK]", "Compute base move damage", "code"),
            _cmd_spec("calc.catch", "SPECIES LEVEL HP MAX_HP [BALL RANK STATUS]", "Compute wild capture chance", "code"),
            _cmd_spec("poke.stats", "<species> <level>", "Compute base/leveled stats", "code"),
            _cmd_spec("battle.damage", "<move> <attacker> <defender> [level]", "Compute move damage", "code"),
            _cmd_spec("item.info", "<item_id>", "Read item table entry", "code"),
            _cmd_spec("shop.list", "<shop_id>", "List shop inventory entries", "code"),
            _cmd_spec("drop.table", "<species>", "Read species drop table", "code"),
            _cmd_spec("poke.evo", "<species>", "Read species evolution entries", "code"),
            _cmd_spec("poke.catch_rate", "<species> <ball_id>", "Compute catch rate", "code"),
            _cmd_spec("text.get", "<bank> <label>", "Read localized message entry", "code"),
            _cmd_spec("script.check", "<script_id>", "Load and validate a script", "code"),
            _cmd_spec("mod.list", "", "List loaded mods", "code"),
            _cmd_spec("fake.big", "<bytes>", "Return a payload of N bytes (for overflow tests)", "code"),
            _cmd_spec("fake.fault", "<kind> [arg]", "Inject a fault (crash|hang|drop|log_error)", "code"),
            # Level 2 (frozen): managers & world objects
            _cmd_spec("player.pos", "", "Get player world coordinates", "frozen"),
            _cmd_spec("player.warp", "<x> <y> <z> [area]", "Move player to coordinates", "frozen", cheat=True),
            _cmd_spec("bag.give", "<item_id> <count>", "Add item to bag", "frozen", cheat=True),
            _cmd_spec("bag.count", "<item_id>", "Count item in bag", "frozen"),
            _cmd_spec("world.time", "[hour]", "Get or set time of day", "frozen", cheat=True),
            _cmd_spec("world.weather", "[name]", "Get or set area weather", "frozen", cheat=True),
            _cmd_spec("poke.spawn", "<species> [level]", "Spawn a species in the field", "frozen", cheat=True),
            # Level 3 (full): ticks, walking, menus, battles, quests, save/load
            _cmd_spec("input.press", "<button> [ticks]", "Press virtual controller button", "full"),
            _cmd_spec("input.stick", "<x> <y> <ticks>", "Hold virtual left stick", "full"),
            _cmd_spec("area.warp", "<area>", "Warp to a named area", "full", cheat=True),
            _cmd_spec("options.open", "[page]", "Open settings screen page", "full"),
            _cmd_spec("options.close", "", "Close settings screen", "full"),
            _cmd_spec("poke.catch", "<index>", "Attempt to catch spawned species", "full"),
            _cmd_spec("battle.start", "<species> [level]", "Start a wild battle", "full", cheat=True),
            _cmd_spec("battle.move", "<slot>", "Use a battle move slot", "full"),
            _cmd_spec("quest.start", "<quest_id>", "Start a quest", "full", cheat=True),
            _cmd_spec("quest.advance", "<quest_id>", "Advance a quest step", "full", cheat=True),
            _cmd_spec("quest.state", "<quest_id>", "Read quest state", "full"),
            _cmd_spec("save.write", "", "Save game to current save dir", "full"),
            _cmd_spec("save.reload", "", "Reload game from current save dir", "full"),
        ]
        return [s for s in specs if s["name"] not in self.disabled_commands]

    def _spec_map(self) -> dict[str, dict[str, Any]]:
        return {s["name"]: s for s in self._all_specs()}

    def start(self) -> int:
        """Bind and start serving on 127.0.0.1 in a background thread."""
        if self.log_path:
            os.makedirs(os.path.dirname(os.path.abspath(self.log_path)), exist_ok=True)
            self._log_file = open(self.log_path, "a", encoding="utf-8", newline="\n")
        sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        sock.bind(("127.0.0.1", self.requested_port))
        sock.listen(16)
        sock.settimeout(0.2)
        self._sock = sock
        self.port = sock.getsockname()[1]
        self.log(f"[lab] level={self.level} fake_game ready")
        listen_line = f"[bridge] listening on 127.0.0.1:{self.port}"
        self.log(listen_line)
        self._thread = threading.Thread(target=self._serve_loop, daemon=True)
        self._thread.start()
        return self.port

    def stop(self) -> None:
        self._stop.set()
        if self._sock is not None:
            try:
                self._sock.close()
            except OSError:
                pass
            self._sock = None
        if self._thread is not None:
            self._thread.join(timeout=2.0)
            self._thread = None
        if self._log_file is not None:
            try:
                self._log_file.close()
            except OSError:
                pass
            self._log_file = None

    def wait_until_stopped(self) -> None:
        while not self._stop.is_set():
            time.sleep(0.05)

    def _serve_loop(self) -> None:
        assert self._sock is not None
        while not self._stop.is_set():
            try:
                conn, _ = self._sock.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            threading.Thread(target=self._handle_client, args=(conn,), daemon=True).start()

    def _handle_client(self, conn: socket.socket) -> None:
        buf = bytearray()
        conn.settimeout(0.5)
        try:
            while not self._stop.is_set():
                try:
                    chunk = conn.recv(65536)
                except socket.timeout:
                    continue
                except OSError:
                    break
                if not chunk:
                    break
                buf.extend(chunk)
                while True:
                    nl = buf.find(b"\n")
                    if nl < 0:
                        break
                    raw = bytes(buf[:nl])
                    del buf[: nl + 1]
                    text = raw.decode("utf-8", errors="replace").strip()
                    if not text:
                        continue
                    should_close = self._process_request_line(conn, text)
                    if should_close:
                        return
        finally:
            try:
                conn.close()
            except OSError:
                pass

    def _send_reply(self, conn: socket.socket, payload: dict[str, Any]) -> None:
        raw = (json.dumps(payload, ensure_ascii=False, separators=(",", ":")) + "\n").encode("utf-8")
        conn.sendall(raw)

    def _process_request_line(self, conn: socket.socket, text: str) -> bool:
        try:
            req = json.loads(text)
        except json.JSONDecodeError as exc:
            self._send_reply(conn, {"id": 0, "ok": False, "tick": self.tick, "error": f"bad json: {exc}"})
            return False

        req_id = req.get("id", 0)
        cmd = req.get("cmd", "")
        if not isinstance(cmd, str):
            self._send_reply(conn, {"id": req_id, "ok": False, "tick": self.tick, "error": "cmd must be string"})
            return False

        is_batch = cmd.lstrip().startswith("batch ")
        cmd_limit = MAX_BATCH_BYTES if is_batch else MAX_CMD_BYTES
        if len(cmd.encode("utf-8")) > cmd_limit:
            self._send_reply(conn, {"id": req_id, "ok": False, "tick": self.tick, "error": "command too long"})
            return False

        # Fault injections configured at startup
        fault_kind = self.faults.get("kind")
        fault_on = self.faults.get("on_cmd")
        if fault_kind and (not fault_on or cmd.startswith(fault_on)):
            if fault_kind == "drop":
                # Drop once if drop_once, else every time
                if self.faults.get("once"):
                    self.faults["kind"] = None
                return True
            if fault_kind == "hang":
                time.sleep(float(self.faults.get("seconds", 30.0)))
                return True
            if fault_kind == "crash":
                self.log("FATAL: injected crash in fake_game")
                self.exit_code = int(self.faults.get("exit_code", 139))
                self._stop.set()
                return True

        # Optional out-of-order simulation for bridge tests
        if self.faults.get("out_of_order") and cmd.startswith("ping"):
            # Send a bogus unsolicited id first? Better: handled by test sending concurrent or delayed replies.
            pass

        ok, res_or_err, close_after = self._dispatch(cmd)
        if ok:
            encoded = json.dumps(res_or_err, ensure_ascii=False, separators=(",", ":"))
            out_limit = self.max_batch_result_bytes if is_batch else self.max_result_bytes
            if len(encoded.encode("utf-8")) > out_limit:
                reply = {
                    "id": req_id,
                    "ok": False,
                    "tick": self.tick,
                    "error": f"result too large ({len(encoded)} > {out_limit} bytes)",
                }
            else:
                reply = {"id": req_id, "ok": True, "tick": self.tick, "result": res_or_err}
        else:
            reply = {"id": req_id, "ok": False, "tick": self.tick, "error": str(res_or_err)}

        if self.faults.get("drop_after_log"):
            self.log("FATAL: injected drop after log")
            return True

        self._send_reply(conn, reply)
        return close_after

    def _dispatch(self, line: str) -> tuple[bool, Any, bool]:
        stripped = line.strip()
        if not stripped:
            return False, "empty command", False

        # Handle `batch [...]` directly before shlex splitting
        if stripped == "batch" or stripped.startswith("batch "):
            if "batch" in self.disabled_commands:
                return False, "unknown command: batch", False
            rest = stripped[5:].strip()
            try:
                cmds = json.loads(rest)
            except json.JSONDecodeError as exc:
                return False, f"batch expects JSON array: {exc}", False
            if not isinstance(cmds, list) or not all(isinstance(c, str) for c in cmds):
                return False, "batch expects a JSON array of command strings", False
            if len(cmds) > MAX_BATCH_CMDS:
                return False, f"batch exceeds max {MAX_BATCH_CMDS} commands", False
            out: list[dict[str, Any]] = []
            for sub in cmds:
                if len(sub.encode("utf-8")) > MAX_CMD_BYTES:
                    out.append({"ok": False, "error": "command too long"})
                    continue
                if sub.strip().startswith("batch"):
                    out.append({"ok": False, "error": "nested batch not allowed"})
                    continue
                ok, val, close_after = self._dispatch(sub)
                if ok:
                    enc = json.dumps(val, ensure_ascii=False, separators=(",", ":"))
                    if len(enc.encode("utf-8")) > self.max_result_bytes:
                        out.append({"ok": False, "error": f"result too large ({len(enc)} > {self.max_result_bytes} bytes)"})
                    else:
                        out.append({"ok": True, "result": val})
                else:
                    out.append({"ok": False, "error": str(val)})
                if close_after:
                    return True, out, True
            return True, out, False

        try:
            argv = shlex.split(stripped)
        except ValueError as exc:
            return False, f"parse error: {exc}", False
        if not argv:
            return False, "empty command", False

        name = argv[0]
        specs = self._spec_map()
        spec = specs.get(name)
        if spec is None:
            return False, f"unknown command: {name}", False

        need_level = spec["level"]
        if LEVEL_NUM[self.level] < LEVEL_NUM[need_level]:
            return (
                False,
                f"command {name!r} requires level {need_level!r} (running at {self.level!r})",
                False,
            )

        return self._exec(name, argv)

    def _exec(self, name: str, argv: list[str]) -> tuple[bool, Any, bool]:
        # ---- Core ----
        if name == "ping":
            return True, "pong", False
        if name == "help":
            return True, self._all_specs(), False
        if name == "state":
            return True, {
                "phase": self.phase,
                "area": self.area if self.level != "code" else "",
                "tick": self.tick,
                "level": self.level,
            }, False
        if name == "log.tail":
            n = int(argv[1]) if len(argv) > 1 else 20
            with self._lock:
                return True, list(self._log_lines[-max(0, n):]), False
        if name == "quit":
            self.log("[bridge] quit requested")
            self._stop.set()
            return True, "bye", True

        # ---- Lab ----
        if name == "lab.reset":
            self._reset_state()
            return True, {"reset": True, "level": self.level}, False
        if name == "lab.info":
            return True, {
                "level": self.level,
                "tick": self.tick,
                "tps": 0 if self.level != "full" else 240.0,
                "rss_mb": 42 if self.level == "code" else (110 if self.level == "frozen" else 350),
                "seed": self.seed,
            }, False
        if name == "lab.seed":
            if len(argv) < 2:
                return False, "usage: lab.seed <N>", False
            self.seed = int(argv[1])
            return True, {"seed": self.seed}, False
        if name == "lab.pause":
            self.paused = True
            return True, {"paused": True}, False
        if name == "lab.run":
            self.paused = False
            return True, {"paused": False}, False
        if name == "lab.speed":
            return True, {"speed": float(argv[1]) if len(argv) > 1 else 0.0}, False
        if name == "lab.step":
            n = int(argv[1]) if len(argv) > 1 else 1
            if n < 0:
                return False, "ticks must be >= 0", False
            self.tick += n
            return True, {"tick": self.tick, "stepped": n}, False
        if name == "lab.save":
            snap_name = argv[1] if len(argv) > 1 else "default"
            self.snapshots[snap_name] = self._snapshot_dict()
            return True, {"saved": snap_name}, False
        if name == "lab.load":
            snap_name = argv[1] if len(argv) > 1 else "default"
            if snap_name not in self.snapshots:
                return False, f"no snapshot named {snap_name!r}", False
            self._restore_dict(self.snapshots[snap_name])
            return True, {"loaded": snap_name, "tick": self.tick}, False
        if name == "lab.freeze":
            if len(argv) < 2:
                return False, "usage: lab.freeze <FILE>", False
            out_path = argv[1]
            os.makedirs(os.path.dirname(os.path.abspath(out_path)), exist_ok=True)
            with open(out_path, "w", encoding="utf-8", newline="\n") as f:
                json.dump({"frozen": True, "state": self._snapshot_dict()}, f)
            return True, {"frozen": out_path}, False

        # ---- Level 1 (code) deterministic mocks ----
        if name == "data.species":
            if len(argv) < 2:
                return False, "usage: data.species SPECIES [FORM]", False
            sp = int(argv[1])
            form = int(argv[2]) if len(argv) > 2 else 0
            if sp < 1 or sp > 905 or form < 0 or form > 27:
                return False, "species or form out of range", False
            base = 45 + (sp % 60)
            present = (sp % 3 != 0) or sp in (25, 133, 155, 396, 399, 403, 445, 448, 493, 501, 722, 899, 900, 901, 902, 903, 904, 905)
            return True, {
                "species": sp,
                "form": form,
                "present": present,
                "types": [sp % 18, (sp + 3) % 18],
                "hp": base,
                "attack": base + 5,
                "defence": base + 2,
                "sp_attack": base + 7,
                "sp_defence": base + 3,
                "speed": base + 4,
                "catch_rate": 45 + (sp % 150),
            }, False

        if name == "calc.stats":
            if len(argv) < 3:
                return False, "usage: calc.stats SPECIES LEVEL [EFFORT NATURE FORM]", False
            sp, lv = int(argv[1]), int(argv[2])
            effort = int(argv[3]) if len(argv) > 3 else 0
            nature = int(argv[4]) if len(argv) > 4 else 0
            if sp < 1 or sp > 905 or lv < 1 or lv > 100 or effort < 0 or effort > 10 or nature < 0 or nature > 24:
                return False, "Check species (1-905), level (1-100), effort (0-10) and nature (0-24)", False
            bad = self.faults.get("bad_value")
            base = 45 + (sp % 60)
            hp = 0 if bad == "zero_hp" else int(base + lv * 2.1 + effort * 3)
            return True, {
                "species": sp,
                "level": lv,
                "hp": hp,
                "attack": int(base + lv * 1.4 + effort * 2),
                "defence": int(base + lv * 1.3 + effort * 2),
                "sp_attack": int(base + lv * 1.5 + effort * 2),
                "sp_defence": int(base + lv * 1.2 + effort * 2),
                "speed": int(base + lv * 1.1 + effort * 2),
            }, False

        if name == "calc.exp":
            if len(argv) < 4:
                return False, "Use calc.exp BASE ENEMY_LEVEL OWN_LEVEL [FOUGHT FRIENDSHIP CAP]", False
            base_exp, enemy_lv, own_lv = int(argv[1]), int(argv[2]), int(argv[3])
            fought = int(argv[4]) if len(argv) > 4 else 1
            if base_exp < 1 or enemy_lv < 1 or own_lv < 1:
                return False, "Invalid experience input", False
            val = max(1, int((base_exp * enemy_lv) / (5 + own_lv * 0.1)))
            if fought == 0:
                val = max(1, val // 2)
            return True, {"exp": val, "shared": fought == 0, "bonus": False}, False

        if name == "calc.damage":
            if len(argv) not in (5, 7):
                return False, "Use calc.damage POWER LEVEL ATTACK DEFENCE [ATK_RANK DEF_RANK]", False
            power, lv, atk, dfn = int(argv[1]), int(argv[2]), int(argv[3]), int(argv[4])
            if power < 1 or lv < 1 or atk < 1 or dfn < 1:
                return False, "Invalid damage input", False
            dmg = max(1, int((((2 * lv / 5 + 2) * power * atk / dfn) / 50) + 2))
            return True, {"damage": dmg}, False

        if name == "calc.catch":
            if len(argv) < 5 or len(argv) > 8:
                return False, "Use calc.catch SPECIES LEVEL HP MAX_HP [BALL RANK STATUS]", False
            sp, lv, hp, max_hp = int(argv[1]), int(argv[2]), int(argv[3]), int(argv[4])
            if hp > max_hp or sp < 1 or sp > 905:
                return False, "Invalid catch input", False
            ball = int(argv[5]) if len(argv) > 5 else 28
            chance = min(1.0, max(0.01, round((1.0 - 0.5 * hp / max(1, max_hp)) * (0.4 + (ball % 10) * 0.05), 4)))
            return True, {"index": 1.0, "threshold": 0.5, "chance": chance, "override": 0}, False

        if name == "poke.stats":
            if len(argv) < 3:
                return False, "usage: poke.stats <species> <level>", False
            sp, lv = int(argv[1]), int(argv[2])
            if sp < 1 or sp > 905 or lv < 1 or lv > 100:
                return False, f"species {sp} or level {lv} out of range", False
            bad = self.faults.get("bad_value")
            base = 45 + (sp % 60)
            hp = 0 if bad == "zero_hp" else int(base + lv * 2.1)
            return True, {
                "species": sp,
                "level": lv,
                "hp": hp,
                "atk": int(base + lv * 1.4),
                "def": int(base + lv * 1.3),
                "spa": int(base + lv * 1.5),
                "spd": int(base + lv * 1.2),
                "spe": int(base + lv * 1.1),
            }, False

        if name == "battle.damage":
            if len(argv) < 4:
                return False, "usage: battle.damage <move> <attacker> <defender> [level]", False
            mv, atk, dfn = int(argv[1]), int(argv[2]), int(argv[3])
            lv = int(argv[4]) if len(argv) > 4 else 50
            if mv < 1 or atk < 1 or dfn < 1:
                return False, "invalid battle.damage arguments", False
            dmg = max(1, ((mv * 7 + atk * 3) % 85) + lv // 2 - (dfn % 15))
            return True, {"move": mv, "attacker": atk, "defender": dfn, "level": lv, "damage": dmg}, False

        if name == "item.info":
            if len(argv) < 2:
                return False, "usage: item.info <item_id>", False
            item_id = int(argv[1])
            if item_id < 1 or item_id > 2000:
                return False, f"unknown item {item_id}", False
            return True, {"id": item_id, "pocket": item_id % 4, "price": 100 * (1 + (item_id % 20)), "valid": True}, False

        if name == "shop.list":
            shop_id = int(argv[1]) if len(argv) > 1 else 1
            return True, {"shop": shop_id, "count": 5, "items": [1, 2, 17, 23, 50]}, False

        if name == "drop.table":
            sp = int(argv[1]) if len(argv) > 1 else 1
            return True, {"species": sp, "count": 2, "drops": [{"item": 1, "rate": 50}, {"item": 17, "rate": 20}]}, False

        if name == "poke.evo":
            sp = int(argv[1]) if len(argv) > 1 else 1
            nxt = sp + 1 if sp < 905 else 0
            return True, {"species": sp, "evolutions": [{"target": nxt, "level": 16}] if nxt else []}, False

        if name == "poke.catch_rate":
            sp = int(argv[1]) if len(argv) > 1 else 1
            ball = int(argv[2]) if len(argv) > 2 else 1
            rate = min(1.0, max(0.01, (0.25 + (ball % 5) * 0.12) - (sp % 10) * 0.01))
            return True, {"species": sp, "ball": ball, "rate": round(rate, 4)}, False

        if name == "text.get":
            bank = argv[1] if len(argv) > 1 else "common/option"
            label = argv[2] if len(argv) > 2 else "msg_0"
            return True, {"bank": bank, "label": label, "length": len(label) + 8, "loaded": True}, False

        if name == "script.check":
            sid = argv[1] if len(argv) > 1 else "0"
            return True, {"script": sid, "loaded": True, "ok": True}, False

        if name == "mod.list":
            return True, {"count": len(self.mods_loaded), "mods": list(self.mods_loaded)}, False

        if name == "fake.big":
            size = int(argv[1]) if len(argv) > 1 else 40000
            return True, {"blob": "x" * max(0, size)}, False

        if name == "fake.fault":
            kind = argv[1] if len(argv) > 1 else "log_error"
            if kind == "log_error":
                self.log("FATAL: injected runtime error")
                return True, {"injected": "log_error"}, False
            if kind == "crash":
                self.log("FATAL: injected crash command")
                self.exit_code = 139
                sys.stdout.flush()
                sys.stderr.flush()
                os._exit(139)
            if kind == "drop":
                return False, "dropping", True
            if kind == "hang":
                time.sleep(float(argv[2]) if len(argv) > 2 else 10.0)
                return True, {"hung": True}, False
            return False, f"unknown fault kind: {kind}", False

        # ---- Level 2 (frozen) ----
        if name == "player.pos":
            return True, {"x": self.pos[0], "y": self.pos[1], "z": self.pos[2], "area": self.area}, False
        if name == "player.warp":
            if len(argv) < 4:
                return False, "usage: player.warp <x> <y> <z> [area]", False
            self.pos = [float(argv[1]), float(argv[2]), float(argv[3])]
            if len(argv) > 4:
                self.area = argv[4]
            return True, {"x": self.pos[0], "y": self.pos[1], "z": self.pos[2], "area": self.area}, False
        if name == "bag.give":
            if len(argv) < 3:
                return False, "usage: bag.give <item_id> <count>", False
            key = str(argv[1])
            cnt = int(argv[2])
            self.bag[key] = self.bag.get(key, 0) + cnt
            return True, {"item": key, "count": self.bag[key]}, False
        if name == "bag.count":
            if len(argv) < 2:
                return False, "usage: bag.count <item_id>", False
            key = str(argv[1])
            return True, {"item": key, "count": self.bag.get(key, 0)}, False
        if name == "world.time":
            if len(argv) > 1:
                self.time_hour = float(argv[1]) % 24.0
            return True, {"hour": self.time_hour, "night": self.time_hour < 6.0 or self.time_hour >= 19.0}, False
        if name == "world.weather":
            if len(argv) > 1:
                self.weather = argv[1]
            return True, {"weather": self.weather}, False
        if name == "poke.spawn":
            sp = int(argv[1]) if len(argv) > 1 else 25
            lv = int(argv[2]) if len(argv) > 2 else 10
            ent = {"index": len(self.spawned), "species": sp, "level": lv, "caught": False}
            self.spawned.append(ent)
            return True, ent, False

        # ---- Level 3 (full) ----
        if name == "input.press":
            btn = argv[1] if len(argv) > 1 else "A"
            ticks = int(argv[2]) if len(argv) > 2 else 5
            self.tick += ticks
            if self.phase == "title" and btn.upper() == "A":
                self.phase = "dialog"
            elif self.phase == "dialog" and btn.upper() == "A":
                self.phase = "field"
            return True, {"button": btn, "ticks": ticks, "phase": self.phase}, False
        if name == "input.stick":
            sx = float(argv[1]) if len(argv) > 1 else 0.0
            sy = float(argv[2]) if len(argv) > 2 else 1.0
            ticks = int(argv[3]) if len(argv) > 3 else 30
            self.tick += ticks
            self.pos[0] += round(sx * ticks * 0.25, 3)
            self.pos[2] += round(sy * ticks * 0.25, 3)
            return True, {"x": self.pos[0], "y": self.pos[1], "z": self.pos[2], "ticks": ticks}, False
        if name == "area.warp":
            self.area = argv[1] if len(argv) > 1 else "jubilife_village"
            self.phase = "field"
            self.tick += 10
            return True, {"area": self.area, "phase": self.phase}, False
        if name == "options.open":
            self.options_page = int(argv[1]) if len(argv) > 1 else 0
            self.phase = "menu"
            return True, {"open": True, "page": self.options_page}, False
        if name == "options.close":
            self.phase = "field"
            return True, {"open": False}, False
        if name == "poke.catch":
            idx = int(argv[1]) if len(argv) > 1 else 0
            if idx < 0 or idx >= len(self.spawned):
                return False, f"no spawned entity at index {idx}", False
            self.spawned[idx]["caught"] = True
            return True, {"caught": True, "species": self.spawned[idx]["species"]}, False
        if name == "battle.start":
            sp = int(argv[1]) if len(argv) > 1 else 396
            self.battle_active = True
            self.battle_turns = 0
            self.phase = "battle"
            return True, {"active": True, "species": sp, "phase": self.phase}, False
        if name == "battle.move":
            if not self.battle_active:
                return False, "not in battle", False
            self.battle_turns += 1
            self.tick += 30
            if self.battle_turns >= 2:
                self.battle_active = False
                self.phase = "field"
            return True, {"turns": self.battle_turns, "active": self.battle_active, "phase": self.phase}, False
        if name == "quest.start":
            qid = argv[1] if len(argv) > 1 else "1"
            self.quests[qid] = "active"
            return True, {"quest": qid, "state": "active"}, False
        if name == "quest.advance":
            qid = argv[1] if len(argv) > 1 else "1"
            self.quests[qid] = "complete"
            return True, {"quest": qid, "state": "complete"}, False
        if name == "quest.state":
            qid = argv[1] if len(argv) > 1 else "1"
            return True, {"quest": qid, "state": self.quests.get(qid, "unstarted")}, False
        if name == "save.write":
            save_dir = os.environ.get("CEUS_SAVE_DIR", "")
            if save_dir:
                os.makedirs(save_dir, exist_ok=True)
                with open(os.path.join(save_dir, "fake_save.json"), "w", encoding="utf-8", newline="\n") as f:
                    json.dump(self._snapshot_dict(), f)
            return True, {"saved": True}, False
        if name == "save.reload":
            save_dir = os.environ.get("CEUS_SAVE_DIR", "")
            path = os.path.join(save_dir, "fake_save.json") if save_dir else ""
            if path and os.path.isfile(path):
                with open(path, encoding="utf-8") as f:
                    self._restore_dict(json.load(f))
                return True, {"reloaded": True, "from_disk": True}, False
            self._reset_state()
            return True, {"reloaded": True, "from_disk": False}, False

        return False, f"unhandled command: {name}", False


def _parse_cli(argv: list[str] | None = None) -> argparse.Namespace:
    p = argparse.ArgumentParser(description="Fake Ceus bridge server (tool self-test only)")
    p.add_argument("extracted", nargs="?", default="", help="Ignored extracted path")
    p.add_argument("--lab", nargs="?", const="full", default=None, help="Lab mode: code, frozen:FILE, or empty for full")
    p.add_argument("--play", action="store_true", help="Hidden play fallback mode")
    p.add_argument("--log", default=None, help="Optional log file path")
    p.add_argument("--fault", default=None, help="JSON fault spec, e.g. '{\"kind\":\"crash\",\"on_cmd\":\"poke.stats\"}'")
    p.add_argument("--disable-cmd", action="append", default=[], help="Hide command(s) from help/dispatch")
    p.add_argument("--max-result-bytes", type=int, default=MAX_RESULT_BYTES)
    return p.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    args = _parse_cli(argv)
    level = "full"
    if args.lab is not None:
        if args.lab == "code":
            level = "code"
        elif args.lab.startswith("frozen:"):
            level = "frozen"
        elif args.lab in ("", "full"):
            level = "full"
        else:
            print(f"unknown --lab mode: {args.lab}", file=sys.stderr)
            return 2

    port_env = os.environ.get("CEUS_BRIDGE_PORT", "0")
    port = int(port_env) if port_env.strip() else 0
    faults = json.loads(args.fault) if args.fault else {}
    if os.environ.get("CEUS_FAKE_FAULT"):
        faults.update(json.loads(os.environ["CEUS_FAKE_FAULT"]))
    disabled = set(args.disable_cmd)
    if os.environ.get("CEUS_FAKE_DISABLE"):
        disabled.update(x.strip() for x in os.environ["CEUS_FAKE_DISABLE"].split(",") if x.strip())

    # If crash_on_boot fault is set, log fatal and exit immediately before listening.
    if faults.get("kind") == "boot_crash":
        print("FATAL: injected boot crash", flush=True)
        return int(faults.get("exit_code", 1))

    srv = FakeGameServer(
        port=port,
        level=level,
        log_path=args.log,
        echo_log=(args.log is None),
        max_result_bytes=args.max_result_bytes,
        faults=faults,
        disabled_commands=disabled,
    )
    srv.start()
    try:
        srv.wait_until_stopped()
    except KeyboardInterrupt:
        pass
    finally:
        srv.stop()
    return srv.exit_code


if __name__ == "__main__":
    raise SystemExit(main())
