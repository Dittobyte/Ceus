#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Compare two playtest.py result.json files (before and after a code or mod change).

Reports:
  - Status changes: improved, regressed (worse), unchanged, added, removed
  - Observed data diffs: exact field/row changes in recorded outputs (stats, damage, items, etc.)
  - Timing and memory deltas: slower/faster cases and per-level throughput & peak RSS

Usage:
  python tools/playtest/compare.py before.json after.json [--json] [--slow-threshold 1.25]
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import sys
from typing import Any, Sequence

STATUS_RANK: dict[str, int] = {
    "observed": 3,
    "not reachable": 2,
    "tool fault": 1,
    "failed": 0,
}


def load_result_file(path: Path) -> dict[str, Any]:
    try:
        raw = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        raise ValueError(f"cannot load {path}: {exc}") from exc
    if not isinstance(raw, dict) or not isinstance(raw.get("rows"), list):
        raise ValueError(f"{path}: expected playtest result.json object with a 'rows' list")
    return raw


def _diff_observed_data(before_data: Any, after_data: Any, limit: int = 100) -> dict[str, Any]:
    if not isinstance(before_data, dict):
        before_data = {}
    if not isinstance(after_data, dict):
        after_data = {}
    if before_data == after_data:
        return {"changed_count": 0, "added": [], "removed": [], "changed": []}

    b_keys = set(before_data)
    a_keys = set(after_data)
    added = sorted(a_keys - b_keys)
    removed = sorted(b_keys - a_keys)
    changed: list[dict[str, Any]] = []
    for k in sorted(b_keys & a_keys):
        if before_data[k] != after_data[k]:
            changed.append({"key": k, "before": before_data[k], "after": after_data[k]})

    total_changes = len(added) + len(removed) + len(changed)
    return {
        "changed_count": total_changes,
        "added": added[:limit],
        "removed": removed[:limit],
        "changed": changed[:limit],
    }


def compare_results(
    before: dict[str, Any],
    after: dict[str, Any],
    *,
    slow_threshold: float = 1.25,
    min_delta_s: float = 0.05,
) -> dict[str, Any]:
    """Compare two loaded result.json payloads and return structured diff summary."""
    b_map = {str(r["name"]): r for r in before.get("rows", []) if isinstance(r, dict) and "name" in r}
    a_map = {str(r["name"]): r for r in after.get("rows", []) if isinstance(r, dict) and "name" in r}

    all_names = list(dict.fromkeys([*b_map.keys(), *a_map.keys()]))
    improved: list[dict[str, Any]] = []
    regressed: list[dict[str, Any]] = []
    unchanged: list[str] = []
    added: list[dict[str, Any]] = []
    removed: list[dict[str, Any]] = []
    slower: list[dict[str, Any]] = []
    faster: list[dict[str, Any]] = []
    data_diffs: list[dict[str, Any]] = []

    for name in all_names:
        b = b_map.get(name)
        a = a_map.get(name)
        if b is None and a is not None:
            added.append({"name": name, "status": a.get("status"), "level": a.get("level")})
            continue
        if a is None and b is not None:
            removed.append({"name": name, "status": b.get("status"), "level": b.get("level")})
            continue
        assert a is not None and b is not None

        b_st = str(b.get("status", "unknown"))
        a_st = str(a.get("status", "unknown"))
        b_rank = STATUS_RANK.get(b_st, -1)
        a_rank = STATUS_RANK.get(a_st, -1)

        if a_rank > b_rank:
            improved.append({
                "name": name,
                "level": a.get("level"),
                "before": b_st,
                "after": a_st,
                "before_reason": b.get("reason", ""),
            })
        elif a_rank < b_rank:
            regressed.append({
                "name": name,
                "level": a.get("level"),
                "before": b_st,
                "after": a_st,
                "after_reason": a.get("reason", ""),
            })
        else:
            unchanged.append(name)

        # Observed data diff (critical for code-level bulk tables after mod/code changes)
        dd = _diff_observed_data(b.get("observed_data"), a.get("observed_data"))
        if dd["changed_count"] > 0:
            data_diffs.append({"name": name, **dd})

        # Timing comparison when both executed
        b_el = float(b.get("elapsed_s", 0.0))
        a_el = float(a.get("elapsed_s", 0.0))
        delta = round(a_el - b_el, 4)
        if b_el > 0.0 and abs(delta) >= min_delta_s:
            ratio = round(a_el / b_el, 2)
            if ratio >= slow_threshold:
                slower.append({
                    "name": name,
                    "before_s": b_el,
                    "after_s": a_el,
                    "delta_s": delta,
                    "ratio": ratio,
                })
            elif slow_threshold > 0 and ratio <= round(1.0 / slow_threshold, 4):
                faster.append({
                    "name": name,
                    "before_s": b_el,
                    "after_s": a_el,
                    "delta_s": delta,
                    "ratio": ratio,
                })

    # Per-level timing & memory deltas
    b_lvls = before.get("levels", {}) if isinstance(before.get("levels"), dict) else {}
    a_lvls = after.get("levels", {}) if isinstance(after.get("levels"), dict) else {}
    level_deltas: dict[str, dict[str, Any]] = {}
    for lvl in dict.fromkeys([*b_lvls.keys(), *a_lvls.keys()]):
        bl = b_lvls.get(lvl, {})
        al = a_lvls.get(lvl, {})
        b_t = bl.get("elapsed_s")
        a_t = al.get("elapsed_s")
        b_mem = bl.get("peak_rss_mb")
        a_mem = al.get("peak_rss_mb")
        level_deltas[lvl] = {
            "before_elapsed_s": b_t,
            "after_elapsed_s": a_t,
            "delta_elapsed_s": round(a_t - b_t, 3) if (b_t is not None and a_t is not None) else None,
            "before_peak_mb": b_mem,
            "after_peak_mb": a_mem,
            "delta_peak_mb": round(a_mem - b_mem, 1) if (b_mem is not None and a_mem is not None) else None,
            "before_rows_per_min": bl.get("subcases_per_min"),
            "after_rows_per_min": al.get("subcases_per_min"),
        }

    return {
        "ok": len(regressed) == 0,
        "summary": {
            "improved": len(improved),
            "regressed": len(regressed),
            "unchanged": len(unchanged),
            "added": len(added),
            "removed": len(removed),
            "data_diffs": len(data_diffs),
            "slower": len(slower),
            "faster": len(faster),
            "before_elapsed_s": before.get("elapsed_s"),
            "after_elapsed_s": after.get("elapsed_s"),
        },
        "improved": improved,
        "regressed": regressed,
        "added": added,
        "removed": removed,
        "data_diffs": data_diffs,
        "slower": slower,
        "faster": faster,
        "levels": level_deltas,
    }


