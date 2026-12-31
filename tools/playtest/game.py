#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Safe lifecycle manager for one Ceus process (Windows and Linux, stdlib only).

Handles:
  - Per-run isolated temp folder (own save/, mods/, ceus.ini, logs/)
  - Free memory preflight check before starting (with optional wait)
  - Level-aware launch: --lab=code, --lab=frozen:FILE, --lab (full), or hidden --play fallback
  - Waiting for `[bridge] listening on 127.0.0.1:<port>` in the process log
  - Incremental log scanning to blame new FATAL/crash/hang lines on the exact running case
  - PID-only termination (never kills by process name) and cleanup (keeps log only on failure)
"""
from __future__ import annotations

import ctypes
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time
from typing import Any, Sequence

from bridge import (
    BridgeClient,
    BridgeDisconnectedError,
    BridgeError,
    BridgeTimeoutError,
    VALID_LEVELS,
)

REPO_ROOT = Path(__file__).resolve().parent.parent.parent

# Default minimum free physical RAM before launching a Ceus process (GiB).
# Full game takes ~4 GB (contract: 7 GiB free); code level keeps 3 GiB free.
DEFAULT_MIN_MEM_GIB: dict[str, float] = {
    "code": 3.0,
    "frozen": 3.0,
    "full": 7.0,
}

BRIDGE_LISTEN_RE = re.compile(r"\[bridge\]\s+listening\s+on\s+127\.0\.0\.1:(\d+)")
LAB_UNSUPPORTED_RE = re.compile(r"unknown (?:option|flag|argument).*--lab|unrecognized.*--lab", re.I)

# Log patterns indicating a runtime fault inside Ceus (blamed on the active case).
LOG_ERROR_PATTERNS: tuple[tuple[str, re.Pattern[str]], ...] = (
    ("fatal", re.compile(r"^FATAL:\s")),
    ("exception", re.compile(r"^\*\*\*\s+(?:EXCEPTION|CRASH|SIGNAL|ACCESS VIOLATION)", re.I)),
    ("crash", re.compile(r"^\[crash\]\s")),
    ("hang", re.compile(r"^\[hang\]\s+=====")),
    ("device_lost", re.compile(r"VK_ERROR_DEVICE_LOST|\[vk\]\s+device fault")),
    ("access_violation", re.compile(r"access violation|segmentation fault|SIGSEGV|SIGABRT", re.I)),
    ("assert", re.compile(r"Assertion failed|assert\s+failed", re.I)),
)


class GameProcessError(RuntimeError):
    """Raised when launching, monitoring, or stopping a Ceus process fails."""


class InsufficientMemoryError(GameProcessError):
    """Raised when available physical memory stays below the required floor."""


# ---- Cross-platform memory inspection (stdlib only) ----

def free_memory_gib() -> float | None:
    """Return available physical RAM in GiB (Windows GlobalMemoryStatusEx, Linux /proc/meminfo)."""
    if os.name == "nt":
        class MemoryStatusEx(ctypes.Structure):
            _fields_ = [
                ("dwLength", ctypes.c_uint32),
                ("dwMemoryLoad", ctypes.c_uint32),
                ("ullTotalPhys", ctypes.c_uint64),
                ("ullAvailPhys", ctypes.c_uint64),
                ("ullTotalPageFile", ctypes.c_uint64),
                ("ullAvailPageFile", ctypes.c_uint64),
                ("ullTotalVirtual", ctypes.c_uint64),
                ("ullAvailVirtual", ctypes.c_uint64),
                ("ullAvailExtendedVirtual", ctypes.c_uint64),
            ]
        st = MemoryStatusEx()
        st.dwLength = ctypes.sizeof(st)
        k32 = ctypes.windll.kernel32
        if k32.GlobalMemoryStatusEx(ctypes.byref(st)):
            return round(st.ullAvailPhys / (1024 ** 3), 2)
        return None

    try:
        with open("/proc/meminfo", encoding="utf-8") as f:
            avail_kb = free_kb = buffers_kb = cached_kb = None
            for line in f:
                parts = line.split()
                if len(parts) < 2:
                    continue
                key = parts[0].rstrip(":")
                if key == "MemAvailable":
                    avail_kb = int(parts[1])
                elif key == "MemFree":
                    free_kb = int(parts[1])
                elif key == "Buffers":
                    buffers_kb = int(parts[1])
                elif key == "Cached":
                    cached_kb = int(parts[1])
        if avail_kb is not None:
            return round(avail_kb / (1024 ** 2), 2)
        if free_kb is not None:
            total = free_kb + (buffers_kb or 0) + (cached_kb or 0)
            return round(total / (1024 ** 2), 2)
    except OSError:
        pass
    return None


def process_memory_mb(pid: int) -> tuple[float | None, float | None]:
    """Return (current_rss_mb, peak_rss_mb) for a specific PID."""
    if pid <= 0:
        return None, None
    if os.name == "nt":
        PROCESS_QUERY_LIMITED_INFORMATION = 0x1000
        PROCESS_VM_READ = 0x0010

        class ProcessMemoryCounters(ctypes.Structure):
            _fields_ = [
                ("cb", ctypes.c_uint32),
                ("PageFaultCount", ctypes.c_uint32),
                ("PeakWorkingSetSize", ctypes.c_size_t),
                ("WorkingSetSize", ctypes.c_size_t),
                ("QuotaPeakPagedPoolUsage", ctypes.c_size_t),
                ("QuotaPagedPoolUsage", ctypes.c_size_t),
                ("QuotaPeakNonPagedPoolUsage", ctypes.c_size_t),
                ("QuotaNonPagedPoolUsage", ctypes.c_size_t),
                ("PagefileUsage", ctypes.c_size_t),
                ("PeakPagefileUsage", ctypes.c_size_t),
            ]

        k32 = ctypes.windll.kernel32
        k32.OpenProcess.argtypes = [ctypes.c_uint32, ctypes.c_int, ctypes.c_uint32]
        k32.OpenProcess.restype = ctypes.c_void_p
        k32.CloseHandle.argtypes = [ctypes.c_void_p]
        k32.CloseHandle.restype = ctypes.c_int

        handle = k32.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ, 0, pid)
        if not handle:
            return None, None
        try:
            counters = ProcessMemoryCounters()
            counters.cb = ctypes.sizeof(counters)
            # K32GetProcessMemoryInfo is in kernel32 on Windows 7+
            fn = getattr(k32, "K32GetProcessMemoryInfo", None)
            if fn is None:
                psapi = ctypes.windll.psapi
                fn = psapi.GetProcessMemoryInfo
            fn.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_uint32]
            fn.restype = ctypes.c_int
            if fn(handle, ctypes.byref(counters), counters.cb):
                return (
                    round(counters.WorkingSetSize / (1024 ** 2), 1),
                    round(counters.PeakWorkingSetSize / (1024 ** 2), 1),
                )
            return None, None
        finally:
            k32.CloseHandle(handle)

    try:
        rss_kb = hwm_kb = None
        with open(f"/proc/{pid}/status", encoding="utf-8") as f:
            for line in f:
                if line.startswith("VmRSS:"):
                    rss_kb = int(line.split()[1])
                elif line.startswith("VmHWM:"):
                    hwm_kb = int(line.split()[1])
        return (
            round(rss_kb / 1024.0, 1) if rss_kb is not None else None,
            round(hwm_kb / 1024.0, 1) if hwm_kb is not None else None,
        )
    except OSError:
        return None, None


def wait_for_memory(min_gib: float, wait_seconds: float = 0.0) -> float | None:
    """Ensure at least min_gib physical RAM is free, waiting up to wait_seconds."""
    if min_gib <= 0.0:
        return free_memory_gib()
    deadline = time.monotonic() + max(0.0, wait_seconds)
    while True:
        avail = free_memory_gib()
        if avail is None or avail >= min_gib:
            return avail
        if time.monotonic() >= deadline:
            raise InsufficientMemoryError(
                f"only {avail:.2f} GiB physical RAM free; need at least {min_gib:.2f} GiB"
            )
        time.sleep(1.0)


# ---- Build & data path discovery (no hardcoded user/PC paths) ----

def find_ceus_exe(explicit: str | None = None, repo_root: Path = REPO_ROOT) -> Path | None:
    """Find Ceus executable from explicit arg, CEUS_TEST_EXE, build/lab, or build/console."""
    candidates: list[Path] = []
    if explicit:
        candidates.append(Path(explicit))
    env_exe = os.environ.get("CEUS_TEST_EXE")
    if env_exe:
        candidates.append(Path(env_exe))
    exe_name = "Ceus.exe" if os.name == "nt" else "Ceus"
    for cand in candidates:
        if cand.is_file():
            return cand.resolve()
    # Pick the most recently built binary among build/lab, build/console, and build/
    build_cands = [
        p.resolve()
        for p in (
            repo_root / "build" / "lab" / exe_name,
            repo_root / "build" / "console" / exe_name,
            repo_root / "build" / exe_name,
        )
        if p.is_file()
    ]
    if build_cands:
        build_cands.sort(key=lambda p: p.stat().st_mtime, reverse=True)
        return build_cands[0]
    return None


def find_data_dir(explicit: str | None = None) -> Path | None:
    """Locate the read-only Ceus data folder (containing extracted/) via env or OS defaults."""
    candidates: list[Path] = []
    if explicit:
        candidates.append(Path(explicit))
    for key in ("CEUS_TEST_DATA", "CEUS_DATA"):
        val = os.environ.get(key)
        if val:
            candidates.append(Path(val))
    if os.name == "nt":
        local_app = os.environ.get("LOCALAPPDATA")
        if local_app:
            candidates.append(Path(local_app) / "org.pkp-recomp.launcher" / "ceus" / "data")
    else:
        xdg = os.environ.get("XDG_DATA_HOME") or os.path.join(os.path.expanduser("~"), ".local", "share")
        candidates.append(Path(xdg) / "org.pkp-recomp.launcher" / "ceus" / "data")
    for cand in candidates:
        if (cand / "extracted").is_dir() or (cand / "romfs.bin").is_file():
            return cand.resolve()
    return None


def find_frozen_file(explicit: str | None = None, repo_root: Path = REPO_ROOT) -> Path | None:
    """Locate a local frozen-world snapshot (in ignored build/ folder or explicit path)."""
    candidates: list[Path] = []
    if explicit:
        candidates.append(Path(explicit))
    env_frozen = os.environ.get("CEUS_FROZEN_FILE")
    if env_frozen:
        candidates.append(Path(env_frozen))
    candidates.extend([
        repo_root / "build" / "lab" / "frozen.bin",
        repo_root / "build" / "frozen.bin",
    ])
    for cand in candidates:
        if cand.is_file():
            return cand.resolve()
    return None


def find_log_errors(lines: Sequence[str]) -> list[str]:
    """Return any error/crash/hang lines from a sequence of log lines."""
    hits: list[str] = []
    for line in lines:
        stripped = line.strip()
        if not stripped:
            continue
        for label, rx in LOG_ERROR_PATTERNS:
            if rx.search(stripped):
                hits.append(f"[{label}] {stripped}")
                break
    return hits


def _safe_terminate_pid(proc: subprocess.Popen[Any], grace_s: float = 5.0) -> int | None:
    """Terminate ONLY the given subprocess Popen object (never by name)."""
    if proc.poll() is not None:
        return proc.returncode
    try:
        proc.terminate()
    except OSError:
        pass
    try:
        return proc.wait(timeout=grace_s)
    except subprocess.TimeoutExpired:
        pass
    try:
        proc.kill()
    except OSError:
        pass
    try:
        return proc.wait(timeout=5.0)
    except subprocess.TimeoutExpired:
        return proc.poll()


class GameProcess:
    """Manages one isolated Ceus (or fake_game) process and its BridgeClient."""

    def __init__(
        self,
        *,
        level: str = "code",
        exe: str | Path | None = None,
        data_dir: str | Path | None = None,
        frozen_file: str | Path | None = None,
        save_src: str | Path | None = None,
        mods_src: str | Path | None = None,
        ini_src: str | Path | None = None,
        hidden: bool = False,
        fake: bool = False,
        fake_args: Sequence[str] = (),
        min_mem_gib: float | None = None,
        mem_wait_s: float = 10.0,
        boot_timeout: float = 60.0,
        cmd_timeout: float = 15.0,
        scratch_root: str | Path | None = None,
        keep_log: bool = False,
        extra_env: dict[str, str] | None = None,
    ) -> None:
        if level not in VALID_LEVELS:
            raise ValueError(f"invalid level: {level!r}")
        self.level = level
        self.exe = Path(exe) if exe else None
        self.data_dir = Path(data_dir) if data_dir else None
        self.frozen_file = Path(frozen_file) if frozen_file else None
        self.save_src = Path(save_src) if save_src else None
        self.mods_src = Path(mods_src) if mods_src else None
        self.ini_src = Path(ini_src) if ini_src else None
        self.hidden = bool(hidden)
        self.fake = bool(fake)
        self.fake_args = list(fake_args)
        if min_mem_gib is None:
            self.min_mem_gib = 0.05 if self.fake else DEFAULT_MIN_MEM_GIB[level]
        else:
            self.min_mem_gib = float(min_mem_gib)
        self.mem_wait_s = float(mem_wait_s)
        self.boot_timeout = float(boot_timeout)
        self.cmd_timeout = float(cmd_timeout)
        self.scratch_root = Path(scratch_root) if scratch_root else None
        self.keep_log = bool(keep_log)
        self.extra_env = dict(extra_env or {})

        self.run_dir: Path | None = None
        self.log_path: Path | None = None
        self.proc: subprocess.Popen[Any] | None = None
        self.bridge: BridgeClient | None = None
        self.bridge_port: int | None = None
        self.used_hidden_fallback = False
        self.peak_rss_mb: float = 0.0
        self.start_time: float | None = None
        self.exit_code: int | None = None
        self._log_handle = None
        self._failed_flag = False
        self._preserved_log: Path | None = None

    def mark_failed(self) -> None:
        """Mark that something failed during this run so the log is kept on stop."""
        self._failed_flag = True

    def alive(self) -> bool:
        return self.proc is not None and self.proc.poll() is None

    def sample_memory(self) -> float | None:
        """Sample current/peak RSS (MB) for this process and update peak_rss_mb."""
        if self.proc is None or self.proc.poll() is not None:
            return self.peak_rss_mb or None
        cur, peak = process_memory_mb(self.proc.pid)
        for val in (cur, peak):
            if val is not None and val > self.peak_rss_mb:
                self.peak_rss_mb = val
        return cur

    def _prepare_run_dir(self) -> Path:
        base = str(self.scratch_root) if self.scratch_root else None
        if base:
            os.makedirs(base, exist_ok=True)
        run_dir = Path(tempfile.mkdtemp(prefix=f"ceus-playtest-{self.level}-", dir=base))
        (run_dir / "save").mkdir(parents=True, exist_ok=True)
        (run_dir / "mods").mkdir(parents=True, exist_ok=True)
        (run_dir / "logs").mkdir(parents=True, exist_ok=True)

        if self.save_src and self.save_src.is_dir():
            # Accept either a folder containing save_0 or a direct save_0 folder.
            if (self.save_src / "save_0").is_dir():
                shutil.copytree(self.save_src / "save_0", run_dir / "save" / "save_0")
            else:
                shutil.copytree(self.save_src, run_dir / "save" / "save_0")

        if self.mods_src and self.mods_src.is_dir():
            for child in self.mods_src.iterdir():
                dst = run_dir / "mods" / child.name
                if child.is_dir():
                    shutil.copytree(child, dst)
                elif child.is_file():
                    shutil.copy2(child, dst)

        ini_dst = run_dir / "ceus.ini"
        if self.ini_src and self.ini_src.is_file():
            shutil.copy2(self.ini_src, ini_dst)
        else:
            ini_dst.write_text("[video]\nfps60 = 0\n", encoding="utf-8", newline="\n")

        return run_dir

    def _build_env(self, run_dir: Path, *, hidden_mode: bool) -> dict[str, str]:
        env = {k: v for k, v in os.environ.items() if not k.startswith("CEUS_")}
        # Point CEUS_DATA at this run's isolated scratch folder so parallel workers never
        # contend on the shared data folder's writeability probe/logs and the owner's data
        # folder stays strictly read-only (extracted/ is passed directly as argv[1]).
        env.update({
            "CEUS_DATA": str(run_dir),
            "CEUS_SETTINGS": str(run_dir / "ceus.ini"),
            "CEUS_SAVE_DIR": str(run_dir / "save"),
            "CEUS_MODS_DIR": str(run_dir / "mods"),
            "CEUS_BRIDGE_PORT": "0",
            "CEUS_NO_AUDIO": "1",
            "CEUS_NO_USER_INPUT": "1",
            "CEUS_HIDDEN": "1",
            "CEUS_KBD_AUTO": "Test",
        })
        if hidden_mode:
            env["CEUS_WINDOW"] = "1280x720"
        if os.name == "nt" and not self.fake:
            # Ensure local build DLLs (and standard MSYS2 UCRT64 runtime DLLs) are discoverable on Windows.
            extra_paths: list[str] = []
            if self.exe is not None:
                extra_paths.append(str(self.exe.parent))
            msys_root = os.environ.get("MSYS2_ROOT", r"C:\msys64")
            for sub in ("ucrt64\\bin", "mingw64\\bin"):
                cand = os.path.join(msys_root, sub)
                if os.path.isdir(cand):
                    extra_paths.append(cand)
            cur_path = env.get("PATH", "")
            parts = [p for p in extra_paths if p.lower() not in cur_path.lower()]
            if parts:
                env["PATH"] = os.pathsep.join(parts + ([cur_path] if cur_path else []))
        env.update(self.extra_env)
        return env

    def _build_argv(self, *, hidden_mode: bool) -> list[str]:
        if self.fake:
            fake_py = Path(__file__).resolve().parent / "fake_game.py"
            argv = [sys.executable, "-u", str(fake_py), "fake_extracted"]
            if hidden_mode:
                argv.append("--play")
            elif self.level == "code":
                argv.append("--lab=code")
            elif self.level == "frozen":
                ff = str(self.frozen_file) if self.frozen_file else "frozen.bin"
                argv.append(f"--lab=frozen:{ff}")
            else:
                argv.append("--lab")
            argv.extend(self.fake_args)
            return argv

        if self.exe is None or not self.exe.is_file():
            raise GameProcessError(
                f"Ceus executable not found ({self.exe}); pass --exe or build build/lab or build/console"
            )
        if self.data_dir is None:
            raise GameProcessError("Ceus data folder not found; pass --data or set CEUS_TEST_DATA")
        extracted = self.data_dir / "extracted"
        if not extracted.is_dir():
            if (self.data_dir / "romfs.bin").is_file():
                extracted = self.data_dir
            else:
                raise GameProcessError(f"extracted folder not found under {self.data_dir}")

        argv = [str(self.exe), str(extracted)]
        if hidden_mode:
            argv.append("--play")
        elif self.level == "code":
            argv.append("--lab=code")
        elif self.level == "frozen":
            if self.frozen_file is None or not self.frozen_file.is_file():
                raise GameProcessError(f"frozen world snapshot not found: {self.frozen_file}")
            argv.append(f"--lab=frozen:{self.frozen_file}")
        else:
            argv.append("--lab")
        return argv

    def _launch_once(self, *, hidden_mode: bool) -> tuple[bool, int | None, str]:
        assert self.run_dir is not None
        self.log_path = self.run_dir / "ceus.log"
        argv = self._build_argv(hidden_mode=hidden_mode)
        env = self._build_env(self.run_dir, hidden_mode=hidden_mode)
        cwd = str(self.exe.parent) if (self.exe and not self.fake) else str(self.run_dir)

        self._log_handle = open(self.log_path, "w", encoding="utf-8", errors="replace", newline="\n")
        creationflags = 0
        if os.name == "nt":
            creationflags = getattr(subprocess, "CREATE_NO_WINDOW", 0)
        self.proc = subprocess.Popen(
            argv,
            cwd=cwd,
            env=env,
            stdin=subprocess.DEVNULL,
            stdout=self._log_handle,
            stderr=subprocess.STDOUT,
            creationflags=creationflags,
        )
        self.start_time = time.monotonic()

        deadline = time.monotonic() + self.boot_timeout
        port: int | None = None
        while time.monotonic() < deadline:
            self.sample_memory()
            text = self.read_log()
            m = BRIDGE_LISTEN_RE.search(text)
            if m:
                port = int(m.group(1))
                break
            if "can't write to its folder" in text:
                return False, None, text
            if self.proc.poll() is not None:
                self.exit_code = self.proc.returncode
                return False, None, text
            time.sleep(0.05)

        if port is None:
            return False, None, self.read_log()
        return True, port, self.read_log()

    def start(self) -> BridgeClient:
        """Preflight memory, start the process, wait for bridge, and connect."""
        wait_for_memory(self.min_mem_gib, self.mem_wait_s)
        self.run_dir = self._prepare_run_dir()

        try:
            want_hidden = self.hidden
            ok, port, log_text = self._launch_once(hidden_mode=want_hidden)

            # Fallback to hidden `--play` only if `full` requested `--lab` and this binary lacks it.
            if (
                not ok
                and not want_hidden
                and self.level == "full"
                and not self.fake
                and LAB_UNSUPPORTED_RE.search(log_text)
            ):
                self._close_proc_only()
                self.used_hidden_fallback = True
                ok, port, log_text = self._launch_once(hidden_mode=True)

            if not ok or port is None:
                self.mark_failed()
                tail = "\n".join(log_text.splitlines()[-20:])
                if self.proc is not None and self.proc.poll() is not None:
                    rc = self.proc.returncode
                    hint = " (STATUS_DLL_NOT_FOUND - missing DLLs on PATH)" if rc == 3221225781 else ""
                    raise GameProcessError(
                        f"Ceus exited during startup (code {rc}{hint}) before bridge listened.\n{tail}"
                    )
                raise GameProcessError(
                    f"timed out after {self.boot_timeout:.1f}s waiting for bridge listen line.\n{tail}"
                )

            self.bridge_port = port
            self.bridge = BridgeClient(
                port,
                default_timeout=self.cmd_timeout,
                reconnect_attempts=1,
                alive_check=self.alive,
            )
            self.bridge.connect(timeout=min(15.0, self.boot_timeout))
            self.sample_memory()
            return self.bridge
        except BaseException:
            self.mark_failed()
            self.stop()
            raise

    def read_log(self) -> str:
        """Read full contents of the process log so far."""
        if self.log_path is None:
            return ""
        try:
            return self.log_path.read_text(encoding="utf-8", errors="replace")
        except OSError:
            return ""

    def log_offset(self) -> int:
        """Return current byte length of the log file (for per-case error attribution)."""
        if self.log_path is None:
            return 0
        try:
            return self.log_path.stat().st_size
        except OSError:
            return 0

    def read_log_since(self, offset: int) -> list[str]:
        """Return log lines appended after `offset` bytes."""
        if self.log_path is None:
            return []
        try:
            with open(self.log_path, "rb") as f:
                f.seek(max(0, offset))
                raw = f.read()
            return raw.decode("utf-8", errors="replace").splitlines()
        except OSError:
            return []

    def tail_log(self, lines: int = 25) -> list[str]:
        all_lines = self.read_log().splitlines()
        return all_lines[-max(0, lines):]

    def _close_proc_only(self) -> None:
        if self.bridge is not None:
            try:
                self.bridge.close()
            except Exception:
                pass
            self.bridge = None
        if self.proc is not None:
            self.exit_code = _safe_terminate_pid(self.proc, grace_s=3.0)
            self.proc = None
        if self._log_handle is not None:
            try:
                self._log_handle.close()
            except OSError:
                pass
            self._log_handle = None

    def stop(self, *, save_log_to: str | Path | None = None) -> int | None:
        """Shut down cleanly via `quit`, kill only our PID if needed, and clean up run_dir.

        Keeps the log only when something failed or keep_log is True.
        """
        self.sample_memory()
        try:
            if self.bridge is not None and self.alive():
                try:
                    self.bridge.quit(timeout=5.0)
                except (BridgeError, BridgeDisconnectedError, BridgeTimeoutError, OSError):
                    pass
                if self.proc is not None:
                    try:
                        self.exit_code = self.proc.wait(timeout=8.0)
                    except subprocess.TimeoutExpired:
                        pass
        finally:
            self._close_proc_only()

        # Preserve log only on failure or explicit keep_log
        should_keep = self._failed_flag or self.keep_log
        if should_keep and self.log_path and self.log_path.is_file():
            if save_log_to is not None:
                dst = Path(save_log_to)
                dst.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(self.log_path, dst)
                self._preserved_log = dst
            else:
                self._preserved_log = self.log_path

        # Clean up temporary run directory (unless we kept the log inside it without save_log_to)
        if self.run_dir and self.run_dir.is_dir():
            if should_keep and save_log_to is None:
                # Remove everything except the log file to keep disk usage tiny
                for child in list(self.run_dir.iterdir()):
                    if self.log_path and child.resolve() == self.log_path.resolve():
                        continue
                    try:
                        if child.is_dir():
                            shutil.rmtree(child, ignore_errors=True)
                        else:
                            child.unlink(missing_ok=True)
                    except OSError:
                        pass
            else:
                shutil.rmtree(self.run_dir, ignore_errors=True)
                self.run_dir = None

        return self.exit_code

    @property
    def preserved_log(self) -> Path | None:
        return self._preserved_log

    def __enter__(self) -> "GameProcess":
        self.start()
        return self

    def __exit__(self, exc_type: Any, exc: Any, tb: Any) -> None:
        if exc_type is not None:
            self.mark_failed()
        self.stop()
