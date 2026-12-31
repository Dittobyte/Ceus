#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Scenario loader, validator, table expander, and executor for Ceus playtests.

Supports three formats:
  1. Plain text (`.scn` / `.txt`): simple directive + table + command + expectation syntax
  2. JSON (`.json`): structured equivalent for tools and generators
  3. Python (`.py`): custom `run(game)` function with optional `META` dict

Rule number one: scenarios never reimplement game rules. Expectations check
invariants (ok, non-zero, range, near, contains, before/after delta) and
`record` captures game outputs for `compare.py`.
"""
from __future__ import annotations

from dataclasses import dataclass, field
import importlib.util
import itertools
import json
import math
from pathlib import Path
import re
import time
from typing import Any, Callable, Sequence

from bridge import (
    BridgeClient,
    BridgeCommandError,
    BridgeDisconnectedError,
    BridgeError,
    BridgeResultTooLargeError,
    BridgeTimeoutError,
    LEVEL_ORDER,
    VALID_LEVELS,
    command_head,
)

STATUS_OBSERVED = "observed"
STATUS_FAILED = "failed"
STATUS_NOT_REACHABLE = "not reachable"
STATUS_TOOL_FAULT = "tool fault"
VALID_STATUSES = (STATUS_OBSERVED, STATUS_FAILED, STATUS_NOT_REACHABLE, STATUS_TOOL_FAULT)

_PLACEHOLDER_RE = re.compile(r"\{([A-Za-z_][A-Za-z0-9_]*)\}")
_RANGE_RE = re.compile(r"^(-?\d+)\s*\.\.\s*(-?\d+)(?:\s+step\s+(\d+))?$")
_WAIT_RE = re.compile(
    r"^(\S+)\s+(==|!=|<|<=|>|>=|contains|exists)?\s*(.*?)\s+(\d+)\s+ticks?$",
    re.I,
)
_EXPECT_OPS = ("==", "!=", "<=", ">=", "<", ">", "in", "near", "contains", "nonzero", "nonempty", "exists", "true", "false")

# Static hints for --plan level inference when no live bridge `help` is connected yet.
_STATIC_LEVEL_HINTS: dict[str, str] = {
    "player.pos": "frozen",
    "player.warp": "frozen",
    "bag.give": "frozen",
    "bag.count": "frozen",
    "world.time": "frozen",
    "world.weather": "frozen",
    "poke.spawn": "frozen",
    "lab.save": "frozen",
    "lab.load": "frozen",
    "lab.step": "full",
    "lab.pause": "full",
    "lab.run": "full",
    "lab.speed": "full",
    "lab.freeze": "full",
    "input.press": "full",
    "input.stick": "full",
    "area.warp": "full",
    "options.open": "full",
    "options.close": "full",
    "poke.catch": "full",
    "battle.start": "full",
    "battle.move": "full",
    "quest.start": "full",
    "quest.advance": "full",
    "quest.state": "full",
    "save.write": "full",
    "save.reload": "full",
}


class ScenarioParseError(ValueError):
    """Raised when a scenario file has invalid syntax or schema."""


class ExpectationError(AssertionError):
    """Raised when a scenario expectation fails against live game data."""


class NotReachableError(RuntimeError):
    """Raised when a scenario cannot run because a command/prerequisite is missing."""


@dataclass
class Step:
    kind: str  # "cmd" | "expect" | "wait_for" | "save_var" | "record" | "reset"
    raw: str
    args: dict[str, Any] = field(default_factory=dict)
    line: int = 0


@dataclass
class Scenario:
    name: str
    path: Path
    format: str  # "text" | "json" | "python"
    declared_level: str | None = None  # None means "auto"
    description: str = ""
    save: str | None = None
    mods: str | None = None
    tags: list[str] = field(default_factory=list)
    requires: list[str] = field(default_factory=list)
    batch: bool = True
    reset_between_rows: bool = True
    timeout: float = 30.0
    rows: list[dict[str, Any]] = field(default_factory=list)
    steps: list[Step] = field(default_factory=list)
    py_run: Callable[[Any], Any] | None = None

    @property
    def is_table(self) -> bool:
        return len(self.rows) > 0

    @property
    def case_count(self) -> int:
        return len(self.rows) if self.rows else 1

    def referenced_commands(self) -> list[str]:
        """Collect all bridge command names referenced statically by this scenario."""
        found: list[str] = []
        seen: set[str] = set()

        def add(name: str) -> None:
            if name and not name.startswith("{") and name not in seen:
                seen.add(name)
                found.append(name)

        for req in self.requires:
            add(req)
        for step in self.steps:
            if step.kind == "cmd":
                add(command_head(step.args["cmd"]))
            elif step.kind == "wait_for":
                target = step.args.get("target", "")
                if target.startswith("state.") or target == "state":
                    add("state")
                elif "." in target:
                    # Wait target could be a command like `player.pos` or `quest.state`
                    add(target)
                add("lab.step")
            elif step.kind == "expect":
                qcmd = step.args.get("query_cmd")
                if qcmd:
                    add(command_head(qcmd))
        return found

    def infer_level(self, help_map: dict[str, dict[str, Any]] | None = None) -> str:
        """Compute the cheapest level ('code', 'frozen', 'full') required for this scenario."""
        if self.declared_level in VALID_LEVELS:
            return self.declared_level
        best = "code"
        for cmd in self.referenced_commands():
            lvl: str | None = None
            if help_map and cmd in help_map:
                lvl = help_map[cmd].get("level")
            elif cmd in _STATIC_LEVEL_HINTS:
                lvl = _STATIC_LEVEL_HINTS[cmd]
            if lvl in LEVEL_ORDER and LEVEL_ORDER[lvl] > LEVEL_ORDER[best]:
                best = lvl
        if self.save and LEVEL_ORDER[best] < LEVEL_ORDER["full"]:
            # A named save file requires full boot unless explicitly marked frozen
            best = "full"
        return best

    def can_bulk_batch(self) -> bool:
        """True when a table scenario's rows can be executed in bulk via `batch` RPC."""
        if not self.batch or not self.rows or self.format == "python":
            return False
        if not self.steps:
            return False
        # Only pure stateless rows (cmd + expect + record, no wait_for / save_var / reset)
        # and no separate query commands inside expect.
        for step in self.steps:
            if step.kind not in ("cmd", "expect", "record"):
                return False
            if step.kind == "expect" and step.args.get("query_cmd"):
                return False
        return True


