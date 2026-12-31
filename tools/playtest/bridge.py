#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""TCP bridge client for Ceus (Interface 2: line-delimited JSON on 127.0.0.1).

Handles request/response correlation (including out-of-order answers), timeouts,
reconnects, command capability/level discovery via `help`, and chunked `batch`
calls with automatic size/count splitting and overflow re-splitting.
"""
from __future__ import annotations

import json
import socket
import threading
import time
from typing import Any, Callable, Sequence

# ---- Protocol limits (kept in one place so updates from Part B are a one-line change) ----
MAX_CMD_BYTES = 4095               # max UTF-8 bytes for a single command line
MAX_RESULT_BYTES = 32768           # max UTF-8 bytes for a single command result
MAX_BATCH_BYTES = 256 * 1024       # max UTF-8 bytes for a decoded `batch [...]` request (256 KiB)
MAX_BATCH_CMDS = 1024              # max command strings inside one `batch [...]` request
MAX_BATCH_RESULT_BYTES = 4 * 1024 * 1024  # max UTF-8 bytes for a `batch` answer (4 MiB)

# Execution levels ordered cheapest -> most expensive.
LEVEL_ORDER: dict[str, int] = {"code": 1, "frozen": 2, "full": 3}
VALID_LEVELS = frozenset(LEVEL_ORDER)

# Console flag bitmasks from runtime/console.h
FLAG_GAME_THREAD = 1
FLAG_ANY_THREAD = 2
FLAG_CHEAT = 4
FLAG_NEEDS_WORLD = 8
FLAG_NEEDS_TICKS = 16

_OVERFLOW_MARKERS = (
    "too large",
    "too big",
    "oversized",
    "result overflow",
    "buffer overflow",
    "truncated",
    "exceeds",
    "32768",
)


class BridgeError(Exception):
    """Base error for bridge transport and protocol failures (tool fault)."""


class BridgeTimeoutError(BridgeError):
    """Timed out waiting for connection or command reply."""


class BridgeDisconnectedError(BridgeError):
    """TCP connection closed or reset unexpectedly."""


class BridgeResultTooLargeError(BridgeError):
    """Server reported that a command or batch result exceeded its buffer."""


class BridgeCommandError(Exception):
    """The bridge answered cleanly with ok=false for a command."""

    def __init__(self, cmd: str, error: str, tick: int | None = None) -> None:
        self.cmd = cmd
        self.error = error
        self.tick = tick
        super().__init__(f"{cmd!r} failed: {error}")


def is_result_too_large_error(msg: str | None) -> bool:
    """True when an error message indicates the server's result buffer was exceeded."""
    if not msg:
        return False
    low = msg.lower()
    return any(marker in low for marker in _OVERFLOW_MARKERS)


def level_from_help_entry(entry: dict[str, Any]) -> str:
    """Extract normalized level ('code', 'frozen', 'full') from a `help` entry."""
    lvl = entry.get("level")
    if isinstance(lvl, str) and lvl.lower() in VALID_LEVELS:
        return lvl.lower()
    flags = entry.get("flags", 0)
    if isinstance(flags, int):
        if flags & FLAG_NEEDS_TICKS:
            return "full"
        if flags & FLAG_NEEDS_WORLD:
            return "frozen"
        return "code"
    if isinstance(flags, (list, tuple)):
        low = {str(x).lower() for x in flags}
        if "needs_ticks" in low or "full" in low or "ticks" in low:
            return "full"
        if "needs_world" in low or "frozen" in low or "world" in low:
            return "frozen"
    return "code"


def command_head(cmd_line: str) -> str:
    """Return the command name (argv[0]) from a command line string."""
    stripped = cmd_line.strip()
    if not stripped:
        return ""
    return stripped.split(None, 1)[0]


def format_batch_cmd(cmds: Sequence[str]) -> str:
    """Encode a list of command strings into the wire `batch [...]` command text."""
    return "batch " + json.dumps(list(cmds), ensure_ascii=False, separators=(",", ":"))


