#!/usr/bin/env python3
"""Build and run tools/test_shader_replace.c and verify rewritten GLSL with glslangValidator/spirv-val."""

import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def find_tool(name: str, extra_dirs: list[str] = ()) -> str | None:
    hit = shutil.which(name)
    if hit:
        return hit
    for d in extra_dirs:
        p = Path(d) / (name + (".exe" if os.name == "nt" else ""))
        if p.is_file():
            return str(p)
    return None


def main() -> int:
    msys_bin = [r"C:\msys64\ucrt64\bin", r"C:\msys64\mingw64\bin"]
    clang = find_tool("clang", msys_bin)
    if not clang:
        print("ERROR: clang not found", file=sys.stderr)
        return 1

    env = os.environ.copy()
    if os.name == "nt" and Path(r"C:\msys64\ucrt64\bin").is_dir():
        env["PATH"] = r"C:\msys64\ucrt64\bin;" + env.get("PATH", "")

    with tempfile.TemporaryDirectory(prefix="ceus_test_sr_") as tmpdir:
        exe = Path(tmpdir) / ("test_shader_replace.exe" if os.name == "nt" else "test_shader_replace")
        cmd = [
            clang,
            "-std=gnu11",
            "-O2",
            "-Wall",
            "-Wextra",
            "-Wno-unused-function",
            "-DWITH_SPIRV_VAL",
            "-Iruntime",
            "-Iruntime/nvn",
            str(ROOT / "tools" / "test_shader_replace.c"),
            str(ROOT / "runtime" / "nvn" / "vulkan" / "shaders.c"),
            str(ROOT / "runtime" / "nvn" / "vulkan" / "shader_replace.c"),
            "-o",
            str(exe),
            "-lshaderc_shared",
            "-lSPIRV-Tools-shared",
            "-lvulkan-1" if os.name == "nt" else "-lvulkan",
            "-lm",
        ]
        if os.name == "nt":
            cmd.insert(1, "-D_FILE_OFFSET_BITS=64")
        else:
            cmd.append("-lpthread")

        print("Building:", " ".join(cmd))
        res = subprocess.run(cmd, cwd=ROOT, env=env)
        if res.returncode != 0:
            return res.returncode

        print("Running:", exe)
        res = subprocess.run([str(exe)], cwd=ROOT, env=env)
        if res.returncode != 0:
            return res.returncode

        # Clean up any temp dirs created by C test under build/
        for sub in ("test_shader_replace_tmp", "test_shader_replace_dump"):
            p = ROOT / "build" / sub
            if p.is_dir():
                shutil.rmtree(p, ignore_errors=True)

    print("test_shader_replace.py: OK")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