def _parse_scalar(text: str) -> Any:
    s = text.strip()
    if not s:
        return ""
    if (s.startswith('"') and s.endswith('"')) or (s.startswith("'") and s.endswith("'")):
        try:
            return json.loads(s) if s.startswith('"') else s[1:-1]
        except json.JSONDecodeError:
            return s[1:-1]
    low = s.lower()
    if low == "true":
        return True
    if low == "false":
        return False
    if low == "null" or low == "none":
        return None
    try:
        return int(s, 0)
    except ValueError:
        pass
    try:
        val = float(s)
        if math.isfinite(val):
            return val
    except ValueError:
        pass
    return s


def _parse_table_values(expr: str, lineno: int, path: Path) -> list[Any]:
    s = expr.strip()
    m = _RANGE_RE.match(s)
    if m:
        lo, hi = int(m.group(1)), int(m.group(2))
        step = int(m.group(3)) if m.group(3) else (1 if hi >= lo else -1)
        if step <= 0:
            raise ScenarioParseError(f"{path}:{lineno}: range step must be > 0")
        if hi >= lo:
            return list(range(lo, hi + 1, step))
        return list(range(lo, hi - 1, -step))
    if s.startswith("["):
        try:
            parsed = json.loads(s)
            if isinstance(parsed, list):
                return parsed
        except json.JSONDecodeError:
            pass
        inner = s.strip("[]").strip()
        if not inner:
            return []
        return [_parse_scalar(part) for part in inner.split(",")]
    # Comma-separated shorthand
    return [_parse_scalar(part) for part in s.split(",") if part.strip()]


def _parse_expect_line(rest: str, lineno: int, path: Path) -> Step:
    s = rest.strip()
    if not s:
        raise ScenarioParseError(f"{path}:{lineno}: empty expect directive")
    if s.lower() == "ok":
        return Step(kind="expect", raw=rest, args={"mode": "ok"}, line=lineno)
    if s.lower() == "error":
        return Step(kind="expect", raw=rest, args={"mode": "error"}, line=lineno)

    tokens = s.split()
    op_idx: int | None = None
    op_val: str | None = None
    for idx in range(1, len(tokens)):
        if tokens[idx] in _EXPECT_OPS:
            op_idx = idx
            op_val = tokens[idx]
            break

    if op_idx is None or op_val is None:
        raise ScenarioParseError(
            f"{path}:{lineno}: expect needs an operator ({', '.join(_EXPECT_OPS)}): {rest!r}"
        )

    lhs = " ".join(tokens[:op_idx]).strip()
    rhs_tokens = tokens[op_idx + 1 :]
    rhs = " ".join(rhs_tokens).strip()

    # Determine whether LHS is a bridge query command (has a space like `bag.count ITEM`,
    # or is a dotted command like `player.pos` / `lab.info` / `state.<field>`).
    # Bare `state` refers to the `"state"` field in the prior command's JSON result.
    query_cmd: str | None = None
    field_path = lhs
    if " " in lhs:
        query_cmd = lhs
        field_path = ""
    elif lhs in ("player.pos", "lab.info"):
        query_cmd = lhs
        field_path = ""
    elif lhs.startswith("state."):
        query_cmd = "state"
        field_path = lhs[len("state."):]

    args: dict[str, Any] = {
        "mode": "check",
        "op": op_val,
        "field": field_path,
        "query_cmd": query_cmd,
        "rhs": rhs,
        "rhs_tokens": rhs_tokens,
    }
    if op_val in ("==", "!=", "<", "<=", ">", ">=", "contains") and not rhs:
        raise ScenarioParseError(f"{path}:{lineno}: expect operator {op_val!r} requires a value")
    if op_val == "in" and ".." not in rhs:
        raise ScenarioParseError(f"{path}:{lineno}: expect 'in' requires 'lo..hi', got {rhs!r}")
    if op_val == "near" and len(rhs_tokens) < 3:
        raise ScenarioParseError(f"{path}:{lineno}: expect 'near' requires 'x y z [tol]'")
    return Step(kind="expect", raw=rest, args=args, line=lineno)


def _parse_wait_line(rest: str, lineno: int, path: Path) -> Step:
    s = rest.strip()
    m = _WAIT_RE.match(s)
    if not m:
        raise ScenarioParseError(
            f"{path}:{lineno}: wait-for syntax is 'wait-for <target> [op] <value> <N> ticks', got {rest!r}"
        )
    target = m.group(1)
    op = m.group(2) or "=="
    val = m.group(3).strip()
    ticks = int(m.group(4))
    if ticks <= 0:
        raise ScenarioParseError(f"{path}:{lineno}: wait-for ticks must be > 0")
    return Step(
        kind="wait_for",
        raw=rest,
        args={"target": target, "op": op, "value": val, "ticks": ticks},
        line=lineno,
    )


