#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Offline coverage inventory for tools/playtest/regressions.md.

Parses regressions.md, checks that every referenced scenario/script file exists
relative to tools/playtest/ (or repo root for tools/... paths), rejects duplicate
IDs or malformed tables, and prints a coverage summary or JSON.

Never runs tests and never claims any row is verified live.
"""
from __future__ import annotations

import argparse
from dataclasses import dataclass
import json
from pathlib import Path
import re
import sys
from typing import Any, Sequence

EXPECTED_HEADERS = (
    "ID",
    "Symptom",
    "Issues / Release",
    "Level",
    "Scenario",
    "Gap & notes",
)

COVERAGE_SCRIPTED = "scripted"
COVERAGE_PARTIAL = "partial"
COVERAGE_NO_SCRIPT = "no_script"

_ID_RE = re.compile(r"^[A-Za-z][A-Za-z0-9_-]*$")
_ISSUE_RE = re.compile(r"#(\d+)\b")
_BACKTICK_RE = re.compile(r"`([^`]+)`")
_SEP_RE = re.compile(r"^:?-{3,}:?$")
_NONE_VALUES = frozenset({"none", "-", "—", "–"})
_SCRIPT_EXTS = (".scn", ".txt", ".json", ".py", ".sh", ".c")


class CatalogError(ValueError):
    def __init__(self, errors: str | Sequence[str]) -> None:
        self.errors = [errors] if isinstance(errors, str) else list(errors)
        super().__init__("\n".join(self.errors))


@dataclass(frozen=True)
class RegressionRow:
    row_id: str
    line: int
    group: str
    symptom: str
    issues: tuple[str, ...]
    level: str
    coverage: str
    scripts: tuple[str, ...]
    visual_only: bool
    gap: str

    def to_dict(self) -> dict[str, Any]:
        return {
            "id": self.row_id,
            "group": self.group,
            "symptom": self.symptom,
            "issues": list(self.issues),
            "level": self.level,
            "coverage": self.coverage,
            "scripts": list(self.scripts),
            "visual_only": self.visual_only,
            "gap": self.gap,
        }


def _split_row(line: str, lineno: int) -> list[str]:
    s = line.strip()
    if not s.startswith("|") or not s.endswith("|"):
        raise CatalogError(f"line {lineno}: malformed table row")
    cells: list[str] = []
    buf: list[str] = []
    in_code = False
    i = 1
    end = len(s) - 1
    while i < end:
        ch = s[i]
        if ch == "\\" and i + 1 < end and s[i + 1] == "|":
            buf.append("|")
            i += 2
            continue
        if ch == "`":
            in_code = not in_code
            buf.append(ch)
            i += 1
            continue
        if ch == "|" and not in_code:
            cells.append("".join(buf).strip())
            buf = []
            i += 1
            continue
        buf.append(ch)
        i += 1
    if in_code:
        raise CatalogError(f"line {lineno}: unclosed backtick")
    cells.append("".join(buf).strip())
    return cells


def _extract_scripts(cell: str) -> list[str]:
    out: list[str] = []
    seen: set[str] = set()
    for m in _BACKTICK_RE.finditer(cell):
        tok = m.group(1).strip()
        if any(tok.endswith(ext) for ext in _SCRIPT_EXTS) and not any(ch.isspace() for ch in tok):
            if tok not in seen:
                seen.add(tok)
                out.append(tok)
    return out


def _validate_script(ref: str, tools_dir: Path, repo_root: Path, lineno: int, row_id: str) -> str | None:
    if "\\" in ref or ".." in Path(ref).parts or Path(ref).is_absolute():
        return f"line {lineno} ({row_id}): script reference must be clean relative path: {ref!r}"
    cand_local = (tools_dir / ref).resolve()
    cand_repo = (repo_root / ref).resolve()
    if cand_local.is_file() or cand_repo.is_file():
        return None
    return f"line {lineno} ({row_id}): stale script reference {ref!r} (file not found)"


def parse_catalog(catalog_path: Path, tools_dir: Path | None = None) -> list[RegressionRow]:
    cat = Path(catalog_path)
    tdir = Path(tools_dir) if tools_dir is not None else cat.parent
    repo_root = tdir.parent.parent if tdir.name == "playtest" and tdir.parent.name == "tools" else tdir
    try:
        lines = cat.read_text(encoding="utf-8").splitlines()
    except OSError as exc:
        raise CatalogError(f"cannot read catalog: {exc}") from exc

    errors: list[str] = []
    rows: list[RegressionRow] = []
    seen_ids: dict[str, int] = {}
    expected_lower = tuple(h.lower() for h in EXPECTED_HEADERS)

    group = ""
    in_fence = False
    i = 0
    while i < len(lines):
        raw = lines[i]
        s = raw.strip()
        if s.startswith("```") or s.startswith("~~~"):
            in_fence = not in_fence
            i += 1
            continue
        if in_fence:
            i += 1
            continue
        if s.startswith("## "):
            group = s[3:].strip()
            i += 1
            continue
        if not s.startswith("|"):
            i += 1
            continue

        header_ln = i + 1
        try:
            headers = _split_row(raw, header_ln)
        except CatalogError as exc:
            errors.extend(exc.errors)
            i += 1
            continue
        if i + 1 >= len(lines):
            errors.append(f"line {header_ln}: missing table separator")
            break
        try:
            sep = _split_row(lines[i + 1], i + 2)
        except CatalogError as exc:
            errors.extend(exc.errors)
            i += 2
            continue
        if len(sep) != len(headers) or not all(_SEP_RE.match(c) for c in sep):
            errors.append(f"line {i + 2}: invalid separator row")
            i += 2
            continue

        is_reg_table = tuple(h.lower() for h in headers) == expected_lower
        i += 2
        while i < len(lines) and lines[i].strip().startswith("|"):
            r_ln = i + 1
            try:
                cells = _split_row(lines[i], r_ln)
            except CatalogError as exc:
                errors.extend(exc.errors)
                i += 1
                continue
            i += 1
            if not is_reg_table:
                continue
            if len(cells) != len(EXPECTED_HEADERS):
                errors.append(f"line {r_ln}: expected {len(EXPECTED_HEADERS)} columns, got {len(cells)}")
                continue

            row_id, symptom, issues_raw, level_raw, scen_raw, gap_raw = cells
            if not _ID_RE.match(row_id):
                errors.append(f"line {r_ln}: invalid ID {row_id!r}")
                continue
            key = row_id.upper()
            if key in seen_ids:
                errors.append(f"line {r_ln}: duplicate ID {row_id!r} (first at line {seen_ids[key]})")
                continue
            seen_ids[key] = r_ln

            issues = tuple(dict.fromkeys(f"#{m.group(1)}" for m in _ISSUE_RE.finditer(issues_raw)))
            if scen_raw.lower() in _NONE_VALUES:
                coverage = COVERAGE_NO_SCRIPT
                scripts: list[str] = []
            else:
                scripts = _extract_scripts(scen_raw)
                if not scripts:
                    errors.append(f"line {r_ln} ({row_id}): Scenario is not 'None' but has no file reference")
                for ref in scripts:
                    err = _validate_script(ref, tdir, repo_root, r_ln, row_id)
                    if err:
                        errors.append(err)
                coverage = COVERAGE_PARTIAL if "partial" in scen_raw.lower() else COVERAGE_SCRIPTED

            lvl_clean = level_raw.replace("`", "").strip().lower()
            visual_only = lvl_clean == "visual"
            rows.append(
                RegressionRow(
                    row_id=row_id,
                    line=r_ln,
                    group=group,
                    symptom=symptom.replace("**", "").replace("`", "").strip(),
                    issues=issues,
                    level=lvl_clean,
                    coverage=coverage,
                    scripts=tuple(scripts),
                    visual_only=visual_only,
                    gap=gap_raw.replace("**", "").replace("`", "").strip(),
                )
            )

    if errors:
        raise CatalogError(errors)
    if not rows:
        raise CatalogError("no regression rows found in catalog")
    return rows


def build_report(rows: Sequence[RegressionRow], fixes_issues: Sequence[str] | None = None) -> dict[str, Any]:
    scripted = [r.row_id for r in rows if r.coverage == COVERAGE_SCRIPTED]
    partial = [r.row_id for r in rows if r.coverage == COVERAGE_PARTIAL]
    no_script = [r.row_id for r in rows if r.coverage == COVERAGE_NO_SCRIPT]
    visual_only = [r.row_id for r in rows if r.visual_only]
    all_issues = sorted({ref for r in rows for ref in r.issues}, key=lambda x: int(x[1:]))

    by_level: dict[str, int] = {}
    for r in rows:
        by_level[r.level] = by_level.get(r.level, 0) + 1

    fixes_check = None
    if fixes_issues is not None:
        tracked = sorted(set(fixes_issues), key=lambda x: int(x[1:]))
        unlisted = sorted(set(tracked) - set(all_issues), key=lambda x: int(x[1:]))
        fixes_check = {
            "tracked": len(tracked),
            "unlisted_count": len(unlisted),
            "unlisted": unlisted,
        }

    return {
        "scope": "offline_catalog_inventory",
        "summary": {
            "total": len(rows),
            "scripted": len(scripted),
            "partial": len(partial),
            "no_script": len(no_script),
            "visual_only": len(visual_only),
            "issues": all_issues,
            "by_level": by_level,
            "ids": {
                "scripted": scripted,
                "partial": partial,
                "no_script": no_script,
                "visual_only": visual_only,
            },
        },
        "fixes_check": fixes_check,
        "rows": [r.to_dict() for r in rows],
    }


def render_table(report: dict[str, Any]) -> str:
    s = report["summary"]
    lines = [
        "Ceus Regression Catalog Coverage (offline inventory, no tests run)",
        (
            f"Total: {s['total']} | Scripted: {s['scripted']} | Partial: {s['partial']} | "
            f"No script: {s['no_script']} | Visual-only: {s['visual_only']} | "
            f"Issues tracked: {len(s['issues'])}"
        ),
        "By level: " + ", ".join(f"{k}={v}" for k, v in sorted(s["by_level"].items())),
    ]
    if report.get("fixes_check"):
        fc = report["fixes_check"]
        unlisted = ", ".join(fc["unlisted"]) if fc["unlisted"] else "none"
        lines.append(f"Unlisted tracked issues ({fc['unlisted_count']} of {fc['tracked']}): {unlisted}")
    lines.append("")
    lines.append(f"{'ID':<5} | {'Coverage':<9} | {'Level':<14} | {'Issues':<16} | {'Scripts':<34} | Symptom")
    lines.append("-" * 105)
    for row in report["rows"]:
        iss = ", ".join(row["issues"]) if row["issues"] else "-"
        scr = ", ".join(row["scripts"]) if row["scripts"] else "-"
        sym = row["symptom"][:48] + ("..." if len(row["symptom"]) > 48 else "")
        lines.append(
            f"{row['id']:<5} | {row['coverage']:<9} | {row['level'][:14]:<14} | "
            f"{iss[:16]:<16} | {scr[:34]:<34} | {sym}"
        )
    return "\n".join(lines)


def _extract_fixes(path: Path) -> list[str]:
    text = path.read_text(encoding="utf-8")
    return sorted({f"#{m.group(1)}" for m in _ISSUE_RE.finditer(text)}, key=lambda x: int(x[1:]))


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(prog="coverage.py", description="Offline coverage inventory for regressions.md.")
    p.add_argument("--catalog", type=Path, default=Path(__file__).resolve().parent / "regressions.md")
    p.add_argument("--tools-dir", type=Path, default=None)
    p.add_argument("--fixes", type=Path, default=None, help="Optional markdown file with #N issue refs to cross-check.")
    p.add_argument("--json", action="store_true", dest="as_json")
    return p


def main(argv: Sequence[str] | None = None) -> int:
    args = build_parser().parse_args(argv)
    try:
        rows = parse_catalog(args.catalog, tools_dir=args.tools_dir)
        fixes = _extract_fixes(args.fixes) if args.fixes else None
    except (CatalogError, OSError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1
    report = build_report(rows, fixes_issues=fixes)
    if args.as_json:
        print(json.dumps(report, indent=2))
    else:
        print(render_table(report))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
