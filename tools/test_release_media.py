"""Unit tests for tools/ceus/check-release-media.py and tools/ceus/release-notes.sh."""

from __future__ import annotations

import importlib.util
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

REPO_ROOT = Path(__file__).resolve().parent.parent
CHECK_SCRIPT = REPO_ROOT / "tools" / "ceus" / "check-release-media.py"
RELEASE_NOTES_SH = REPO_ROOT / "tools" / "ceus" / "release-notes.sh"


def load_checker():
    spec = importlib.util.spec_from_file_location("check_release_media", CHECK_SCRIPT)
    assert spec is not None and spec.loader is not None
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def run_checker(text: str, *extra_args: str) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [sys.executable, str(CHECK_SCRIPT), *extra_args],
        input=text,
        capture_output=True,
        text=True,
        check=False,
    )


def find_bash() -> str | None:
    candidates = []
    if sys.platform == "win32":
        candidates.extend(
            [
                r"C:\Program Files\Git\bin\bash.exe",
                r"C:\msys64\usr\bin\bash.exe",
                shutil.which("bash"),
            ]
        )
    else:
        candidates.append(shutil.which("bash"))
    for candidate in candidates:
        if candidate and Path(candidate).is_file():
            return candidate
    return None


def main() -> None:
    mod = load_checker()

    # 1. Extract media links from markdown images, links, HTML, and bare URLs;
    #    deduplicate in order and ignore versioned release URLs (e.g. v0.31.0).
    sample = """
## What's new

- Painted water and trees.

![Water](https://github.com/Dittobyte/Ceus/releases/download/media/Ceus-0.32.0-water.jpg)
**[Watch](https://github.com/Dittobyte/Ceus/releases/download/media/Ceus-0.32.0-water.mp4)**
Duplicate: https://github.com/Dittobyte/Ceus/releases/download/media/Ceus-0.32.0-water.jpg.
<img src="https://github.com/Dittobyte/Ceus/releases/download/media/Ceus-0.32.0-trees.png" />
Old release link (ignored): https://github.com/Dittobyte/Ceus/releases/download/v0.31.0/Ceus-0.31.0-water.jpg
"""
    extracted = mod.extract_media_filenames(sample)
    assert extracted == [
        "Ceus-0.32.0-water.jpg",
        "Ceus-0.32.0-water.mp4",
        "Ceus-0.32.0-trees.png",
    ], f"Unexpected extraction: {extracted}"

    with tempfile.TemporaryDirectory() as tmpdir:
        tmp = Path(tmpdir)

        # 2. Pass when all linked media files exist (gh --json assets format).
        assets_ok = tmp / "assets-ok.json"
        assets_ok.write_text(
            json.dumps(
                {
                    "assets": [
                        {"name": "Ceus-0.32.0-water.jpg"},
                        {"name": "Ceus-0.32.0-water.mp4"},
                        {"name": "Ceus-0.32.0-trees.png"},
                        {"name": "unrelated.png"},
                    ]
                }
            ),
            encoding="utf-8",
        )
        res = run_checker(sample, "--media-assets-json", str(assets_ok), "--verbose")
        assert res.returncode == 0, f"Expected pass, got {res.returncode}: {res.stderr}"
        assert res.stdout == "", f"Checker must not write to stdout: {res.stdout!r}"
        assert "verified 3 media file(s)" in res.stderr

        # 3. Fail loudly with exact missing filename(s) when one or more are absent.
        assets_missing = tmp / "assets-missing.json"
        assets_missing.write_text(
            json.dumps({"assets": [{"name": "Ceus-0.32.0-water.jpg"}]}),
            encoding="utf-8",
        )
        res = run_checker(sample, "--media-assets-json", str(assets_missing))
        assert res.returncode != 0, "Expected non-zero exit when media files are missing"
        assert "Ceus-0.32.0-water.mp4" in res.stderr, res.stderr
        assert "Ceus-0.32.0-trees.png" in res.stderr, res.stderr
        assert "Ceus-0.32.0-water.jpg" not in res.stderr, res.stderr

        # 4. --skip-media-check exits 0 even when files are absent.
        res = run_checker(sample, "--media-assets-json", str(assets_missing), "--skip-media-check")
        assert res.returncode == 0, f"Expected skip to pass, got {res.returncode}: {res.stderr}"

    # 5. Pass when a version has zero media links (no network or JSON needed).
    no_media = """
## What's new

- Faster rendering and cleaner audio startup.
- Legacy link: https://github.com/Dittobyte/Ceus/releases/download/v0.31.0/Ceus-0.31.0-water.jpg
"""
    assert mod.extract_media_filenames(no_media) == []
    res = run_checker(no_media)
    assert res.returncode == 0, f"Expected pass for zero media links: {res.stderr}"

    # 6. Verify tools/ceus/release-notes.sh works on the latest CHANGELOG.md section.
    bash = find_bash()
    assert bash is not None, "bash is required to test tools/ceus/release-notes.sh"
    res = subprocess.run(
        [bash, "tools/ceus/release-notes.sh"],
        cwd=REPO_ROOT,
        capture_output=True,
        text=True,
        check=False,
    )
    assert res.returncode == 0, f"release-notes.sh failed ({res.returncode}): {res.stderr}"
    assert res.stdout.startswith("## What's new\n\n- "), f"Unexpected output head: {res.stdout[:80]!r}"
    assert "## Setup" in res.stdout, "Expected .github/RELEASE_NOTES.md content in output"

    print("PASS: test_release_media")


if __name__ == "__main__":
    main()