def _merge_column_tables(
    col_tables: list[tuple[str, list[Any]]],
    pipe_rows: list[dict[str, Any]],
) -> list[dict[str, Any]]:
    rows = [dict(r) for r in pipe_rows]
    if col_tables:
        keys = [k for k, _ in col_tables]
        val_lists = [vals for _, vals in col_tables]
        prod_rows = [dict(zip(keys, combo)) for combo in itertools.product(*val_lists)]
        if not rows:
            rows = prod_rows
        else:
            combined: list[dict[str, Any]] = []
            for base in rows:
                for extra in prod_rows:
                    merged = dict(base)
                    merged.update(extra)
                    combined.append(merged)
            rows = combined
    return rows


def parse_text_scenario(path: Path, rel_name: str | None = None) -> Scenario:
    """Parse a plain-text `.scn` / `.txt` scenario file."""
    text = path.read_text(encoding="utf-8")
    lines = text.splitlines()
    name = rel_name or path.stem
    declared_level: str | None = None
    description = ""
    save: str | None = None
    mods: str | None = None
    tags: list[str] = []
    requires: list[str] = []
    batch = True
    reset_between_rows = True
    timeout = 30.0
    col_tables: list[tuple[str, list[Any]]] = []
    pipe_rows: list[dict[str, Any]] = []
    steps: list[Step] = []

    i = 0
    while i < len(lines):
        lineno = i + 1
        raw = lines[i]
        stripped = raw.strip()
        if not stripped or stripped.startswith("#"):
            i += 1
            continue

        # Multi-column table block: `table:` followed by indented `col1 | col2` header and rows
        if stripped == "table:" or stripped.startswith("table ") and stripped.endswith(":"):
            i += 1
            block_lines: list[tuple[int, str]] = []
            while i < len(lines):
                sub = lines[i]
                sub_s = sub.strip()
                if not sub_s or sub_s.startswith("#"):
                    i += 1
                    continue
                if sub[0] in (" ", "\t") or "|" in sub_s:
                    if not sub[0] in (" ", "\t") and "|" not in sub_s:
                        break
                    block_lines.append((i + 1, sub_s))
                    i += 1
                else:
                    break
            if len(block_lines) < 2:
                raise ScenarioParseError(f"{path}:{lineno}: table block needs a header and at least one row")
            headers = [h.strip() for h in block_lines[0][1].split("|")]
            if not all(headers):
                raise ScenarioParseError(f"{path}:{block_lines[0][0]}: empty column name in table header")
            for r_ln, r_txt in block_lines[1:]:
                cells = [c.strip() for c in r_txt.split("|")]
                if len(cells) != len(headers):
                    raise ScenarioParseError(
                        f"{path}:{r_ln}: expected {len(headers)} table columns, got {len(cells)}"
                    )
                pipe_rows.append({h: _parse_scalar(c) for h, c in zip(headers, cells)})
            continue

        parts = stripped.split(None, 1)
        head = parts[0].lower()
        rest = parts[1].strip() if len(parts) > 1 else ""

        if head == "name":
            if not rest:
                raise ScenarioParseError(f"{path}:{lineno}: empty name")
            name = rest
        elif head == "description":
            description = rest
        elif head == "level":
            lvl = rest.lower()
            if lvl == "auto":
                declared_level = None
            elif lvl in VALID_LEVELS:
                declared_level = lvl
            else:
                raise ScenarioParseError(f"{path}:{lineno}: invalid level {rest!r} (expected code|frozen|full|auto)")
        elif head == "save":
            save = rest or None
        elif head == "mods":
            mods = rest or None
        elif head == "tags":
            tags.extend(t.strip() for t in rest.replace(",", " ").split() if t.strip())
        elif head == "requires":
            requires.extend(r.strip() for r in rest.replace(",", " ").split() if r.strip())
        elif head == "batch":
            if rest.lower() in ("on", "true", "1", "yes"):
                batch = True
            elif rest.lower() in ("off", "false", "0", "no"):
                batch = False
            else:
                raise ScenarioParseError(f"{path}:{lineno}: batch must be on|off, got {rest!r}")
        elif head == "reset":
            if rest.lower() in ("on", "true", "1", "yes"):
                reset_between_rows = True
            elif rest.lower() in ("off", "false", "0", "no"):
                reset_between_rows = False
            elif rest == "":
                steps.append(Step(kind="reset", raw=stripped, line=lineno))
            else:
                raise ScenarioParseError(f"{path}:{lineno}: reset must be on|off or bare 'reset'")
        elif head == "timeout":
            try:
                timeout = float(rest)
            except ValueError as exc:
                raise ScenarioParseError(f"{path}:{lineno}: invalid timeout {rest!r}") from exc
            if timeout <= 0:
                raise ScenarioParseError(f"{path}:{lineno}: timeout must be > 0")
        elif head == "table":
            if "=" not in rest:
                raise ScenarioParseError(f"{path}:{lineno}: table syntax is 'table <col> = <range|list>'")
            col, expr = rest.split("=", 1)
            col = col.strip()
            if not col:
                raise ScenarioParseError(f"{path}:{lineno}: empty table column name")
            vals = _parse_table_values(expr, lineno, path)
            if not vals:
                raise ScenarioParseError(f"{path}:{lineno}: table column {col!r} has no values")
            col_tables.append((col, vals))
        elif head in ("do", "cmd"):
            if not rest:
                raise ScenarioParseError(f"{path}:{lineno}: empty command after {head}")
            steps.append(Step(kind="cmd", raw=rest, args={"cmd": rest}, line=lineno))
        elif head == "repeat":
            sub = rest.split(None, 1)
            if len(sub) < 2:
                raise ScenarioParseError(f"{path}:{lineno}: repeat syntax is 'repeat <N> <cmd>'")
            try:
                count = int(sub[0])
            except ValueError as exc:
                raise ScenarioParseError(f"{path}:{lineno}: invalid repeat count {sub[0]!r}") from exc
            if count < 1 or count > 10000:
                raise ScenarioParseError(f"{path}:{lineno}: repeat count out of range (1..10000): {count}")
            for _ in range(count):
                steps.append(Step(kind="cmd", raw=sub[1], args={"cmd": sub[1]}, line=lineno))
        elif head == "expect":
            steps.append(_parse_expect_line(rest, lineno, path))
        elif head == "wait-for":
            steps.append(_parse_wait_line(rest, lineno, path))
        elif head == "save-var":
            sub = rest.split(None, 1)
            if len(sub) != 2:
                raise ScenarioParseError(f"{path}:{lineno}: save-var syntax is 'save-var <var> <field>'")
            steps.append(Step(kind="save_var", raw=rest, args={"var": sub[0], "field": sub[1]}, line=lineno))
        elif head == "record":
            steps.append(Step(kind="record", raw=rest, args={"key": rest or "value"}, line=lineno))
        else:
            # Allow bare bridge commands (e.g., `ping`, `poke.stats {species} {level}`)
            steps.append(Step(kind="cmd", raw=stripped, args={"cmd": stripped}, line=lineno))
        i += 1

    if not steps:
        raise ScenarioParseError(f"{path}: scenario has no steps")

    rows = _merge_column_tables(col_tables, pipe_rows)
    return Scenario(
        name=name,
        path=path,
        format="text",
        declared_level=declared_level,
        description=description,
        save=save,
        mods=mods,
        tags=tags,
        requires=requires,
        batch=batch,
        reset_between_rows=reset_between_rows,
        timeout=timeout,
        rows=rows,
        steps=steps,
    )


