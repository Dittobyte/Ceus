"""The game's settings screen with our pages in it (runtime/hle/options_screen.c), with the real registry
(runtime/settings_api.c), on a stand-in for the game's screen working on real guest addresses: page switching, every kind
of row, visibility, a mod's tab removed while open, wrapped info texts, Restore Defaults, unexpected memory, registers
kept (tools/test_options_screen.c). Settings live in a temp folder; no game files or player settings are used.
-v: the log. CC=<compiler> (default clang)"""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parent.parent
CC = shlex.split(os.environ.get('CC', 'clang'))

with tempfile.TemporaryDirectory() as directory:
    directory = Path(directory)
    exe = directory / ('options-screen-test.exe' if os.name == 'nt' else 'options-screen-test')
    subprocess.run(CC + ['-std=gnu11', '-O1', '-g', '-Wall', '-Wno-unused-function', '-fno-strict-aliasing', '-Iruntime',
                         '-fsanitize=undefined', '-fsanitize-trap=undefined', *shlex.split(os.environ.get('CFLAGS', '')),
                         'runtime/hle/options_screen.c', 'runtime/settings_api.c', 'tools/test_options_screen.c',
                         '-o', str(exe), '-lpthread', '-lm'], cwd=ROOT, check=True)
    env = {k: v for k, v in os.environ.items() if not k.startswith('CEUS_')}
    env['CEUS_MOD_SETTINGS'] = str(directory / 'mod-settings.ini')
    for mode in ('rows', 'pages', 'info', 'defaults', 'changes', 'odd', 'missing', 'off', 'monkey'):
        (directory / 'mod-settings.ini').unlink(missing_ok=True)
        extra = {'off': {'CEUS_OPTIONS_SCREEN': '0'}, 'rows': {'CEUS_OPTIONS_LOG': '1'}}.get(mode, {})
        r = subprocess.run([str(exe), mode], cwd=directory, env={**env, **extra}, capture_output=True, encoding='utf-8', timeout=300)
        print(f'{mode}: {r.stdout.strip()}')
        if r.returncode or '-v' in sys.argv:
            print(r.stderr[-4000:])
        assert r.returncode == 0, (mode, r.returncode)
        # one line for an opening that fell back, none otherwise
        if mode in ('missing', 'off', 'pages', 'info', 'defaults', 'changes'):
            assert '[options]' not in r.stderr, r.stderr
        if mode == 'rows':
            assert 'page 1 of ' in r.stderr and 'mod.speed right: 0' in r.stderr, r.stderr
print('PASS: options screen')
