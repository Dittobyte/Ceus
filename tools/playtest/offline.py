#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Offline checks for Ceus that require no game process (stdlib only).

Reads game data strictly read-only from the owner's existing data folder
(extracted/romfs.bin or extracted/romfs/), never copying or modifying game files
and never embedding game text or mapping text in the repository.

Checks:
  1. romfs_index       - RomFS v1 header, directory/file tables, structural integrity
  2. app_config_rows   - Every bin/misc/app_config/*.bin FlatBuffer parses cleanly
  3. app_config_list   - Every config listed in app_config_list.bin exists in RomFS
  4. script_records    - Every script named in script_id_record_release.bin exists
  5. message_pairs     - bin/message/<lang>/**.{dat,tbl} headers, pairing, counts
  6. mod_merge         - Mods (mod.toml, changes/**/*.toml, asset overrides) parse,
                         reference valid keys, report conflicts, and merge cleanly
  7. scenarios_catalog - All tools/playtest/scenarios/* and regressions.md validate
"""
from __future__ import annotations

import json
import math
import os
from pathlib import Path
import struct
import time
import tomllib
from typing import Any, Iterator

from game import REPO_ROOT, find_data_dir
from scenario import (
    STATUS_FAILED,
    STATUS_NOT_REACHABLE,
    STATUS_OBSERVED,
    STATUS_TOOL_FAULT,
    discover_scenarios,
)

_EMPTY = 0xFFFFFFFF


# ---- Read-only RomFS reader (supports both romfs.bin and unpacked romfs/ dir) ----

class RomfsReader:
    """Read-only accessor for Nintendo Switch RomFS v1 image or unpacked directory."""

    def __init__(self, source: Path) -> None:
        self.source = Path(source)
        self.is_image = False
        self._fp = None
        self._entries: dict[str, tuple[int, int]] = {}  # rel_path -> (abs_offset, size)
        self._dir_root: Path | None = None
        self._load()

    def _load(self) -> None:
        img: Path | None = None
        folder: Path | None = None
        if self.source.is_file():
            img = self.source
        elif self.source.is_dir():
            for cand in (self.source / "extracted" / "romfs.bin", self.source / "romfs.bin"):
                if cand.is_file():
                    img = cand
                    break
            if img is None:
                for cand in (self.source / "extracted" / "romfs", self.source / "romfs", self.source):
                    if (cand / "bin").is_dir():
                        folder = cand
                        break

        if img is not None:
            self.is_image = True
            self._fp = open(img, "rb")
            self._index_image()
        elif folder is not None:
            self.is_image = False
            self._dir_root = folder
            for p in folder.rglob("*"):
                if p.is_file():
                    rel = p.relative_to(folder).as_posix()
                    self._entries[rel] = (0, p.stat().st_size)
        else:
            raise FileNotFoundError(f"no romfs.bin or unpacked romfs/ found under {self.source}")

    def _index_image(self) -> None:
        assert self._fp is not None
        self._fp.seek(0, os.SEEK_END)
        file_size = self._fp.tell()
        if file_size < 0x50:
            raise ValueError(f"romfs image too small ({file_size} bytes)")
        self._fp.seek(0)
        hdr = struct.unpack("<10Q", self._fp.read(0x50))
        hdr_sz, _dh_off, _dh_sz, dm_off, dm_sz, _fh_off, _fh_sz, fm_off, fm_sz, data_off = hdr
        if hdr_sz != 0x50:
            raise ValueError(f"unexpected RomFS header size: {hex(hdr_sz)}")
        if dm_off + dm_sz > file_size or fm_off + fm_sz > file_size:
            raise ValueError("RomFS metadata tables extend past end of file")

        self._fp.seek(dm_off)
        dm = self._fp.read(dm_sz)
        self._fp.seek(fm_off)
        fm = self._fp.read(fm_sz)

        stack: list[tuple[int, str]] = [(0, "")]
        visited_dirs: set[int] = set()
        while stack:
            off, prefix = stack.pop()
            if off in visited_dirs:
                raise ValueError(f"cycle in RomFS directory table at {off}")
            visited_dirs.add(off)
            if off + 24 > len(dm):
                raise ValueError(f"truncated RomFS directory entry at {off}")
            _parent, _sib, child_dir, child_file, _hnext, nlen = struct.unpack_from("<6I", dm, off)
            if off + 24 + nlen > len(dm):
                raise ValueError(f"truncated RomFS directory name at {off}")
            name = dm[off + 24 : off + 24 + nlen].decode("utf-8", errors="strict")
            cur = f"{prefix}/{name}" if (prefix and name) else (name or prefix)

            fo = child_file
            visited_files: set[int] = set()
            while fo != _EMPTY:
                if fo in visited_files:
                    raise ValueError(f"cycle in RomFS file table at {fo}")
                visited_files.add(fo)
                if fo + 32 > len(fm):
                    raise ValueError(f"truncated RomFS file entry at {fo}")
                _fp, fsib, foff, fsz, _fh, fnlen = struct.unpack_from("<IIQQII", fm, fo)
                if fo + 32 + fnlen > len(fm):
                    raise ValueError(f"truncated RomFS file name at {fo}")
                fname = fm[fo + 32 : fo + 32 + fnlen].decode("utf-8", errors="strict")
                rel = f"{cur}/{fname}" if cur else fname
                abs_off = data_off + foff
                if abs_off + fsz > file_size:
                    raise ValueError(f"RomFS file {rel!r} extends past end of image")
                self._entries[rel] = (abs_off, fsz)
                fo = fsib

            # Collect child dirs in sibling order
            children: list[int] = []
            do = child_dir
            while do != _EMPTY:
                if do + 24 > len(dm):
                    raise ValueError(f"truncated RomFS child dir offset {do}")
                children.append(do)
                do = struct.unpack_from("<I", dm, do + 4)[0]
            for c_off in reversed(children):
                stack.append((c_off, cur))

    def close(self) -> None:
        if self._fp is not None:
            self._fp.close()
            self._fp = None

    def __enter__(self) -> "RomfsReader":
        return self

    def __exit__(self, *args: Any) -> None:
        self.close()

    def __contains__(self, path: str) -> bool:
        return path in self._entries

    def __len__(self) -> int:
        return len(self._entries)

    def iter_paths(self, prefix: str = "") -> Iterator[str]:
        for p in self._entries:
            if not prefix or p.startswith(prefix):
                yield p

    def read(self, path: str) -> bytes:
        if path not in self._entries:
            raise KeyError(path)
        if self.is_image:
            assert self._fp is not None
            off, sz = self._entries[path]
            self._fp.seek(off)
            data = self._fp.read(sz)
            if len(data) != sz:
                raise IOError(f"short read for {path}: got {len(data)} of {sz}")
            return data
        assert self._dir_root is not None
        return (self._dir_root / path).read_bytes()


# ---- FlatBuffer & message parsers (mirroring Ceus's public modloader/src/cm_merge_*.c) ----

def _fb_u16(b: bytes, at: int) -> int:
    return struct.unpack_from("<H", b, at)[0]


def _fb_u32(b: bytes, at: int) -> int:
    return struct.unpack_from("<I", b, at)[0]


def _fb_i32(b: bytes, at: int) -> int:
    return struct.unpack_from("<i", b, at)[0]


def _fb_follow(b: bytes, at: int) -> int:
    if at < 0 or at + 4 > len(b):
        raise ValueError(f"FlatBuffer offset out of bounds at {at}")
    to = at + _fb_u32(b, at)
    if to <= at or to + 4 > len(b):
        raise ValueError(f"FlatBuffer pointer target out of bounds: {at} -> {to}")
    return to


def _fb_table_fields(b: bytes, table_at: int, max_fields: int) -> list[int]:
    if table_at < 0 or table_at + 4 > len(b):
        raise ValueError(f"table offset out of bounds: {table_at}")
    vt = table_at - _fb_i32(b, table_at)
    if vt < 0 or vt + 4 > len(b):
        raise ValueError(f"vtable out of bounds: {vt}")
    vlen = _fb_u16(b, vt)
    tsize = _fb_u16(b, vt + 2)
    if vlen < 4 or (vlen % 2) != 0 or vt + vlen > len(b) or tsize < 4 or table_at + tsize > len(b):
        raise ValueError(f"invalid vtable header at {vt} (vlen={vlen}, tsize={tsize})")
    nfields = (vlen - 4) // 2
    out = [0] * max(max_fields, nfields)
    for i in range(nfields):
        fo = _fb_u16(b, vt + 4 + 2 * i)
        if fo:
            if fo >= tsize:
                raise ValueError(f"field {i} offset {fo} >= table size {tsize}")
            out[i] = table_at + fo
    return out


def _fb_string(b: bytes, field_at: int) -> str:
    if not field_at:
        return ""
    to = _fb_follow(b, field_at)
    slen = _fb_u32(b, to)
    if to + 4 + slen > len(b):
        raise ValueError(f"FlatBuffer string out of bounds at {to} (len={slen})")
    return b[to + 4 : to + 4 + slen].decode("utf-8", errors="strict")


def parse_app_config(b: bytes) -> list[dict[str, Any]]:
    """Parse one `bin/misc/app_config/*.bin` FlatBuffer table into row dicts."""
    if len(b) > (64 << 20):
        raise ValueError("app_config file exceeds 64 MiB")
    root = _fb_follow(b, 0)
    rfields = _fb_table_fields(b, root, 1)
    if not rfields[0]:
        raise ValueError("app_config root missing entries vector")
    vec = _fb_follow(b, rfields[0])
    count = _fb_u32(b, vec)
    if vec + 4 + count * 4 > len(b):
        raise ValueError(f"app_config vector truncated (count={count})")
    rows: list[dict[str, Any]] = []
    for i in range(count):
        slot = vec + 4 + i * 4
        entry = _fb_follow(b, slot)
        ef = _fb_table_fields(b, entry, 7)
        if not ef[0]:
            raise ValueError(f"row[{i}] missing key field")
        key = _fb_string(b, ef[0])
        min_s = _fb_string(b, ef[3])
        max_s = _fb_string(b, ef[4])
        values: list[str] = []
        if ef[5]:
            vvec = _fb_follow(b, ef[5])
            nv = _fb_u32(b, vvec)
            if nv > 64 or vvec + 4 + nv * 4 > len(b):
                raise ValueError(f"row[{i}] values vector invalid (nv={nv})")
            for k in range(nv):
                values.append(_fb_string(b, vvec + 4 + k * 4))
        rows.append({"key": key, "values": values, "min": min_s, "max": max_s})
    return rows


def parse_flatbuffer_string_rows(b: bytes, string_field_indices: tuple[int, ...]) -> list[tuple[str, ...]]:
    """Parse a root-vector-of-tables FlatBuffer and extract selected string fields per row."""
    root = _fb_follow(b, 0)
    rfields = _fb_table_fields(b, root, 1)
    if not rfields[0]:
        raise ValueError("FlatBuffer root missing entries vector")
    vec = _fb_follow(b, rfields[0])
    count = _fb_u32(b, vec)
    if vec + 4 + count * 4 > len(b):
        raise ValueError(f"FlatBuffer vector truncated (count={count})")
    max_fi = max(string_field_indices) + 1
    out: list[tuple[str, ...]] = []
    for i in range(count):
        entry = _fb_follow(b, vec + 4 + i * 4)
        ef = _fb_table_fields(b, entry, max_fi)
        out.append(tuple(_fb_string(b, ef[fi]) for fi in string_field_indices))
    return out


def parse_message_tbl(b: bytes) -> list[str]:
    """Parse a `bin/message/**/*.tbl` (AHTB) label file into its list of labels."""
    if len(b) < 8 or b[:4] != b"AHTB":
        raise ValueError("missing AHTB header")
    count = struct.unpack_from("<I", b, 4)[0]
    if count == 0 or count > 65536 or count > len(b) // 11:
        raise ValueError(f"invalid AHTB count: {count}")
    labels: list[str] = []
    at = 8
    for i in range(count):
        if at + 10 > len(b):
            raise ValueError(f"truncated AHTB entry {i}")
        slen = struct.unpack_from("<H", b, at + 8)[0]
        if slen == 0 or at + 10 + slen > len(b) or b[at + 10 + slen - 1] != 0:
            raise ValueError(f"invalid AHTB string at entry {i}")
        labels.append(b[at + 10 : at + 10 + slen - 1].decode("utf-8", errors="replace"))
        at += 10 + slen
    return labels


def parse_message_dat_count(b: bytes) -> int:
    """Validate a `bin/message/**/*.dat` header and row table; return row count."""
    if len(b) < 20:
        raise ValueError("message .dat too short")
    n_sec, n_lines = struct.unpack_from("<HH", b, 0)
    pad, sec_off = struct.unpack_from("<II", b, 8)
    if n_sec != 1 or pad != 0 or sec_off != 16:
        raise ValueError(f"unexpected .dat header (sec={n_sec}, pad={pad}, off={sec_off})")
    sec = memoryview(b)[16:]
    if 4 + n_lines * 8 > len(sec):
        raise ValueError(f"truncated .dat row table (lines={n_lines})")
    for i in range(n_lines):
        off, chars, _flags = struct.unpack_from("<IHH", sec, 4 + i * 8)
        if off + chars * 2 > len(sec):
            raise ValueError(f".dat line[{i}] out of bounds")
    return n_lines


# ---- Individual offline checks ----

def _make_check(name: str, status: str, reason: str, elapsed_s: float, details: dict[str, Any] | None = None) -> dict[str, Any]:
    return {
        "name": f"offline/{name}",
        "level": "offline",
        "status": status,
        "reason": reason,
        "elapsed_s": round(elapsed_s, 4),
        "subcases": 1,
        "observed_data": details or {},
    }


def check_romfs_index(romfs: RomfsReader) -> dict[str, Any]:
    t0 = time.monotonic()
    total = len(romfs)
    if total == 0:
        return _make_check("romfs_index", STATUS_FAILED, "RomFS contains 0 files", time.monotonic() - t0)
    has_app_cfg = any(romfs.iter_paths("bin/misc/app_config/"))
    if not has_app_cfg:
        return _make_check(
            "romfs_index",
            STATUS_FAILED,
            "missing bin/misc/app_config/ in RomFS",
            time.monotonic() - t0,
            {"file_count": total},
        )
    return _make_check(
        "romfs_index",
        STATUS_OBSERVED,
        f"indexed {total} files cleanly",
        time.monotonic() - t0,
        {"file_count": total, "is_image": romfs.is_image},
    )


def check_app_configs(romfs: RomfsReader) -> dict[str, Any]:
    t0 = time.monotonic()
    cfg_paths = sorted(
        p for p in romfs.iter_paths("bin/misc/app_config/")
        if p.endswith(".bin") and not p.endswith("/app_config_list.bin")
    )
    if not cfg_paths:
        return _make_check("app_config_rows", STATUS_NOT_REACHABLE, "no app_config/*.bin files found", time.monotonic() - t0)

    total_rows = 0
    errors: list[str] = []
    inverted_bounds = 0
    for path in cfg_paths:
        try:
            rows = parse_app_config(romfs.read(path))
            total_rows += len(rows)
            for row in rows:
                if not row["key"]:
                    errors.append(f"{path}: empty key")
                # Check numeric min/max consistency (only report inverted bounds as metric, fail on corrupt parse)
                if row["min"] and row["max"]:
                    try:
                        lo, hi = float(row["min"]), float(row["max"])
                        if math.isfinite(lo) and math.isfinite(hi) and lo > hi:
                            inverted_bounds += 1
                    except ValueError:
                        pass
        except Exception as exc:
            errors.append(f"{path}: {exc}")

    if errors:
        return _make_check(
            "app_config_rows",
            STATUS_FAILED,
            f"{len(errors)} error(s): {errors[0]}",
            time.monotonic() - t0,
            {"files": len(cfg_paths), "rows": total_rows, "errors": errors[:10]},
        )
    return _make_check(
        "app_config_rows",
        STATUS_OBSERVED,
        f"{len(cfg_paths)} config files, {total_rows} rows valid",
        time.monotonic() - t0,
        {"files": len(cfg_paths), "rows": total_rows, "inverted_min_max_rows": inverted_bounds},
    )


def check_app_config_list(romfs: RomfsReader) -> dict[str, Any]:
    t0 = time.monotonic()
    list_path = "bin/misc/app_config/app_config_list.bin"
    if list_path not in romfs:
        return _make_check("app_config_list", STATUS_NOT_REACHABLE, f"{list_path} absent", time.monotonic() - t0)
    try:
        entries = parse_flatbuffer_string_rows(romfs.read(list_path), (1,))
    except Exception as exc:
        return _make_check("app_config_list", STATUS_FAILED, f"parse error: {exc}", time.monotonic() - t0)

    missing: list[str] = []
    checked = 0
    for (xlsx_name,) in entries:
        if not xlsx_name:
            continue
        checked += 1
        stem = Path(xlsx_name).stem
        expected = f"bin/misc/app_config/{stem}.bin"
        if expected not in romfs:
            missing.append(expected)
    if missing:
        return _make_check(
            "app_config_list",
            STATUS_FAILED,
            f"{len(missing)} listed config file(s) missing from RomFS (first: {missing[0]})",
            time.monotonic() - t0,
            {"listed": checked, "missing_count": len(missing)},
        )
    return _make_check(
        "app_config_list",
        STATUS_OBSERVED,
        f"all {checked} listed app_config files exist",
        time.monotonic() - t0,
        {"listed": checked},
    )


def check_script_records(romfs: RomfsReader) -> dict[str, Any]:
    t0 = time.monotonic()
    rec_path = "bin/event/script_id_record_release.bin"
    if rec_path not in romfs:
        return _make_check("script_records", STATUS_NOT_REACHABLE, f"{rec_path} absent", time.monotonic() - t0)
    try:
        entries = parse_flatbuffer_string_rows(romfs.read(rec_path), (2,))
    except Exception as exc:
        return _make_check("script_records", STATUS_FAILED, f"parse error: {exc}", time.monotonic() - t0)

    missing: list[str] = []
    checked = 0
    for (script_path,) in entries:
        if not script_path:
            continue
        checked += 1
        norm = script_path.replace("\\", "/").lstrip("/")
        if norm not in romfs:
            missing.append(norm)
    if missing:
        return _make_check(
            "script_records",
            STATUS_FAILED,
            f"{len(missing)} of {checked} recorded scripts missing from RomFS",
            time.monotonic() - t0,
            {"checked": checked, "missing_count": len(missing)},
        )
    return _make_check(
        "script_records",
        STATUS_OBSERVED,
        f"all {checked} recorded scripts exist in RomFS",
        time.monotonic() - t0,
        {"checked": checked},
    )


def check_message_pairs(romfs: RomfsReader) -> dict[str, Any]:
    t0 = time.monotonic()
    dats = sorted(
        p for p in romfs.iter_paths("bin/message/")
        if p.endswith(".dat")
        and not p.startswith("bin/message/grammar/")
        and not p.startswith("bin/message/sort_string/")
    )
    if not dats:
        return _make_check("message_pairs", STATUS_NOT_REACHABLE, "no bin/message/*.dat files found", time.monotonic() - t0)

    checked = 0
    paired = 0
    errors: list[str] = []
    for dat_path in dats:
        checked += 1
        try:
            n_lines = parse_message_dat_count(romfs.read(dat_path))
        except Exception as exc:
            errors.append(f"{dat_path}: {exc}")
            continue
        tbl_path = dat_path[:-4] + ".tbl"
        if tbl_path in romfs:
            paired += 1
            try:
                labels = parse_message_tbl(romfs.read(tbl_path))
                # AHTB includes a trailing sentinel entry (so len(labels) == n_lines + 1)
                if len(labels) not in (n_lines, n_lines + 1):
                    errors.append(f"{tbl_path}: label count {len(labels)} vs .dat lines {n_lines}")
            except Exception as exc:
                errors.append(f"{tbl_path}: {exc}")

    if errors:
        return _make_check(
            "message_pairs",
            STATUS_FAILED,
            f"{len(errors)} message file error(s): {errors[0]}",
            time.monotonic() - t0,
            {"dat_checked": checked, "paired": paired, "error_count": len(errors)},
        )
    return _make_check(
        "message_pairs",
        STATUS_OBSERVED,
        f"{checked} message .dat files valid ({paired} paired with .tbl)",
        time.monotonic() - t0,
        {"dat_checked": checked, "paired": paired},
    )


def _check_brace_syntax(text: str) -> str | None:
    """Validate Ceus message changes-file brace syntax (`{{`, `{0114 0000}`, `{=E305}`)."""
    i = 0
    n = len(text)
    while i < n:
        if text[i] == "{":
            if i + 1 < n and text[i + 1] == "{":
                i += 2
                continue
            close = text.find("}", i + 1)
            if close < 0:
                return "unclosed '{' in message text"
            inner = text[i + 1 : close].strip()
            if not inner:
                return "empty '{}' code in message text"
            if inner.startswith("="):
                hx = inner[1:]
                if len(hx) != 4 or any(c not in "0123456789abcdefABCDEF" for c in hx):
                    return f"invalid raw char code '{{{inner}}}'"
            else:
                for tok in inner.split():
                    if len(tok) != 4 or any(c not in "0123456789abcdefABCDEF" for c in tok):
                        return f"invalid hex tag token {tok!r} in '{{{inner}}}'"
            i = close + 1
        else:
            i += 1
    return None


def check_mods_dir(mods_dir: Path, romfs: RomfsReader | None = None) -> dict[str, Any]:
    """Validate all mods in mods_dir: mod.toml, changes/*.toml, asset files, and cross-mod merges."""
    t0 = time.monotonic()
    if not mods_dir.is_dir():
        return _make_check("mod_merge", STATUS_NOT_REACHABLE, f"mods folder not found: {mods_dir}", time.monotonic() - t0)

    mod_dirs = sorted(
        p for p in mods_dir.iterdir()
        if p.is_dir() and not p.name.startswith(".") and not p.name.startswith("_")
    )
    if not mod_dirs:
        return _make_check("mod_merge", STATUS_NOT_REACHABLE, f"no mod folders in {mods_dir}", time.monotonic() - t0)

    errors: list[str] = []
    conflicts: list[str] = []
    # Track merged key ownership per target game path: target_path -> {key: (mod_name, value)}
    merged_keys: dict[str, dict[str, tuple[str, Any]]] = {}
    base_config_cache: dict[str, dict[str, list[str]]] = {}
    base_label_cache: dict[str, set[str]] = {}
    changes_checked = 0
    assets_checked = 0

    for mod_path in mod_dirs:
        mod_name = mod_path.name
        manifest = mod_path / "mod.toml"
        if manifest.is_file():
            try:
                meta = tomllib.loads(manifest.read_text(encoding="utf-8"))
                if not isinstance(meta, dict):
                    errors.append(f"{mod_name}/mod.toml: root must be a table")
            except Exception as exc:
                errors.append(f"{mod_name}/mod.toml: {exc}")

        # 1. Validate changes/**/*.toml
        changes_root = mod_path / "changes"
        if changes_root.is_dir():
            for toml_file in sorted(changes_root.rglob("*.toml")):
                changes_checked += 1
                rel_target = toml_file.relative_to(changes_root).as_posix()[:-5]  # strip .toml
                try:
                    data = tomllib.loads(toml_file.read_text(encoding="utf-8"))
                except Exception as exc:
                    errors.append(f"{mod_name}/changes/{rel_target}.toml: invalid TOML: {exc}")
                    continue

                if rel_target.startswith("bin/misc/app_config/") and rel_target.endswith(".bin"):
                    if romfs is not None:
                        if rel_target not in romfs:
                            errors.append(f"{mod_name}: target {rel_target} does not exist in RomFS")
                            continue
                        if rel_target not in base_config_cache:
                            rows = parse_app_config(romfs.read(rel_target))
                            base_config_cache[rel_target] = {r["key"]: r["values"] for r in rows}
                        valid_keys = base_config_cache[rel_target]
                    else:
                        valid_keys = None

                    target_map = merged_keys.setdefault(rel_target, {})
                    for key, val in data.items():
                        if isinstance(val, dict):
                            errors.append(f"{mod_name}/{rel_target}.toml: unexpected table for key {key!r}")
                            continue
                        if valid_keys is not None and key not in valid_keys:
                            errors.append(f"{mod_name}/{rel_target}.toml: unknown setting key {key!r}")
                            continue
                        if key in target_map and target_map[key][1] != val:
                            conflicts.append(
                                f"{rel_target}::{key} ({mod_name} overrides {target_map[key][0]})"
                            )
                        target_map[key] = (mod_name, val)

                elif rel_target.startswith("bin/message/") and rel_target.endswith(".dat"):
                    tbl_target = rel_target[:-4] + ".tbl"
                    if romfs is not None and tbl_target in romfs and tbl_target not in base_label_cache:
                        base_label_cache[tbl_target] = set(parse_message_tbl(romfs.read(tbl_target)))
                    valid_labels = base_label_cache.get(tbl_target)
                    target_map = merged_keys.setdefault(rel_target, {})
                    for key, val in data.items():
                        if key == "new" and isinstance(val, dict):
                            for nkey, nval in val.items():
                                if not isinstance(nval, str):
                                    errors.append(f"{mod_name}/{rel_target}.toml: [new].{nkey} must be string")
                                else:
                                    b_err = _check_brace_syntax(nval)
                                    if b_err:
                                        errors.append(f"{mod_name}/{rel_target}.toml: [new].{nkey}: {b_err}")
                            continue
                        if not isinstance(val, str):
                            errors.append(f"{mod_name}/{rel_target}.toml: {key} must be string")
                            continue
                        if valid_labels is not None and key not in valid_labels:
                            errors.append(f"{mod_name}/{rel_target}.toml: unknown message label {key!r}")
                        b_err = _check_brace_syntax(val)
                        if b_err:
                            errors.append(f"{mod_name}/{rel_target}.toml: {key}: {b_err}")
                        if key in target_map and target_map[key][1] != val:
                            conflicts.append(
                                f"{rel_target}::{key} ({mod_name} overrides {target_map[key][0]})"
                            )
                        target_map[key] = (mod_name, val)

        # 2. Validate loose asset overrides (assets/ or romfs/)
        for sub_name in ("assets", "romfs"):
            sub_dir = mod_path / sub_name
            if not sub_dir.is_dir():
                continue
            for asset in sorted(sub_dir.rglob("*")):
                if not asset.is_file():
                    continue
                assets_checked += 1
                rel_asset = asset.relative_to(sub_dir).as_posix()
                try:
                    raw = asset.read_bytes()
                    if rel_asset.startswith("bin/misc/app_config/") and rel_asset.endswith(".bin") and not rel_asset.endswith("/app_config_list.bin"):
                        parse_app_config(raw)
                    elif rel_asset.startswith("bin/message/") and rel_asset.endswith(".dat"):
                        parse_message_dat_count(raw)
                    elif rel_asset.startswith("bin/message/") and rel_asset.endswith(".tbl"):
                        parse_message_tbl(raw)
                    elif rel_asset.endswith(".json"):
                        json.loads(raw.decode("utf-8"))
                except Exception as exc:
                    errors.append(f"{mod_name}/{sub_name}/{rel_asset}: {exc}")

    if errors:
        return _make_check(
            "mod_merge",
            STATUS_FAILED,
            f"{len(errors)} mod error(s): {errors[0]}",
            time.monotonic() - t0,
            {
                "mods": len(mod_dirs),
                "changes_checked": changes_checked,
                "assets_checked": assets_checked,
                "conflicts": conflicts[:20],
                "errors": errors[:20],
            },
        )
    return _make_check(
        "mod_merge",
        STATUS_OBSERVED,
        f"{len(mod_dirs)} mod(s) valid ({changes_checked} changes, {assets_checked} assets, {len(conflicts)} conflict(s))",
        time.monotonic() - t0,
        {
            "mods": len(mod_dirs),
            "changes_checked": changes_checked,
            "assets_checked": assets_checked,
            "conflicts": conflicts[:20],
        },
    )


def check_scenarios_and_catalog(playtest_dir: Path | None = None) -> dict[str, Any]:
    t0 = time.monotonic()
    root = playtest_dir or Path(__file__).resolve().parent
    errors: list[str] = []
    scenarios_count = 0
    try:
        scenarios = discover_scenarios(root / "scenarios")
        scenarios_count = len(scenarios)
    except Exception as exc:
        errors.append(f"scenarios: {exc}")

    catalog = root / "regressions.md"
    catalog_rows = 0
    if catalog.is_file():
        try:
            import coverage
            rows = coverage.parse_catalog(catalog, tools_dir=root)
            catalog_rows = len(rows)
        except Exception as exc:
            errors.append(f"regressions.md: {exc}")

    if errors:
        return _make_check(
            "scenarios_catalog",
            STATUS_FAILED,
            "; ".join(errors),
            time.monotonic() - t0,
            {"scenarios": scenarios_count, "catalog_rows": catalog_rows},
        )
    return _make_check(
        "scenarios_catalog",
        STATUS_OBSERVED,
        f"{scenarios_count} scenarios and {catalog_rows} regression rows valid",
        time.monotonic() - t0,
        {"scenarios": scenarios_count, "catalog_rows": catalog_rows},
    )


def run_offline_suite(
    *,
    data_dir: str | Path | None = None,
    mods_dir: str | Path | None = None,
    playtest_dir: Path | None = None,
) -> list[dict[str, Any]]:
    """Run all offline checks and return a list of standard playtest result rows."""
    results: list[dict[str, Any]] = []
    resolved_data = Path(data_dir) if data_dir else find_data_dir()

    romfs: RomfsReader | None = None
    if resolved_data is not None:
        try:
            romfs = RomfsReader(resolved_data)
        except Exception as exc:
            results.append(_make_check("romfs_index", STATUS_TOOL_FAULT, f"cannot open RomFS: {exc}", 0.0))
            romfs = None

    try:
        if romfs is not None:
            results.append(check_romfs_index(romfs))
            results.append(check_app_configs(romfs))
            results.append(check_app_config_list(romfs))
            results.append(check_script_records(romfs))
            results.append(check_message_pairs(romfs))
        elif not results:
            for name in ("romfs_index", "app_config_rows", "app_config_list", "script_records", "message_pairs"):
                results.append(_make_check(name, STATUS_NOT_REACHABLE, "game data folder not found (pass --data)", 0.0))

        # Check explicit mods dir, or fallback to repo's modloader/examples if present
        resolved_mods: Path | None = Path(mods_dir) if mods_dir else None
        if resolved_mods is None:
            examples = REPO_ROOT / "modloader" / "examples"
            if examples.is_dir():
                resolved_mods = examples
        if resolved_mods is not None:
            results.append(check_mods_dir(resolved_mods, romfs))
        else:
            results.append(_make_check("mod_merge", STATUS_NOT_REACHABLE, "no mods folder specified (pass --mods)", 0.0))

        results.append(check_scenarios_and_catalog(playtest_dir))
    finally:
        if romfs is not None:
            romfs.close()

    return results