def parse_json_scenario(path: Path, rel_name: str | None = None) -> Scenario:
    """Parse a JSON `.json` scenario file."""
    try:
        raw = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        raise ScenarioParseError(f"{path}: invalid JSON: {exc}") from exc
    if not isinstance(raw, dict):
        raise ScenarioParseError(f"{path}: scenario JSON must be an object")

    name = str(raw.get("name") or rel_name or path.stem)
    lvl_raw = raw.get("level")
    declared_level: str | None = None
    if lvl_raw is not None and str(lvl_raw).lower() != "auto":
        lvl = str(lvl_raw).lower()
        if lvl not in VALID_LEVELS:
            raise ScenarioParseError(f"{path}: invalid level {lvl_raw!r}")
        declared_level = lvl

    col_tables: list[tuple[str, list[Any]]] = []
    pipe_rows: list[dict[str, Any]] = []
    raw_table = raw.get("table")
    if isinstance(raw_table, dict):
        for col, spec in raw_table.items():
            if isinstance(spec, list):
                vals = spec
            elif isinstance(spec, str):
                vals = _parse_table_values(spec, 0, path)
            else:
                raise ScenarioParseError(f"{path}: table[{col!r}] must be a list or range string")
            if not vals:
                raise ScenarioParseError(f"{path}: table[{col!r}] is empty")
            col_tables.append((str(col), vals))
    elif isinstance(raw_table, list):
        for idx, row in enumerate(raw_table):
            if not isinstance(row, dict):
                raise ScenarioParseError(f"{path}: table[{idx}] must be an object")
            pipe_rows.append(dict(row))

    raw_steps = raw.get("steps")
    if not isinstance(raw_steps, list) or not raw_steps:
        raise ScenarioParseError(f"{path}: JSON scenario must have a non-empty 'steps' list")

    steps: list[Step] = []
    for idx, entry in enumerate(raw_steps, 1):
        if isinstance(entry, str):
            s = entry.strip()
            if s.startswith("expect "):
                steps.append(_parse_expect_line(s[7:], idx, path))
            elif s.startswith("wait-for "):
                steps.append(_parse_wait_line(s[9:], idx, path))
            elif s.startswith("record"):
                steps.append(Step(kind="record", raw=s, args={"key": s[6:].strip() or "value"}, line=idx))
            elif s.startswith("do "):
                steps.append(Step(kind="cmd", raw=s[3:], args={"cmd": s[3:].strip()}, line=idx))
            else:
                steps.append(Step(kind="cmd", raw=s, args={"cmd": s}, line=idx))
        elif isinstance(entry, dict):
            if "cmd" in entry:
                rep = int(entry.get("repeat", 1))
                for _ in range(rep):
                    steps.append(Step(kind="cmd", raw=str(entry["cmd"]), args={"cmd": str(entry["cmd"])}, line=idx))
            elif "expect" in entry:
                steps.append(_parse_expect_line(str(entry["expect"]), idx, path))
            elif "wait_for" in entry:
                steps.append(_parse_wait_line(str(entry["wait_for"]), idx, path))
            elif "save_var" in entry:
                sv = entry["save_var"]
                steps.append(Step(kind="save_var", raw=str(sv), args={"var": sv["var"], "field": sv["field"]}, line=idx))
            elif "record" in entry:
                steps.append(Step(kind="record", raw=str(entry["record"]), args={"key": str(entry["record"])}, line=idx))
            else:
                raise ScenarioParseError(f"{path}: unknown step dict at index {idx}: {entry!r}")
        else:
            raise ScenarioParseError(f"{path}: invalid step at index {idx}")

    return Scenario(
        name=name,
        path=path,
        format="json",
        declared_level=declared_level,
        description=str(raw.get("description", "")),
        save=raw.get("save"),
        mods=raw.get("mods"),
        tags=[str(t) for t in raw.get("tags", [])],
        requires=[str(r) for r in raw.get("requires", [])],
        batch=bool(raw.get("batch", True)),
        reset_between_rows=bool(raw.get("reset_between_rows", True)),
        timeout=float(raw.get("timeout", 30.0)),
        rows=_merge_column_tables(col_tables, pipe_rows),
        steps=steps,
    )


