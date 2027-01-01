#!/usr/bin/env python3
"""Verify that every releases/download/media/<file> link exists on the `media` release.

Called by tools/ceus/release-notes.sh before publishing a Ceus release so no
release-note image or video link goes live before its asset is uploaded.
"""

from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import urllib.error
import urllib.parse
import urllib.request

DEFAULT_REPO = "Dittobyte/Ceus"
DEFAULT_TAG = "media"

# Matches GitHub release asset URLs targeting the `media` release, e.g.:
#   https://github.com/Dittobyte/Ceus/releases/download/media/Ceus-0.32.0-water.jpg
MEDIA_LINK_RE = re.compile(
    r"(?:https?://github\.com/[^/\s)\"'<>?#`]+/[^/\s)\"'<>?#`]+/)?"
    r"releases/download/media/([^\s)\"'<>?#`]+)"
)


def extract_media_filenames(text: str) -> list[str]:
    """Return unique media asset filenames referenced in `text`, in appearance order."""
    seen: set[str] = set()
    ordered: list[str] = []
    for match in MEDIA_LINK_RE.finditer(text):
        raw = match.group(1).rstrip(".,;:")
        name = urllib.parse.unquote(raw)
        if name and name not in seen:
            seen.add(name)
            ordered.append(name)
    return ordered


def parse_assets_json(data: object) -> set[str]:
    """Extract asset filenames from `gh release view --json assets` or a JSON list."""
    if isinstance(data, dict):
        items = data.get("assets", [])
    elif isinstance(data, list):
        items = data
    else:
        raise ValueError("Expected a JSON object with an 'assets' list or a JSON list.")

    names: set[str] = set()
    for item in items:
        if isinstance(item, str):
            names.add(item)
        elif isinstance(item, dict) and isinstance(item.get("name"), str):
            names.add(item["name"])
    return names


def load_assets_from_file(path: Path) -> set[str]:
    return parse_assets_json(json.loads(path.read_text(encoding="utf-8")))


def fetch_assets_via_gh(repo: str, tag: str) -> set[str]:
    proc = subprocess.run(
        ["gh", "release", "view", tag, "--repo", repo, "--json", "assets"],
        capture_output=True,
        text=True,
        check=False,
    )
    if proc.returncode != 0:
        detail = proc.stderr.strip() or proc.stdout.strip() or f"exit status {proc.returncode}"
        raise RuntimeError(f"gh release view {tag} --repo {repo} failed: {detail}")
    return parse_assets_json(json.loads(proc.stdout))


def fetch_assets_via_api(repo: str, tag: str, timeout: float = 15.0) -> set[str]:
    url = f"https://api.github.com/repos/{repo}/releases/tags/{urllib.parse.quote(tag)}"
    headers = {
        "Accept": "application/vnd.github+json",
        "User-Agent": "ceus-check-release-media",
    }
    token = os.environ.get("GH_TOKEN") or os.environ.get("GITHUB_TOKEN")
    if token:
        headers["Authorization"] = f"Bearer {token}"
    req = urllib.request.Request(url, headers=headers)
    with urllib.request.urlopen(req, timeout=timeout) as resp:
        return parse_assets_json(json.loads(resp.read().decode("utf-8")))


def check_urls_via_head(repo: str, tag: str, filenames: list[str], timeout: float = 15.0) -> list[str]:
    """Fallback check using HTTP HEAD on each releases/download/<tag>/<file> URL."""
    missing: list[str] = []
    for name in filenames:
        url = (
            f"https://github.com/{repo}/releases/download/"
            f"{urllib.parse.quote(tag)}/{urllib.parse.quote(name)}"
        )
        req = urllib.request.Request(
            url,
            method="HEAD",
            headers={"User-Agent": "ceus-check-release-media"},
        )
        try:
            with urllib.request.urlopen(req, timeout=timeout) as resp:
                if resp.status >= 400:
                    missing.append(name)
        except urllib.error.HTTPError as exc:
            if exc.code == 404:
                missing.append(name)
            else:
                raise RuntimeError(f"HTTP HEAD {url} returned status {exc.code}") from exc
    return missing


