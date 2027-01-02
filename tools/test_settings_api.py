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
        for line in ('volume = 2.50', 'present_mode = fifo', 'shadow_resolution = 2', 'shadow_sharpness = 2', 'fov = 60'):
            assert line + '\n' in text, (line, text)
        assert not mods.exists()
        run('nocheats', lang)

    # Old values with no choice in the new menu show as "Custom (...)" and keep working until changed
    ini.write_text('launcher_language = en\nresolution = 75%\nshadow_resolution = 3\ntemporal_aa = fsr3\nhdr = 1\nhdr_peak_nits = 750\nhdr_paper_white_nits = 120\n')
    run('custom')

    # Restore Defaults: the release's settings file where it says something, else the built-in values
    def defaults(path):
        ini.write_text('launcher_language = en\naspect = original\naniso16 = 0\ntex_hd = 0\nfov = 80\nresolution = 4x\nbackground_input = 0\n')
        out = run('defaults', defaults=path)[0].split()
        values = dict(line.split('=') for line in out[:-7])
        return values, out[-5:]
    builtin, used = defaults(None)
    assert builtin['ceus.aniso16'] == '1' and builtin['ceus.fov'] == '60' and builtin['ceus.resolution'] == '0', (builtin, used)
    assert defaults(directory / 'nothing.ini') == (builtin, used)
    partial = directory / 'partial.ini'
    partial.write_text('')
    assert defaults(partial)[0] == builtin
    partial.write_text('antialias = smaa\nnonsense\nresolution = 2x\nvolume = 2.00\nbind_mouse_left = none\n')
    assert defaults(partial)[0] == {**builtin, 'ceus.smoothing': '1', 'ceus.resolution': '5', 'ceus.volume': '200'}
    shipped, used = defaults(ROOT / 'tools/ceus/ceus-default.ini')
    assert shipped == builtin, set(shipped.items()) ^ set(builtin.items())

    # the internal resolution and the aspect ratio wait for the end of the game's menu
    ini.unlink(), run('picture')
    assert 'resolution = 2x\n' in ini.read_text()

    # the background saves: one per burst, flush, changes during a save, the game's memory going away, a normal exit
    ini.unlink()
    run('later')
    for mode in ('exit1', 'exit2') * 5:
        ini.unlink(missing_ok=True), mods.unlink(missing_ok=True)
        run(mode)
        text = ini.read_text()
        assert 'fov = 80\n' in text and 'volume = 1.20\n' in text and 'l.size = 99\n' in mods.read_text(), (mode, text)
    assert not list(directory.glob('*.tmp'))

    # Cross-check against sibling Dittobyte Launcher checkout if present: same rows, names, choices, defaults and restart flags
    launcher_model = ROOT.parent / 'dittobyte-launcher/launcher/src/ceus-settings-model.js'
    if launcher_model.is_file():
        import json
        probe = (
            "import { sections } from " + json.dumps(launcher_model.as_uri()) + ";\n"
            "const out = {};\n"
            "for (const [tab, list] of Object.entries(sections)) {\n"
            "  out[tab.toLowerCase()] = list.map((f) => ({\n"
            "    key: f.key, label: f.label, restart: !!f.restart, initial: f.initial,\n"
            "    choices: f.choices ? f.choices.map((c) => Array.isArray(c) ? c[1] : c) : null,\n"
            "  }));\n"
            "}\n"
            "console.log(JSON.stringify(out));\n"
        )
        lres = subprocess.run(['node', '--input-type=module', '-e', probe], capture_output=True, encoding='utf-8', check=True)
        lsec = json.loads(lres.stdout)
        # Parse Ceus's own rows from --list output
        ini.unlink(missing_ok=True)
        listed = run('list', 'en')[0].splitlines()
        gsec, cur = {}, None
        for line in listed:
            if not line.startswith('  '):
                if '(' in line and line.endswith(')'):
                    cur = line[line.rfind('(') + 1:-1]
                    gsec[cur] = []
                continue
            parts = line.strip().split('|', 1)[0].strip()
            rid, rest = parts.split(None, 1)
            label_part, val_part = rest.rsplit('=', 1)
            label = label_part.strip()
            restart = '[restart]' in val_part
            gsec[cur].append({'id': rid, 'label': label, 'restart': restart})
        game_only = {'ceus.instant_text', 'ceus.mouse_reset', 'ceus.discord', 'ceus.quit'}
        launcher_only = {'launcher_language'}
        mouse_labels = {'Left click': 'Mouse: left button', 'Right click': 'Mouse: right button',
                        'Middle click': 'Mouse: middle button', 'Back button': 'Mouse: back button',
                        'Forward button': 'Mouse: forward button'}
        for tab in ('video', 'graphics', 'remaster', 'audio', 'controls', 'game', 'troubleshooting'):
            g_rows = [(r['label'], r['restart']) for r in gsec[tab]
                      if r['id'] not in game_only and not r['id'].startswith('ceus.bind.')]
            l_rows = [(mouse_labels.get(r['label'], r['label']), r['restart']) for r in lsec[tab] if r['key'] not in launcher_only]
            assert g_rows == l_rows, (tab, g_rows, l_rows)
        # Switch button/stick key-bind rows on Controls match the launcher's Keyboard and Controller binding tables.
        g_binds = [r['id'][len('ceus.bind.'):] for r in gsec['controls'] if r['id'].startswith('ceus.bind.')]
        l_kb_binds = [r['key'][len('bind_key_'):] for r in lsec['keyboard']]
        l_pad_binds = [r['key'][len('bind_pad_'):] for r in lsec['controller']]
        assert g_binds == l_kb_binds, (g_binds, l_kb_binds)
        assert g_binds[:len(l_pad_binds)] == l_pad_binds, (g_binds[:len(l_pad_binds)], l_pad_binds)
        print('PASS: game and launcher settings parity')
print('PASS: settings API')