def parse_python_scenario(path: Path, rel_name: str | None = None) -> Scenario:
    """Load a Python `.py` scenario module with `run(game)` and optional `META` dict."""
    mod_name = f"ceus_scenario_{abs(hash(str(path.resolve())))}"
    spec = importlib.util.spec_from_file_location(mod_name, path)
    if spec is None or spec.loader is None:
        raise ScenarioParseError(f"{path}: cannot import Python scenario")
    module = importlib.util.module_from_spec(spec)
    try:
        spec.loader.exec_module(module)
    except Exception as exc:
        raise ScenarioParseError(f"{path}: failed importing Python scenario: {exc}") from exc

    run_fn = getattr(module, "run", None)
    if not callable(run_fn):
        raise ScenarioParseError(f"{path}: Python scenario must define callable run(game)")

    meta = getattr(module, "META", {})
    if not isinstance(meta, dict):
        raise ScenarioParseError(f"{path}: META must be a dict")

    lvl_raw = meta.get("level")
    declared_level: str | None = None
    if lvl_raw is not None and str(lvl_raw).lower() != "auto":
        lvl = str(lvl_raw).lower()
        if lvl not in VALID_LEVELS:
            raise ScenarioParseError(f"{path}: invalid META['level'] {lvl_raw!r}")
        declared_level = lvl

    return Scenario(
        name=str(meta.get("name") or rel_name or path.stem),
        path=path,
        format="python",
        declared_level=declared_level,
        description=str(meta.get("description", "")),
        save=meta.get("save"),
        mods=meta.get("mods"),
        tags=[str(t) for t in meta.get("tags", [])],
        requires=[str(r) for r in meta.get("requires", [])],
        batch=False,
        reset_between_rows=bool(meta.get("reset_between_rows", True)),
        timeout=float(meta.get("timeout", 60.0)),
        py_run=run_fn,
    )


def load_scenario(path: Path, base_dir: Path | None = None) -> Scenario:
    """Load one scenario file (.scn, .txt, .json, or .py)."""
    rel_name: str | None = None
    if base_dir is not None:
        try:
            rel = path.resolve().relative_to(base_dir.resolve())
            rel_name = rel.with_suffix("").as_posix()
        except ValueError:
            rel_name = path.stem

    ext = path.suffix.lower()
    if ext in (".scn", ".txt"):
        return parse_text_scenario(path, rel_name)
    if ext == ".json":
        return parse_json_scenario(path, rel_name)
    if ext == ".py":
        return parse_python_scenario(path, rel_name)
    raise ScenarioParseError(f"{path}: unsupported scenario extension {ext!r}")


def discover_scenarios(scenarios_dir: Path) -> list[Scenario]:
    """Recursively load all scenario files under scenarios_dir in deterministic order."""
    if not scenarios_dir.is_dir():
        return []
    out: list[Scenario] = []
    for path in sorted(scenarios_dir.rglob("*")):
        if not path.is_file():
            continue
        if path.name.startswith("_") or path.name.startswith("."):
            continue
        if any(part.startswith("_") or part.startswith(".") or part == "__pycache__" for part in path.parts):
            continue
        if path.suffix.lower() in (".scn", ".txt", ".json", ".py"):
            out.append(load_scenario(path, base_dir=scenarios_dir))
    return out


# ---- Runtime evaluation helpers ----

def substitute_vars(template: str, variables: dict[str, Any]) -> str:
    """Replace `{name}` placeholders using row/saved variables."""
    def repl(match: re.Match[str]) -> str:
        key = match.group(1)
        if key not in variables:
            raise ScenarioParseError(f"unknown placeholder {{{key}}} in {template!r}")
        return str(variables[key])
    return _PLACEHOLDER_RE.sub(repl, template)


def extract_field(obj: Any, path: str) -> tuple[bool, Any]:
    """Traverse dotted path (e.g. 'hp', 'result.damage', 'drops.0.rate') in a JSON value."""
    if not path or path == "result" or path == ".":
        return True, obj
    if path.startswith("result."):
        path = path[len("result."):]
    cur = obj
    for part in path.split("."):
        if isinstance(cur, dict) and part in cur:
            cur = cur[part]
        elif isinstance(cur, list):
            try:
                idx = int(part)
                cur = cur[idx]
            except (ValueError, IndexError):
                return False, None
        else:
            return False, None
    return True, cur


def _extract_xyz(val: Any) -> tuple[float, float, float] | None:
    if isinstance(val, dict) and all(k in val for k in ("x", "y", "z")):
        return float(val["x"]), float(val["y"]), float(val["z"])
    if isinstance(val, (list, tuple)) and len(val) >= 3:
        return float(val[0]), float(val[1]), float(val[2])
    return None


