"""Comprehensive offline test for PR #74 (CEUS_SETTING_KEY & in-game key binds):
keyboard/mouse/controller rebinding, 'Press a key...' capture + press/release isolation, Esc & 5s timeout cancel,
reserved keys (Enter/Escape/F1/F11/F12/Guide), Ceus swap vs mod share conflicts, CEUS_KEY_CONSUME hiding,
OSK/capture suppression, Restore Defaults, restart persistence (ceus.ini + mod-settings.ini), V1 ABI compatibility,
and an example mod registering and reacting to a custom key."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parent.parent
CC = shlex.split(os.environ.get('CC', 'clang'))

with tempfile.TemporaryDirectory() as directory:
    directory = Path(directory)
    exe = directory / ('key-binds-test.exe' if os.name == 'nt' else 'key-binds-test')
    subprocess.run(
        CC + ['-std=gnu11', '-O1', '-g', '-Wall', '-Wno-unused-function', '-Iruntime',
              *shlex.split(os.environ.get('CFLAGS', '')),
              'runtime/settings_api.c', 'runtime/ceus_settings_rows.c', 'runtime/settings.c',
              'runtime/cosmetic_colour.c', 'tools/test_key_binds.c',
              '-o', str(exe), '-lpthread', '-lm'],
        cwd=ROOT, check=True)

    ini = directory / 'ceus.ini'
    mods = directory / 'mod-settings.ini'

    def run(mode, extra_env=None):
        env = {k: v for k, v in os.environ.items() if not k.startswith('CEUS_')}
        env.update(CEUS_SETTINGS=str(ini), CEUS_MOD_SETTINGS=str(mods), LC_ALL='C', LANG='C', LANGUAGE='')
        if extra_env:
            env.update(extra_env)
        r = subprocess.run([str(exe), mode], cwd=directory, env=env, capture_output=True, encoding='utf-8', timeout=60)
        assert r.returncode == 0, (mode, r.returncode, r.stdout, r.stderr)
        print(f'{mode}: {r.stdout.strip()}')

    run('unit')
    run('timeout', {'CEUS_KEY_CAPTURE_MS': '80'})

    ini.unlink(missing_ok=True)
    mods.unlink(missing_ok=True)
    run('save')
    ini_text = ini.read_text(encoding='utf-8')
    mods_text = mods.read_text(encoding='utf-8')
    for expected in ('bind_key_a = Z\n', 'bind_pad_a = rshoulder\n', 'bind_pad_r = east\n', 'bind_mouse_x2 = b\n'):
        assert expected in ini_text, (expected, ini_text)
    for expected in ('mymod.toggle_map = H\n', 'mymod.camera = MouseX1 | ZL\n', 'mymod.clear = None\n'):
        assert expected in mods_text, (expected, mods_text)
    run('load')

print('PASS: key binds')
