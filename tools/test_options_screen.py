"""The game's settings screen with our pages in it (runtime/hle/options_screen.c), with the real registry
(runtime/settings_api.c), on a stand-in for the game's screen working on real guest addresses: page switching, every kind
of row, the row of tab names, the arrow beside the selected row, visibility, a mod's tab removed while open, wrapped
info texts, Restore Defaults, unexpected memory, the end of the pause menu, registers kept (tools/test_options_screen.c). Settings live in a temp folder; no game files or player settings are used.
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
    for mode in ('rows', 'pages', 'info', 'defaults', 'changes', 'odd', 'tabs', 'lost', 'missing', 'menu', 'off', 'monkey', 'keybinds'):
        (directory / 'mod-settings.ini').unlink(missing_ok=True)
        extra = {'off': {'CEUS_OPTIONS_SCREEN': '0'}, 'rows': {'CEUS_OPTIONS_LOG': '1'},
                 'changes': {'CEUS_OPTIONS_TABS': '400.5'}}.get(mode, {})
        r = subprocess.run([str(exe), mode], cwd=directory, env={**env, **extra}, capture_output=True, encoding='utf-8', timeout=300)
        print(f'{mode}: {r.stdout.strip()}')
        if r.returncode or '-v' in sys.argv:
            print(r.stderr[-4000:])
        assert r.returncode == 0, (mode, r.returncode)
        # one line for an opening that fell back, none otherwise
        if mode in ('missing', 'menu', 'off', 'pages', 'info', 'defaults', 'changes', 'tabs', 'keybinds'):
            assert '[options]' not in r.stderr, r.stderr
        if mode == 'lost':
            assert r.stderr.count('[options] no row of tab names') == r.stderr.count('\n') == int(r.stdout.split()[0]), r.stderr
        if mode == 'rows':
            assert r.stderr.count('tab row: room for 3 of 3 names') == r.stderr.count('tab row') == 1, r.stderr
            assert 'page 1 of ' in r.stderr and 'mod.speed right: 0' in r.stderr, r.stderr
print('PASS: options screen')