def split_batch_chunks(
    cmds: Sequence[str],
    *,
    max_cmds: int = MAX_BATCH_CMDS,
    max_bytes: int = MAX_BATCH_BYTES,
    max_cmd_bytes: int = MAX_CMD_BYTES,
) -> list[list[str]]:
    """Split a command sequence into chunks respecting single-cmd bytes, batch bytes, and count.

    Raises BridgeError if any single command line exceeds max_cmd_bytes.
    """
    if max_cmds < 1:
        raise ValueError("max_cmds must be >= 1")
    if max_bytes < 16:
        raise ValueError("max_bytes must be >= 16")
    chunks: list[list[str]] = []
    cur: list[str] = []
    for cmd in cmds:
        cmd_len = len(cmd.encode("utf-8"))
        if cmd_len > max_cmd_bytes:
            raise BridgeError(
                f"command exceeds MAX_CMD_BYTES ({cmd_len} > {max_cmd_bytes}): {cmd[:80]!r}"
            )
        candidate = cur + [cmd]
        wire_len = len(format_batch_cmd(candidate).encode("utf-8"))
        if cur and (len(candidate) > max_cmds or wire_len > max_bytes):
            chunks.append(cur)
            cur = [cmd]
        else:
            cur = candidate
    if cur:
        chunks.append(cur)
    return chunks