def render_comparison(diff: dict[str, Any], before_label: str = "before", after_label: str = "after") -> str:
    s = diff["summary"]
    lines = [
        f"Ceus Playtest Comparison: {before_label} -> {after_label}",
        (
            f"Summary: improved={s['improved']} regressed={s['regressed']} unchanged={s['unchanged']} "
            f"added={s['added']} removed={s['removed']} data_diffs={s['data_diffs']} "
            f"slower={s['slower']} faster={s['faster']}"
        ),
    ]

    if diff["regressed"]:
        lines.append("")
        lines.append("Regressed (worse):")
        for item in diff["regressed"]:
            reason = f" - {item['after_reason']}" if item.get("after_reason") else ""
            lines.append(f"  [-] {item['name']}: {item['before']} -> {item['after']}{reason}")

    if diff["improved"]:
        lines.append("")
        lines.append("Improved (better):")
        for item in diff["improved"]:
            lines.append(f"  [+] {item['name']}: {item['before']} -> {item['after']}")

    if diff["data_diffs"]:
        lines.append("")
        lines.append("Observed data changes:")
        for item in diff["data_diffs"]:
            lines.append(f"  [~] {item['name']}: {item['changed_count']} key(s) changed")
            for ch in item["changed"][:8]:
                lines.append(f"      {ch['key']}: {ch['before']!r} -> {ch['after']!r}")
            if item["added"]:
                lines.append(f"      added keys ({len(item['added'])}): {', '.join(item['added'][:5])}")
            if item["removed"]:
                lines.append(f"      removed keys ({len(item['removed'])}): {', '.join(item['removed'][:5])}")

    if diff["slower"]:
        lines.append("")
        lines.append("Slower:")
        for item in diff["slower"]:
            lines.append(
                f"  [!] {item['name']}: {item['before_s']:.2f}s -> {item['after_s']:.2f}s "
                f"({item['ratio']:.2f}x, +{item['delta_s']:.2f}s)"
            )

    if diff["faster"]:
        lines.append("")
        lines.append("Faster:")
        for item in diff["faster"]:
            lines.append(
                f"  [*] {item['name']}: {item['before_s']:.2f}s -> {item['after_s']:.2f}s "
                f"({item['ratio']:.2f}x, {item['delta_s']:.2f}s)"
            )

    if diff["added"] or diff["removed"]:
        lines.append("")
        for item in diff["added"]:
            lines.append(f"  [new] {item['name']} ({item.get('status')})")
        for item in diff["removed"]:
            lines.append(f"  [del] {item['name']} (was {item.get('status')})")

    if diff["levels"]:
        lines.append("")
        lines.append("Level deltas:")
        for lvl, info in diff["levels"].items():
            dt = info["delta_elapsed_s"]
            dm = info["delta_peak_mb"]
            dt_s = f"{dt:+.2f}s" if dt is not None else "n/a"
            dm_s = f"{dm:+.1f} MB" if dm is not None else "n/a"
            lines.append(f"  {lvl:<8} time={dt_s:<10} peak_rss={dm_s}")

    return "\n".join(lines)


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(
        prog="compare.py",
        description="Compare two Ceus playtest result.json files (before vs after).",
    )
    p.add_argument("before", type=Path, help="Baseline result.json")
    p.add_argument("after", type=Path, help="New result.json")
    p.add_argument("--slow-threshold", type=float, default=1.25, help="Ratio above which a case is flagged slower (default: 1.25).")
    p.add_argument("--min-delta-s", type=float, default=0.05, help="Minimum absolute timing delta in seconds (default: 0.05).")
    p.add_argument("--fail-on-data-diff", action="store_true", help="Exit 1 if any recorded observed_data changed.")
    p.add_argument("--fail-on-slower", action="store_true", help="Exit 1 if any case got slower.")
    p.add_argument("--json", action="store_true", dest="as_json", help="Emit JSON output.")
    return p


def main(argv: Sequence[str] | None = None) -> int:
    args = build_parser().parse_args(argv)
    try:
        before = load_result_file(args.before)
        after = load_result_file(args.after)
    except ValueError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 2

    diff = compare_results(
        before,
        after,
        slow_threshold=args.slow_threshold,
        min_delta_s=args.min_delta_s,
    )
    if args.as_json:
        print(json.dumps(diff, indent=2, ensure_ascii=False))
    else:
        print(render_comparison(diff, args.before.name, args.after.name))

    if diff["summary"]["regressed"] > 0:
        return 1
    if args.fail_on_data_diff and diff["summary"]["data_diffs"] > 0:
        return 1
    if args.fail_on_slower and diff["summary"]["slower"] > 0:
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
