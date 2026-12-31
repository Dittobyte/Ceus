"""The settings registry (runtime/settings_api.c) and Ceus's own entries: ids, duplicates, clamping, steps, saved values,
callbacks, removal, threads, saving in the background, the texts' length, Restore Defaults. Settings files live in a temp folder; no game files or player settings are used.
--list: Ceus's entries as registered."""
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
    exe = directory / ('settings-api-test.exe' if os.name == 'nt' else 'settings-api-test')
    subprocess.run(CC + ['-std=gnu11', '-O1', '-g', '-Wall', '-Wno-unused-function', '-Iruntime', *shlex.split(os.environ.get('CFLAGS', '')),
                         'runtime/settings_api.c', 'runtime/ceus_settings_rows.c', 'runtime/settings.c', 'runtime/cosmetic_colour.c',
                         'tools/test_settings_api.c', '-o', str(exe), '-lpthread', '-lm'], cwd=ROOT, check=True)
    # the header alone, as a mod's C++ sees it
    subprocess.run(CC + ['-std=c++17', '-Wall', '-Wextra', '-pedantic', '-fsyntax-only', '-x', 'c++', 'runtime/settings_api.h',
                         '-Wno-pragma-once-outside-header'], cwd=ROOT, check=True)

    def run(mode, lang='en', defaults=None):
        ini = directory / 'ceus.ini'
        if not ini.exists():
            ini.write_text(f'launcher_language = {lang}\naspect_asked = 1\n')
        env = {k: v for k, v in os.environ.items() if not k.startswith('CEUS_')}
        env.update(CEUS_SETTINGS=str(ini), LC_ALL='C', LANG='C', LANGUAGE='')
        if defaults:
            env['CEUS_TEST_DEFAULTS'] = str(defaults)
        r = subprocess.run([str(exe), mode], cwd=directory, env=env, capture_output=True, encoding='utf-8', timeout=300)
        assert r.returncode == 0, (mode, r.returncode, r.stdout[-500:], r.stderr[-2000:])
        return r.stdout, r.stderr

    ini, mods = directory / 'ceus.ini', directory / 'mod-settings.ini'  # (next to ceus.ini, wherever that is)
    if '--list' in sys.argv:
        sys.stdout.reconfigure(encoding='utf-8')
        print(run('list')[0])
        sys.exit()

    log = run('unit')[1]
    assert '"ids.A-b_9": there is an entry with that id already' in log and '"a b": not a valid id' in log
    mods.unlink()

    # saved values: other mods' lines, comments and order kept; a choice by its text
    mods.write_bytes('# mine\r\nother.mod = on\r\nmymod.gone = Ultra\nmymod.big = 99\nnot a line\n\nother.name = ação = 1'.encode())
    run('store1')
    text = mods.read_bytes().decode()
    assert text == ('# mine\nother.mod = on\nmymod.gone = Ultra\nmymod.big = 99\nnot a line\n\nother.name = ação = 1\n'
                    'mymod.grass = High\nmymod.fog = off\nmymod.size = 1.7\nmymod.lang = high\n'), text
    run('store2')
    text = mods.read_bytes().decode()
    assert 'mymod.grass =  Spaced\n' in text and text.count('mymod.grass') == 1 and 'other.mod = on\n' in text
    assert not list(directory.glob('*.tmp'))
    mods.unlink()
    mods.mkdir()  # (there, but no file: not readable)
    assert 'not saved' in run('unreadable')[1] and mods.is_dir()
    mods.rmdir()

    # Ceus's own entries: in g_settings and ceus.ini, never in the mods' file; both languages
    for lang in ('en', 'pt'):
        ini.unlink(missing_ok=True)
        print(lang, run('rows', lang)[0].strip())
        text = ini.read_text()
        for line in ('volume = 2.50', 'present_mode = fifo', 'shadow_resolution = 2', 'upscaler = auto', 'fps60 = 0', 'fov = 60'):
            assert line + '\n' in text, (line, text)
        assert not mods.exists()
        run('nocheats', lang)

    # Restore Defaults: the release's settings file where it says something, else the built-in values
    def defaults(path):
        ini.write_text('launcher_language = en\naspect = original\naniso16 = 0\ntex_hd = 1\nfov = 80\nresolution = 4x\nbackground_input = 0\n')
        out = run('defaults', defaults=path)[0].split()
        values = dict(line.split('=') for line in out[:-7])
        return values, out[-5:]
    builtin, used = defaults(None)
    assert builtin['ceus.aniso16'] == '0' and builtin['ceus.fov'] == '60' and used == ['0', '0', '0', '1', '0'], (builtin, used)
    # (Match display greys the upscaler out, so it stays as it was)
    assert defaults(directory / 'nothing.ini') == (builtin, used)
    partial = directory / 'partial.ini'
    partial.write_text('')
    assert defaults(partial)[0] == builtin
    partial.write_text('antialias = smaa\nnonsense\nresolution = 2x\nvolume = 2.00\nbind_mouse_left = none\n')
    assert defaults(partial)[0] == {**builtin, 'ceus.antialias': '1', 'ceus.resolution': '8', 'ceus.volume': '200'}
    shipped, used = defaults(ROOT / 'tools/ceus/ceus-default.ini')
    assert shipped == {**builtin, 'ceus.aniso16': '1', 'ceus.tex_hd': '0', 'ceus.upscaler': '2', 'ceus.antialias': '1',
                       'ceus.resolution': '7'}, set(shipped.items()) ^ set(builtin.items())
    assert used == ['13', '2', '1', '0', '1'], used

    # the internal resolution and the aspect ratio wait for the end of the game's menu
    ini.unlink(), run('picture')
    assert 'resolution = 4x\n' in ini.read_text()

    # the background saves: one per burst, flush, changes during a save, the game's memory going away, a normal exit
    ini.unlink()
    run('later')
    for mode in ('exit1', 'exit2') * 5:
        ini.unlink(missing_ok=True), mods.unlink(missing_ok=True)
        run(mode)
        text = ini.read_text()
        assert 'fov = 80\n' in text and 'volume = 1.20\n' in text and 'l.size = 99\n' in mods.read_text(), (mode, text)
    assert not list(directory.glob('*.tmp'))
print('PASS: settings API')
