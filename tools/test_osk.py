"""The on-screen keyboard (runtime/ui/osk.mm): controller presses in, text out. No window, game files or settings are used.
Needs clang++ (or CXX) and SDL3's headers (the Linux build's are found by themselves; others: CXXFLAGS=-I<include>)."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parent.parent
CXX = shlex.split(os.environ.get('CXX', 'clang++'))
IMGUI = 'third_party/imgui'

with tempfile.TemporaryDirectory() as directory:
    exe = Path(directory) / ('osk-test.exe' if os.name == 'nt' else 'osk-test')
    subprocess.run(CXX + ['-std=c++17', '-O1', '-g', '-Wall', '-Iruntime', '-Iruntime/ui', f'-I{IMGUI}',
                          *(f'-I{d}' for d in ROOT.glob('build/linux/*/deps/include')), *shlex.split(os.environ.get('CXXFLAGS', '')),
                          '-x', 'c++', 'runtime/ui/osk.mm', 'tools/test_osk.cpp',
                          *(f'{IMGUI}/{f}.cpp' for f in ('imgui', 'imgui_draw', 'imgui_tables', 'imgui_widgets')),
                          '-o', str(exe)], cwd=ROOT, check=True)
    subprocess.run([str(exe)], check=True, timeout=60)
