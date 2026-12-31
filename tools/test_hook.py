#!/usr/bin/env python3
"""runtime/hook.c check: a library of generated-style functions, compiled with the Makefile's GENFLAGS at -O1 (the
game code), -O0 (gamebuild.c's giant functions) and -O2, loaded and hooked: direct, tail and indirect calls, chains,
the original, entries that refer to rip, refusals, longjmp, the crash report's names, a reboot (tools/test_hook.c).
Usage: python tools/test_hook.py [--wsl]   CC=<compiler> (default clang), GENCC=<the library's, e.g. "zig cc">
--wsl (Windows): cross-compiled for Linux against the default WSL distribution's headers and run there."""
import os
from pathlib import Path
import re
import shlex
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parent.parent
wsl = '--wsl' in sys.argv
linux = wsl or sys.platform.startswith('linux')
windows = os.name == 'nt' and not wsl
if not linux and not windows:
    sys.exit('hooks need x86-64 Windows or Linux')

cc = shlex.split(os.environ.get('CC', 'clang'))
gencc = shlex.split(os.environ['GENCC']) if 'GENCC' in os.environ else cc
zig = gencc[-1] == 'cc'
flags = re.search(r'^GENFLAGS := \$\(GENOPT\) (.*)$', (ROOT / 'Makefile').read_text(encoding='utf-8'), re.M).group(1).split()
flags += ['-mcpu=x86_64_v3' if zig else '-march=x86-64-v3', '-g0', '-Wno-invalid-noreturn']
flags += ['-fPIC'] if linux else ['-D_FILE_OFFSET_BITS=64']
if wsl:
    distro = subprocess.run(['wsl.exe', '--', 'sh', '-c', 'echo $WSL_DISTRO_NAME'], check=True, capture_output=True, text=True).stdout.strip()
    target = ['--target=x86_64-linux-gnu', f'--sysroot=//wsl.localhost/{distro}']
    cc += target
    gencc += ['-target', 'x86_64-linux-gnu'] if zig else target


def run(*args):
    subprocess.run([str(a) for a in args], cwd=ROOT, check=True)


def host(path):  # a path as the machine that links and runs the test sees it
    if not wsl:
        return str(path)
    return f'/mnt/{path.drive[0].lower()}{path.as_posix()[2:]}'


on_host = ['wsl.exe', '--'] if wsl else []
failed = 0
with tempfile.TemporaryDirectory() as directory:
    d = Path(directory)
    rt_flags = ['-O2', '-fno-strict-aliasing', '-Wall', '-Wno-unused-function', '-Wno-format', '-Iruntime']
    if windows:
        rt_flags += ['-D_FILE_OFFSET_BITS=64', '-D_POSIX_THREAD_SAFE_FUNCTIONS', '-DWIN32_LEAN_AND_MEAN', '-DNOMINMAX']
    objs = []
    for src in ('runtime/hook.c', 'runtime/dispatch.c', 'tools/test_hook.c'):
        objs.append(d / (Path(src).stem + '.o'))
        run(*cc, *rt_flags, '-c', src, '-o', objs[-1])
    exe, implib = d / ('hook.exe' if windows else 'hook'), d / 'hook.dll.a'
    linker = ['gcc'] if wsl else cc + ['-fuse-ld=lld']
    run(*on_host, *linker, *map(host, objs), '-o', host(exe), '-lpthread',
        *(['-Wl,--export-all-symbols', f'-Wl,--out-implib,{implib}'] if windows else ['-rdynamic', '-ldl']))
    for opt in ('-O1', '-O0', '-O2'):
        extra = ['-fno-sanitize=all', '-fno-stack-protector'] if zig and opt == '-O0' else []
        parts = []
        for name, src, define in (('a', 'tools/test_hook.c', '-DHOOK_LIB=1'), ('b', 'tools/test_hook.c', '-DHOOK_LIB=2'),
                                  ('entry', 'tools/gamelib_entry.c', '-DGAMELIB_ID="dev-AEE8F150DDA1B5A8"')):
            parts.append(d / f'{name}{opt}.o')
            run(*gencc, opt, *flags, *extra, define, '-c', src, '-o', parts[-1])
        lib = d / f'game{opt}{".dll" if windows else ".so"}'
        run(*on_host, *linker, '-shared', *map(host, parts), '-o', host(lib), *([implib] if windows else []))
        for mode in ('inlined' if opt == '-O2' else 'all', 'other', 'off'):
            env = ['env', 'CEUS_GAME_HOOKS=0'] if wsl and mode == 'off' else []
            r = subprocess.run([*on_host, *env, host(exe), host(lib), mode], cwd=ROOT, capture_output=True, text=True,
                               env={**os.environ, 'CEUS_GAME_HOOKS': '0'} if mode == 'off' else None)
            print(f'{opt} {mode}: {r.stdout.strip()}' + (f' (exit {r.returncode})\n{r.stderr}' if r.returncode else ''))
            if '-v' in sys.argv:
                print(r.stderr, end='')
            failed += r.returncode != 0
sys.exit(1 if failed else 0)