def check_expectation(
    step: Step,
    last_ans: dict[str, Any] | None,
    variables: dict[str, Any],
    bridge: BridgeClient | None = None,
    *,
    timeout: float = 15.0,
) -> None:
    """Verify one `expect` step, raising ExpectationError on mismatch."""
    mode = step.args["mode"]
    if mode == "ok":
        if last_ans is None:
            raise ExpectationError("expect ok: no prior command result")
        if not last_ans.get("ok"):
            raise ExpectationError(f"expected ok, got error: {last_ans.get('error')}")
        return
    if mode == "error":
        if last_ans is None:
            raise ExpectationError("expect error: no prior command result")
        if last_ans.get("ok"):
            raise ExpectationError(f"expected error, got ok result: {last_ans.get('result')!r}")
        return

    # Optional query command (e.g., `expect bag.count 17 >= 1` or `expect player.pos near ...`)
    qcmd = step.args.get("query_cmd")
    field_path = step.args.get("field", "")
    if qcmd:
        if bridge is None:
            raise RuntimeError("query expectation requires a live bridge")
        rendered_cmd = substitute_vars(qcmd, variables)
        res = bridge.call(rendered_cmd, timeout=timeout)
        target_obj = res
    else:
        if last_ans is None:
            raise ExpectationError(f"expect {step.raw!r}: no prior command result")
        if not last_ans.get("ok"):
            raise ExpectationError(
                f"prior command failed before expect {step.raw!r}: {last_ans.get('error')}"
            )
        target_obj = last_ans.get("result")

    # Auto-unwrap single-key numeric wrappers like `{"item": "17", "count": 5}` when querying `bag.count`
    if qcmd and not field_path and isinstance(target_obj, dict):
        if "count" in target_obj and step.args["op"] in ("==", "!=", "<", "<=", ">", ">=", "in", "nonzero"):
            val = target_obj["count"]
            found = True
        else:
            found, val = True, target_obj
    else:
        found, val = extract_field(target_obj, field_path)

    op = step.args["op"]
    rhs = substitute_vars(step.args.get("rhs", ""), variables)

    if op == "exists":
        if not found or val is None:
            raise ExpectationError(f"expected {field_path or qcmd} to exist, got missing/null")
        return
    if not found:
        raise ExpectationError(f"field {field_path!r} not found in {target_obj!r}")

    if op == "nonzero":
        if not val or (isinstance(val, (int, float)) and val == 0):
            raise ExpectationError(f"expected {field_path or qcmd} nonzero, got {val!r}")
        return
    if op == "nonempty":
        if val is None or (hasattr(val, "__len__") and len(val) == 0):
            raise ExpectationError(f"expected {field_path or qcmd} nonempty, got {val!r}")
        return
    if op == "true":
        if val is not True:
            raise ExpectationError(f"expected {field_path or qcmd} true, got {val!r}")
        return
    if op == "false":
        if val is not False:
            raise ExpectationError(f"expected {field_path or qcmd} false, got {val!r}")
        return

    if op == "contains":
        if rhs not in str(val):
            raise ExpectationError(f"expected {field_path or qcmd} ({val!r}) to contain {rhs!r}")
        return

    if op == "near":
        toks = [float(substitute_vars(t, variables)) for t in step.args["rhs_tokens"]]
        tx, ty, tz = toks[0], toks[1], toks[2]
        tol = toks[3] if len(toks) > 3 else 2.0
        xyz = _extract_xyz(val)
        if xyz is None:
            raise ExpectationError(f"expected xyz coordinates for near, got {val!r}")
        dist = math.sqrt((xyz[0] - tx) ** 2 + (xyz[1] - ty) ** 2 + (xyz[2] - tz) ** 2)
        if dist > tol:
            raise ExpectationError(
                f"expected near ({tx}, {ty}, {tz}) tol={tol}, got {xyz} (dist={dist:.3f})"
            )
        return

    if op == "in":
        lo_s, hi_s = rhs.split("..", 1)
        lo, hi = float(lo_s.strip()), float(hi_s.strip())
        num = float(val)
        if not (lo <= num <= hi):
            raise ExpectationError(f"expected {field_path or qcmd} in {lo}..{hi}, got {num}")
        return

    expected = _parse_scalar(rhs)
    if op == "==":
        if val != expected and str(val) != str(expected):
            raise ExpectationError(f"expected {field_path or qcmd} == {expected!r}, got {val!r}")
    elif op == "!=":
        if val == expected or str(val) == str(expected):
            raise ExpectationError(f"expected {field_path or qcmd} != {expected!r}, got {val!r}")
    else:
        num_actual = float(val)
        num_exp = float(expected)
        ok = (
            (op == "<" and num_actual < num_exp)
            or (op == "<=" and num_actual <= num_exp)
            or (op == ">" and num_actual > num_exp)
            or (op == ">=" and num_actual >= num_exp)
        )
        if not ok:
            raise ExpectationError(f"expected {field_path or qcmd} {op} {num_exp}, got {num_actual}")


class ScenarioGameHandle:
    """Ergonomic game handle passed to Python scenarios' `run(game)`."""

    def __init__(
        self,
        bridge: BridgeClient,
        process: Any,
        *,
        level: str,
        timeout: float = 30.0,
    ) -> None:
        self.bridge = bridge
        self.process = process
        self.level = level
        self.timeout = timeout
        self.recorded: dict[str, Any] = {}
        self.commands_run: int = 0

    def help(self) -> dict[str, dict[str, Any]]:
        return self.bridge.help()

    def has(self, cmd_name: str) -> bool:
        return self.bridge.has_command(cmd_name)

    def require(self, *cmd_names: str) -> None:
        missing = [c for c in cmd_names if not self.bridge.has_command(c)]
        if missing:
            raise NotReachableError(f"missing bridge command(s): {', '.join(missing)}")

    def call(self, cmd: str, *, timeout: float | None = None) -> Any:
        self.commands_run += 1
        return self.bridge.call(cmd, timeout=self.timeout if timeout is None else timeout)

    def raw_call(self, cmd: str, *, timeout: float | None = None) -> dict[str, Any]:
        self.commands_run += 1
        return self.bridge.raw_call(cmd, timeout=self.timeout if timeout is None else timeout)

    def batch(self, cmds: Sequence[str], *, timeout: float | None = None) -> list[dict[str, Any]]:
        self.commands_run += len(cmds)
        return self.bridge.batch(cmds, timeout=self.timeout if timeout is None else timeout)

    def state(self) -> dict[str, Any]:
        return self.bridge.state()

    def step(self, ticks: int = 1) -> Any:
        return self.call(f"lab.step {int(ticks)}")

    def reset(self) -> None:
        if self.has("lab.reset"):
            self.call("lab.reset")
        elif self.has("lab.load"):
            self.call("lab.load default")
        elif self.has("save.reload"):
            self.call("save.reload")

    def record(self, key: str, value: Any) -> None:
        self.recorded[key] = value

    def sample_memory_mb(self) -> float | None:
        if hasattr(self.process, "sample_memory"):
            return self.process.sample_memory()
        return None