class BridgeClient:
    """Thread-safe line-delimited JSON TCP client for Ceus's Interface 2 bridge."""

    def __init__(
        self,
        port: int,
        host: str = "127.0.0.1",
        *,
        default_timeout: float = 15.0,
        reconnect_attempts: int = 1,
        alive_check: Callable[[], bool] | None = None,
    ) -> None:
        self.host = host
        self.port = int(port)
        self.default_timeout = float(default_timeout)
        self.reconnect_attempts = int(reconnect_attempts)
        self._alive_check = alive_check

        self._sock: socket.socket | None = None
        self._buf = bytearray()
        self._next_id = 1
        self._pending: dict[int, dict[str, Any]] = {}
        self._lock = threading.Lock()
        self._help_cache: dict[str, dict[str, Any]] | None = None
        self._has_batch: bool | None = None
        self.last_tick: int | None = None
        self.recent_commands: list[str] = []

    @property
    def connected(self) -> bool:
        return self._sock is not None

    def connect(self, timeout: float | None = None) -> None:
        """Connect to the bridge, retrying until timeout expires or process dies."""
        wait_s = self.default_timeout if timeout is None else float(timeout)
        deadline = time.monotonic() + wait_s
        last_err: OSError | None = None
        while True:
            if self._alive_check is not None and not self._alive_check():
                raise BridgeDisconnectedError("game process exited before bridge connected")
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                msg = f"timed out connecting to bridge at {self.host}:{self.port} after {wait_s:.1f}s"
                if last_err is not None:
                    msg += f" ({last_err})"
                raise BridgeTimeoutError(msg)
            sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
            try:
                sock.settimeout(min(remaining, 1.0))
                sock.connect((self.host, self.port))
                sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
                self._close_socket()
                self._sock = sock
                self._buf.clear()
                self._pending.clear()
                return
            except OSError as exc:
                last_err = exc
                try:
                    sock.close()
                except OSError:
                    pass
                time.sleep(min(0.05, max(0.0, deadline - time.monotonic())))

    def close(self) -> None:
        """Close the TCP connection cleanly."""
        with self._lock:
            self._close_socket()

    def _close_socket(self) -> None:
        if self._sock is not None:
            try:
                self._sock.close()
            except OSError:
                pass
            self._sock = None
        self._buf.clear()
        self._pending.clear()

    def _record_cmd(self, cmd: str) -> None:
        entry = cmd if len(cmd) <= 160 else f"{cmd[:157]}... ({len(cmd)}B)"
        self.recent_commands.append(entry)
        if len(self.recent_commands) > 50:
            del self.recent_commands[:-50]

    def _send_line(self, payload: dict[str, Any]) -> None:
        if self._sock is None:
            raise BridgeDisconnectedError("bridge is not connected")
        raw = (json.dumps(payload, ensure_ascii=False, separators=(",", ":")) + "\n").encode("utf-8")
        try:
            self._sock.sendall(raw)
        except OSError as exc:
            self._close_socket()
            raise BridgeDisconnectedError(f"failed writing to bridge: {exc}") from exc

    def _read_line(self, deadline: float) -> dict[str, Any]:
        while True:
            nl = self._buf.find(b"\n")
            if nl >= 0:
                line_bytes = bytes(self._buf[:nl])
                del self._buf[: nl + 1]
                text = line_bytes.decode("utf-8", errors="replace").strip()
                if not text:
                    continue
                try:
                    obj = json.loads(text)
                except json.JSONDecodeError as exc:
                    raise BridgeError(f"malformed JSON from bridge: {exc}: {text[:120]!r}") from exc
                if not isinstance(obj, dict):
                    raise BridgeError(f"expected JSON object from bridge, got {type(obj).__name__}")
                return obj

            if self._sock is None:
                raise BridgeDisconnectedError("bridge connection closed")
            if self._alive_check is not None and not self._alive_check():
                self._close_socket()
                raise BridgeDisconnectedError("game process exited while waiting for bridge answer")

            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise BridgeTimeoutError("timed out waiting for bridge answer")
            self._sock.settimeout(min(remaining, 0.5))
            try:
                chunk = self._sock.recv(65536)
            except socket.timeout:
                continue
            except OSError as exc:
                self._close_socket()
                raise BridgeDisconnectedError(f"bridge read error: {exc}") from exc
            if not chunk:
                self._close_socket()
                raise BridgeDisconnectedError("bridge closed connection before answering")
            self._buf.extend(chunk)

    def _request_once(self, cmd: str, timeout: float) -> dict[str, Any]:
        is_batch = cmd.startswith("batch ")
        limit = MAX_BATCH_BYTES if is_batch else MAX_CMD_BYTES
        cmd_bytes = len(cmd.encode("utf-8"))
        if cmd_bytes > limit:
            raise BridgeError(f"command exceeds limit ({cmd_bytes} > {limit} bytes)")
        req_id = self._next_id
        self._next_id += 1
        self._record_cmd(cmd)
        self._send_line({"id": req_id, "cmd": cmd})
        deadline = time.monotonic() + timeout

        while True:
            if req_id in self._pending:
                ans = self._pending.pop(req_id)
                break
            msg = self._read_line(deadline)
            msg_id = msg.get("id")
            if msg_id == req_id:
                ans = msg
                break
            if isinstance(msg_id, int):
                self._pending[msg_id] = msg
            else:
                raise BridgeError(f"bridge answer missing integer 'id': {msg!r}")

        tick = ans.get("tick")
        if isinstance(tick, int) and not isinstance(tick, bool):
            self.last_tick = tick
        return ans

    def raw_call(
        self,
        cmd: str,
        *,
        timeout: float | None = None,
        allow_reconnect: bool = True,
    ) -> dict[str, Any]:
        """Send one command and return the raw reply dict {'id','ok','tick','result'|'error'}.

        Reconnects transparently on dropped connections if allow_reconnect is True and
        the process is still alive (skipped for `quit`).
        """
        wait_s = self.default_timeout if timeout is None else float(timeout)
        can_reconnect = allow_reconnect and command_head(cmd) != "quit" and self.reconnect_attempts > 0
        attempts = 1 + (self.reconnect_attempts if can_reconnect else 0)

        with self._lock:
            last_exc: Exception | None = None
            for attempt in range(attempts):
                try:
                    if self._sock is None:
                        self.connect(timeout=min(wait_s, 5.0))
                    return self._request_once(cmd, wait_s)
                except BridgeDisconnectedError as exc:
                    last_exc = exc
                    if attempt + 1 >= attempts:
                        raise
                    if self._alive_check is not None and not self._alive_check():
                        raise
                    time.sleep(0.05)
                except BridgeTimeoutError as exc:
                    # Do not silently retry a timed-out command: it may still be running or hung.
                    raise exc
            assert last_exc is not None
            raise last_exc

    def call(
        self,
        cmd: str,
        *,
        timeout: float | None = None,
        allow_reconnect: bool = True,
    ) -> Any:
        """Send one command, raising BridgeCommandError if ok is false, or returning result."""
        ans = self.raw_call(cmd, timeout=timeout, allow_reconnect=allow_reconnect)
        if not ans.get("ok"):
            err = str(ans.get("error", "unknown error"))
            if is_result_too_large_error(err):
                raise BridgeResultTooLargeError(f"{cmd!r}: {err}")
            raise BridgeCommandError(cmd, err, ans.get("tick"))
        return ans.get("result")

    def ping(self, timeout: float = 5.0) -> Any:
        return self.call("ping", timeout=timeout)

    def state(self, timeout: float = 5.0) -> dict[str, Any]:
        res = self.call("state", timeout=timeout)
        return res if isinstance(res, dict) else {"phase": "unknown", "raw": res}

    def log_tail(self, count: int = 40, timeout: float = 5.0) -> list[str]:
        res = self.call(f"log.tail {int(count)}", timeout=timeout)
        if isinstance(res, list):
            return [str(x) for x in res]
        if isinstance(res, str):
            return res.splitlines()
        return []

    def quit(self, timeout: float = 5.0) -> None:
        try:
            self.raw_call("quit", timeout=timeout, allow_reconnect=False)
        except BridgeDisconnectedError:
            pass
        finally:
            self.close()

    def help(self, *, refresh: bool = False, timeout: float = 10.0) -> dict[str, dict[str, Any]]:
        """Return mapping of command name -> normalized help entry (with 'level')."""
        if self._help_cache is not None and not refresh:
            return self._help_cache
        raw = self.call("help", timeout=timeout)
        entries: dict[str, dict[str, Any]] = {}
        if isinstance(raw, list):
            for item in raw:
                if not isinstance(item, dict):
                    continue
                name = item.get("name")
                if not isinstance(name, str) or not name.strip():
                    continue
                norm = dict(item)
                norm["name"] = name.strip()
                norm["level"] = level_from_help_entry(norm)
                entries[norm["name"]] = norm
        elif isinstance(raw, dict):
            for name, item in raw.items():
                if isinstance(item, dict):
                    norm = dict(item)
                    norm["name"] = str(name)
                    norm["level"] = level_from_help_entry(norm)
                    entries[norm["name"]] = norm
        self._help_cache = entries
        self._has_batch = "batch" in entries
        return entries

    def has_command(self, name: str) -> bool:
        return name in self.help()

    def command_level(self, name: str) -> str | None:
        entry = self.help().get(name)
        return entry["level"] if entry is not None else None

    def supports_batch(self) -> bool:
        if self._has_batch is None:
            try:
                self.help()
            except Exception:
                self._has_batch = False
        return bool(self._has_batch)

    def _run_batch_chunk(
        self,
        chunk: list[str],
        *,
        timeout: float,
        use_batch: bool,
    ) -> list[dict[str, Any]]:
        """Execute one already-bounded chunk; splits recursively on result-too-large."""
        if not chunk:
            return []
        if not use_batch or len(chunk) == 1:
            results: list[dict[str, Any]] = []
            for cmd in chunk:
                ans = self.raw_call(cmd, timeout=timeout)
                if not ans.get("ok") and is_result_too_large_error(str(ans.get("error", ""))):
                    raise BridgeResultTooLargeError(
                        f"single command result too large for bridge buffer: {cmd!r}: {ans.get('error')}"
                    )
                item: dict[str, Any] = {"ok": bool(ans.get("ok")), "tick": ans.get("tick")}
                if item["ok"]:
                    item["result"] = ans.get("result")
                else:
                    item["error"] = str(ans.get("error", "unknown error"))
                results.append(item)
            return results

        wire = format_batch_cmd(chunk)
        if len(wire.encode("utf-8")) > MAX_BATCH_BYTES:
            mid = len(chunk) // 2
            return self._run_batch_chunk(chunk[:mid], timeout=timeout, use_batch=use_batch) + (
                self._run_batch_chunk(chunk[mid:], timeout=timeout, use_batch=use_batch)
            )

        ans = self.raw_call(wire, timeout=timeout)
        if not ans.get("ok"):
            err = str(ans.get("error", ""))
            if is_result_too_large_error(err):
                # Whole-batch answer overflow: split in half and retry recursively; never mark tests failed.
                mid = len(chunk) // 2
                return self._run_batch_chunk(chunk[:mid], timeout=timeout, use_batch=use_batch) + (
                    self._run_batch_chunk(chunk[mid:], timeout=timeout, use_batch=use_batch)
                )
            # If the server doesn't actually recognize `batch`, fall back cleanly.
            if "unknown command" in err.lower() or "not found" in err.lower():
                self._has_batch = False
                return self._run_batch_chunk(chunk, timeout=timeout, use_batch=False)
            raise BridgeCommandError(wire[:120], err, ans.get("tick"))

        res_list = ans.get("result")
        if not isinstance(res_list, list) or len(res_list) != len(chunk):
            raise BridgeError(
                f"batch returned {type(res_list).__name__} of length "
                f"{len(res_list) if isinstance(res_list, list) else '?'} for {len(chunk)} commands"
            )
        # If Part B's batch handler hit the 4 MiB BATCH_RESULT cap mid-batch, it emits
        # "Batch result too large" on the overflowing entries. Split and retry automatically!
        if len(chunk) > 1 and any(
            isinstance(e, dict)
            and not e.get("ok")
            and "batch result too large" in str(e.get("error", "")).lower()
            for e in res_list
        ):
            mid = len(chunk) // 2
            return self._run_batch_chunk(chunk[:mid], timeout=timeout, use_batch=use_batch) + (
                self._run_batch_chunk(chunk[mid:], timeout=timeout, use_batch=use_batch)
            )

        tick = ans.get("tick")
        out: list[dict[str, Any]] = []
        for idx, entry in enumerate(res_list):
            if not isinstance(entry, dict):
                raise BridgeError(f"batch item[{idx}] is not a JSON object: {entry!r}")
            ok = bool(entry.get("ok"))
            item: dict[str, Any] = {"ok": ok, "tick": entry.get("tick", tick)}
            if ok:
                item["result"] = entry.get("result")
            else:
                err_text = str(entry.get("error", "unknown error"))
                item["error"] = err_text
                if is_result_too_large_error(err_text):
                    # Per-line overflow: flag only this item as tool_fault (never fail the test or whole batch).
                    item["tool_fault"] = True
            out.append(item)
        return out

    def batch(
        self,
        cmds: Sequence[str],
        *,
        timeout: float | None = None,
        max_cmds: int = MAX_BATCH_CMDS,
        max_bytes: int = MAX_BATCH_BYTES,
        use_batch: bool | None = None,
    ) -> list[dict[str, Any]]:
        """Execute a sequence of command lines using `batch` chunks where supported.

        Returns one dict per command in the same order:
          {"ok": True, "result": ..., "tick": ...} or {"ok": False, "error": ..., "tick": ...}
        Automatically splits by command count and byte length, and splits in half on
        result-buffer overflow errors.
        """
        if not cmds:
            return []
        wait_s = self.default_timeout if timeout is None else float(timeout)
        should_batch = self.supports_batch() if use_batch is None else bool(use_batch)
        chunks = split_batch_chunks(cmds, max_cmds=max_cmds, max_bytes=max_bytes)
        all_results: list[dict[str, Any]] = []
        for chunk in chunks:
            all_results.extend(
                self._run_batch_chunk(chunk, timeout=wait_s, use_batch=should_batch)
            )
        return all_results