def find_missing_media(
    filenames: list[str],
    *,
    repo: str = DEFAULT_REPO,
    tag: str = DEFAULT_TAG,
    media_assets_json: Path | None = None,
) -> list[str]:
    """Return the subset of `filenames` not present on the `media` release."""
    if not filenames:
        return []

    if media_assets_json is not None:
        available = load_assets_from_file(media_assets_json)
        return [name for name in filenames if name not in available]

    errors: list[str] = []
    try:
        available = fetch_assets_via_gh(repo, tag)
        return [name for name in filenames if name not in available]
    except (OSError, RuntimeError, ValueError) as exc:
        errors.append(str(exc))

    try:
        available = fetch_assets_via_api(repo, tag)
        return [name for name in filenames if name not in available]
    except (OSError, urllib.error.URLError, RuntimeError, ValueError) as exc:
        errors.append(f"GitHub API fallback failed: {exc}")

    try:
        return check_urls_via_head(repo, tag, filenames)
    except (OSError, urllib.error.URLError, RuntimeError) as exc:
        errors.append(f"HTTP HEAD fallback failed: {exc}")

    raise RuntimeError(
        f"Could not verify media assets on {repo} release '{tag}': " + "; ".join(errors)
    )


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description=(
            "Check that every releases/download/media/<filename> URL in release notes "
            "exists on the permanent GitHub `media` release."
        )
    )
    parser.add_argument(
        "input",
        nargs="?",
        default="-",
        help="Path to a markdown file to check, or '-' to read from stdin (default).",
    )
    parser.add_argument(
        "--repo",
        default=os.environ.get("GITHUB_REPOSITORY", DEFAULT_REPO),
        help=f"GitHub repository in OWNER/REPO form (default: {DEFAULT_REPO}).",
    )
    parser.add_argument(
        "--tag",
        default=DEFAULT_TAG,
        help=f"Release tag holding media assets (default: {DEFAULT_TAG}).",
    )
    parser.add_argument(
        "--media-assets-json",
        type=Path,
        default=None,
        help="Offline JSON file containing the `media` release assets (for tests or local checks).",
    )
    parser.add_argument(
        "--skip-media-check",
        action="store_true",
        help="Skip verifying linked media files and exit 0.",
    )
    parser.add_argument(
        "-v",
        "--verbose",
        action="store_true",
        help="Print verified media filenames to stderr.",
    )
    return parser


def main(argv: list[str] | None = None) -> int:
    args = build_parser().parse_args(argv)
    if args.skip_media_check:
        return 0

    if args.input == "-":
        text = sys.stdin.read()
    else:
        text = Path(args.input).read_text(encoding="utf-8")

    filenames = extract_media_filenames(text)
    if not filenames:
        if args.verbose:
            print("check-release-media: no media release links found.", file=sys.stderr)
        return 0

    try:
        missing = find_missing_media(
            filenames,
            repo=args.repo,
            tag=args.tag,
            media_assets_json=args.media_assets_json,
        )
    except Exception as exc:
        print(f"check-release-media: {exc}", file=sys.stderr)
        return 1

    if missing:
        print(
            f"check-release-media: {len(missing)} linked media file(s) missing from "
            f"'{args.tag}' release in {args.repo}:",
            file=sys.stderr,
        )
        for name in missing:
            print(f"  - {name}", file=sys.stderr)
        print(
            f"Upload them first with: gh release upload {args.tag} <files...> --repo {args.repo}",
            file=sys.stderr,
        )
        return 1

    if args.verbose:
        print(
            f"check-release-media: verified {len(filenames)} media file(s) on '{args.tag}': "
            + ", ".join(filenames),
            file=sys.stderr,
        )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