def _run_wait_for(
    step: Step,
    bridge: BridgeClient,
    variables: dict[str, Any],
    *,
    timeout: float,
) -> dict[str, Any]:
    target = substitute_vars(step.args["target"], variables)
    op = step.args["op"]
    expected = substitute_vars(step.args["value"], variables)
    max_ticks = int(step.args["ticks"])
    has_step = bridge.has_command("lab.step")

    # Decide how to query the target
    if target.startswith("state."):
        qcmd = "state"
        fpath = target[len("state."):]
    elif target == "state":
        qcmd = "state"
        fpath = ""
    else:
        qcmd = target
        fpath = ""

    fake_expect = Step(
        kind="expect",
        raw=step.raw,
        args={
            "mode": "check",
            "op": op,
            "field": fpath,
            "query_cmd": None,
            "rhs": expected,
            "rhs_tokens": expected.split(),
        },
        line=step.line,
    )

    step_chunk = max(1, min(30, max_ticks // 10 or 1))
    elapsed_ticks = 0
    deadline = time.monotonic() + timeout
    last_val: Any = None

    while elapsed_ticks <= max_ticks:
        if time.monotonic() > deadline:
            raise BridgeTimeoutError(f"wait-for {step.raw!r} timed out after {timeout:.1f}s (last={last_val!r})")
        ans = bridge.raw_call(qcmd, timeout=min(10.0, timeout))
        if ans.get("ok"):
            last_val = ans.get("result")
            try:
                check_expectation(fake_expect, ans, variables, bridge, timeout=timeout)
                return ans
            except ExpectationError:
                pass
        if elapsed_ticks >= max_ticks:
            break
        advance = min(step_chunk, max_ticks - elapsed_ticks)
        if has_step:
            bridge.call(f"lab.step {advance}", timeout=min(15.0, timeout))
        else:
            time.sleep(min(0.2, advance / 30.0))
        elapsed_ticks += advance

    raise ExpectationError(
        f"wait-for {step.raw!r} not satisfied within {max_ticks} ticks (last={last_val!r})"
    )


def execute_scenario(
    scenario: Scenario,
    bridge: BridgeClient,
    process: Any,
    *,
    level: str,
    batch_size: int = 1024,
) -> dict[str, Any]:
    """Run one Scenario against a live BridgeClient + GameProcess and return structured result."""
    t0 = time.monotonic()
    log_mark = process.log_offset() if hasattr(process, "log_offset") else 0
    result: dict[str, Any] = {
        "name": scenario.name,
        "path": str(scenario.path),
        "level": level,
        "status": STATUS_OBSERVED,
        "reason": "",
        "elapsed_s": 0.0,
        "subcases": scenario.case_count,
        "commands_run": 0,
        "observed_data": {},
        "last_commands": [],
        "state": None,
        "log_errors": [],
    }

    def finalize() -> dict[str, Any]:
        result["elapsed_s"] = round(time.monotonic() - t0, 4)
        result["last_commands"] = list(bridge.recent_commands[-10:])
        if hasattr(process, "sample_memory"):
            process.sample_memory()
        if hasattr(process, "read_log_since"):
            new_lines = process.read_log_since(log_mark)
            from game import find_log_errors
            errs = find_log_errors(new_lines)
            if errs:
                result["log_errors"] = errs[:20]
                if result["status"] == STATUS_OBSERVED:
                    result["status"] = STATUS_FAILED
                    result["reason"] = f"new error line(s) in log: {errs[0]}"
        if result["status"] != STATUS_OBSERVED and bridge.connected:
            try:
                result["state"] = bridge.state(timeout=2.0)
            except Exception:
                pass
        return result

    try:
        help_map = bridge.help()
        # Check command availability & level reachability before running!
        needed_cmds = scenario.referenced_commands()
        missing = [c for c in needed_cmds if c not in help_map]
        if missing:
            result["status"] = STATUS_NOT_REACHABLE
            result["reason"] = f"missing bridge command(s): {', '.join(missing)}"
            return finalize()
        too_high = [
            f"{c} (needs {help_map[c]['level']})"
            for c in needed_cmds
            if LEVEL_ORDER.get(help_map[c]["level"], 1) > LEVEL_ORDER[level]
        ]
        if too_high:
            result["status"] = STATUS_NOT_REACHABLE
            result["reason"] = f"running at level {level!r}, but command(s) need higher level: {', '.join(too_high)}"
            return finalize()

        # Python scenario
        if scenario.format == "python":
            assert scenario.py_run is not None
            handle = ScenarioGameHandle(bridge, process, level=level, timeout=scenario.timeout)
            ret = scenario.py_run(handle)
            result["commands_run"] = handle.commands_run
            if handle.recorded:
                result["observed_data"].update(handle.recorded)
            if isinstance(ret, dict):
                if isinstance(ret.get("stat_cases_checked"), int) and ret["stat_cases_checked"] > 1:
                    result["subcases"] = ret["stat_cases_checked"]
                result["observed_data"].update(ret)
            return finalize()

        # Bulk batched table scenario (fast path for Level 1 `code` tables!)
        if scenario.can_bulk_batch():
            cmd_steps_per_row = [s for s in scenario.steps if s.kind == "cmd"]
            flat_cmds: list[str] = []
            for row in scenario.rows:
                for step in cmd_steps_per_row:
                    flat_cmds.append(substitute_vars(step.args["cmd"], row))

            answers = bridge.batch(flat_cmds, timeout=max(scenario.timeout, 30.0), max_cmds=batch_size)
            result["commands_run"] = len(flat_cmds)

            cursor = 0
            failures: list[str] = []
            tool_faults: list[str] = []
            for r_idx, row in enumerate(scenario.rows):
                last_ans: dict[str, Any] | None = None
                row_label = ",".join(f"{k}={v}" for k, v in row.items())
                row_faulted = False
                for step in scenario.steps:
                    if step.kind == "cmd":
                        last_ans = answers[cursor]
                        cursor += 1
                        if last_ans.get("tool_fault"):
                            tool_faults.append(f"row[{r_idx}] ({row_label}): {last_ans.get('error')}")
                            row_faulted = True
                            break
                    elif step.kind == "expect":
                        try:
                            check_expectation(step, last_ans, row, None, timeout=scenario.timeout)
                        except ExpectationError as exc:
                            failures.append(f"row[{r_idx}] ({row_label}): {exc}")
                            break
                    elif step.kind == "record":
                        if last_ans and last_ans.get("ok"):
                            key = substitute_vars(step.args["key"], row)
                            if key == "value":
                                key = row_label or f"row_{r_idx}"
                            result["observed_data"][key] = last_ans.get("result")
                if row_faulted:
                    # Skip remaining cmds of this row if any were unread
                    expected_end = (r_idx + 1) * len(cmd_steps_per_row)
                    cursor = expected_end
                else:
                    cursor = (r_idx + 1) * len(cmd_steps_per_row)

            if tool_faults and not failures:
                result["status"] = STATUS_TOOL_FAULT
                result["reason"] = f"{len(tool_faults)} tool fault(s): {tool_faults[0]}"
            elif failures:
                result["status"] = STATUS_FAILED
                suffix = f" (+{len(failures) - 1} more)" if len(failures) > 1 else ""
                result["reason"] = f"{failures[0]}{suffix}"
            return finalize()

        # Sequential step-by-step execution (single case or stateful table rows)
        row_list = scenario.rows if scenario.rows else [{}]
        for r_idx, row in enumerate(row_list):
            variables = dict(row)
            last_ans = None
            if r_idx > 0 and scenario.reset_between_rows:
                if bridge.has_command("lab.reset"):
                    bridge.call("lab.reset", timeout=scenario.timeout)
                elif bridge.has_command("lab.load"):
                    bridge.call("lab.load default", timeout=scenario.timeout)
                elif bridge.has_command("save.reload"):
                    bridge.call("save.reload", timeout=scenario.timeout)

            for step in scenario.steps:
                if step.kind == "cmd":
                    rendered = substitute_vars(step.args["cmd"], variables)
                    last_ans = bridge.raw_call(rendered, timeout=scenario.timeout)
                    result["commands_run"] += 1
                    if not last_ans.get("ok"):
                        err = str(last_ans.get("error", ""))
                        from bridge import is_result_too_large_error
                        if is_result_too_large_error(err):
                            raise BridgeResultTooLargeError(f"{rendered!r}: {err}")
                elif step.kind == "expect":
                    check_expectation(step, last_ans, variables, bridge, timeout=scenario.timeout)
                elif step.kind == "wait_for":
                    last_ans = _run_wait_for(step, bridge, variables, timeout=scenario.timeout)
                    result["commands_run"] += 1
                elif step.kind == "save_var":
                    if last_ans is None or not last_ans.get("ok"):
                        raise ExpectationError(f"save-var {step.args['var']}: no valid prior result")
                    ok_f, val = extract_field(last_ans.get("result"), step.args["field"])
                    if not ok_f:
                        raise ExpectationError(
                            f"save-var {step.args['var']}: field {step.args['field']!r} not in {last_ans.get('result')!r}"
                        )
                    variables[step.args["var"]] = val
                elif step.kind == "record":
                    if last_ans and last_ans.get("ok"):
                        key = substitute_vars(step.args["key"], variables)
                        if key == "value" and row:
                            key = ",".join(f"{k}={v}" for k, v in row.items())
                        result["observed_data"][key] = last_ans.get("result")
                elif step.kind == "reset":
                    if bridge.has_command("lab.reset"):
                        bridge.call("lab.reset", timeout=scenario.timeout)
                        result["commands_run"] += 1

    except NotReachableError as exc:
        result["status"] = STATUS_NOT_REACHABLE
        result["reason"] = str(exc)
    except ExpectationError as exc:
        result["status"] = STATUS_FAILED
        result["reason"] = str(exc)
    except BridgeCommandError as exc:
        result["status"] = STATUS_FAILED
        result["reason"] = str(exc)
    except BridgeResultTooLargeError as exc:
        result["status"] = STATUS_TOOL_FAULT
        result["reason"] = str(exc)
    except BridgeTimeoutError as exc:
        # A timeout during execution indicates a game hang or stalled bridge.
        result["status"] = STATUS_FAILED
        result["reason"] = f"hang/timeout: {exc}"
    except BridgeDisconnectedError as exc:
        if hasattr(process, "alive") and not process.alive():
            rc = getattr(process, "exit_code", None)
            if rc is None and getattr(process, "proc", None) is not None:
                rc = process.proc.poll()
            result["status"] = STATUS_FAILED
            result["reason"] = f"game process crashed (exit code {rc}): {exc}"
        else:
            result["status"] = STATUS_TOOL_FAULT
            result["reason"] = f"bridge disconnected: {exc}"
    except (BridgeError, ScenarioParseError) as exc:
        result["status"] = STATUS_TOOL_FAULT
        result["reason"] = str(exc)
    except Exception as exc:
        result["status"] = STATUS_TOOL_FAULT
        result["reason"] = f"unexpected runner error: {type(exc).__name__}: {exc}"

    return finalize()
