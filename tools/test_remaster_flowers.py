#!/usr/bin/env python3
"""Offline verification for painted flowers (Ceus PR #97).

Verifies:
  1. C unit tests (tools/test_remaster_flowers.c): procedural meshes, triangle/memory
     budgets, deterministic variety, decorative-only matching, still mode, flower spot
     pool and real-flower petal spawning.
  2. GLSL -> SPIR-V compilation of flower.vert.glsl and flower.frag.glsl across all
     three Ceus passes (REMASTER_PASS=0 colour, 1 shadow, 2 depth) via glslangValidator.
  3. LF line endings on all flower-owned source files.
"""

from __future__ import annotations

import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def find_tool(name: str) -> str:
    found = shutil.which(name)
    if found:
        return found
    for candidate in (
        Path(r"C:\msys64\ucrt64\bin") / f"{name}.exe",
        Path(r"C:\msys64\mingw64\bin") / f"{name}.exe",
    ):
        if candidate.is_file():
            return str(candidate)
    raise RuntimeError(f"Required tool not found on PATH or MSYS2: {name}")


def run_c_tests(tmp: Path) -> None:
    gcc = find_tool("gcc")
    exe = tmp / ("test_remaster_flowers.exe" if os.name == "nt" else "test_remaster_flowers")
    cmd = [
        gcc,
        "-std=c11",
        "-O2",
        "-Wall",
        "-Wextra",
        "-Werror",
        "-Wno-unused-parameter",
        "-I", str(ROOT / "runtime"),
        "-I", str(ROOT / "runtime" / "remaster"),
        str(ROOT / "tools" / "test_remaster_flowers.c"),
        str(ROOT / "runtime" / "remaster" / "remaster_flowers.c"),
        str(ROOT / "runtime" / "remaster" / "remaster_flower_mesh.c"),
        str(ROOT / "runtime" / "remaster" / "remaster_particles.c"),
        "-lm",
        "-o", str(exe),
    ]
    print("[1/3] Compiling C unit tests...")
    subprocess.run(cmd, check=True)
    print("[1/3] Running C unit tests...")
    subprocess.run([str(exe)], check=True)


def expand_flower_shader(path: Path, pass_id: int) -> str:
    src = path.read_text(encoding="utf-8")
    assert src.startswith("#version 460"), f"{path} must start with #version 460"
    body = src.split("\n", 1)[1]
    inc_tag = '#include "vegetation_light.glsl"'
    if inc_tag in body:
        veg_light = (ROOT / "runtime" / "remaster" / "painted" / "shaders" / "vegetation_light.glsl").read_text(
            encoding="utf-8"
        )
        body = body.replace(inc_tag, veg_light)
    header = (
        "#version 460\n"
        f"#define REMASTER_PASS {pass_id}\n"
        "#define REMASTER_FLIP_X 0\n"
        "#define REMASTER_FLIP_Y 1\n"
        "#define REMASTER_DEPTH_MINUS_ONE 0\n"
    )
    return header + body


def run_shader_tests(tmp: Path) -> None:
    validator = find_tool("glslangValidator")
    shader_dir = ROOT / "runtime" / "remaster" / "painted" / "shaders"
    print("[2/3] Validating flower.vert.glsl and flower.frag.glsl -> SPIR-V...")
    for stage, filename in (("vert", "flower.vert.glsl"), ("frag", "flower.frag.glsl")):
        src_path = shader_dir / filename
        for pass_id in (0, 1, 2):
            expanded = expand_flower_shader(src_path, pass_id)
            in_file = tmp / f"flower_p{pass_id}.{stage}"
            spv_file = tmp / f"flower_p{pass_id}.{stage}.spv"
            in_file.write_text(expanded, encoding="utf-8", newline="\n")
            res = subprocess.run(
                [validator, "-V", "-S", stage, str(in_file), "-o", str(spv_file)],
                capture_output=True,
                text=True,
            )
            if res.returncode != 0:
                print(res.stdout, res.stderr, file=sys.stderr)
                raise RuntimeError(f"Shader compile failed: {filename} pass={pass_id}")
            size = spv_file.stat().st_size
            assert size > 100 and size % 4 == 0, f"Invalid SPIR-V size {size}"
            print(f"  OK {filename} (REMASTER_PASS={pass_id}) -> {size} bytes SPIR-V")


def check_lf_line_endings() -> None:
    print("[3/3] Checking LF line endings on flower-owned files...")
    owned = [
        ROOT / "runtime" / "remaster" / "remaster_flowers.h",
        ROOT / "runtime" / "remaster" / "remaster_flowers.c",
        ROOT / "runtime" / "remaster" / "remaster_flower_mesh.h",
        ROOT / "runtime" / "remaster" / "remaster_flower_mesh.c",
        ROOT / "runtime" / "remaster" / "remaster_particles.h",
        ROOT / "runtime" / "remaster" / "remaster_particles.c",
        ROOT / "runtime" / "remaster" / "painted" / "shaders" / "flower.vert.glsl",
        ROOT / "runtime" / "remaster" / "painted" / "shaders" / "flower.frag.glsl",
        ROOT / "runtime" / "nvn" / "vulkan" / "flowers.inc",
        ROOT / "tools" / "test_remaster_flowers.c",
        ROOT / "tools" / "test_remaster_flowers.py",
    ]
    for p in owned:
        data = p.read_bytes()
        if b"\r\n" in data:
            raise RuntimeError(f"CRLF detected in {p}")
    print(f"  OK {len(owned)} files verified LF-only.")


def main() -> int:
    with tempfile.TemporaryDirectory(prefix="ceus_flowers_test_") as td:
        tmp = Path(td)
        run_c_tests(tmp)
        run_shader_tests(tmp)
        check_lf_line_endings()
    print("ALL FLOWER VERIFICATION CHECKS PASSED.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
