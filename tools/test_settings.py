"""Native settings regression checks; no game files or player settings are used."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parent.parent
with tempfile.TemporaryDirectory() as directory:
    directory = Path(directory)
    exe = directory / ('settings-test.exe' if os.name == 'nt' else 'settings-test')
    subprocess.run(shlex.split(os.environ.get('CC', 'clang')) +
                   ['-std=gnu11', '-Iruntime', 'runtime/settings.c', 'runtime/cosmetic_colour.c', 'tools/test_settings.c', '-o', str(exe), '-lm'],
                   cwd=ROOT, check=True)
    cases = [(setting, {}, code) for setting, code in
             [('zh-CN', 'zh-Hans'), ('zh-TW', 'zh-Hant'), ('zh-Hans', 'zh-Hans'),
              ('zh-Hant', 'zh-Hant'), ('en-US', 'en-US'), ('ja', 'ja'), ('unknown', 'en-US')]]
    if sys.platform.startswith('linux'):
        for locale in ['zh_CN.UTF-8', 'zh_SG.UTF-8', 'zh-Hans', 'zh-Hans-HK', 'zh_Hans_CN', 'zh']:
            cases.append(('auto', {'LC_ALL': locale}, 'zh-Hans'))
        for locale in ['zh_TW.UTF-8', 'zh_HK.UTF-8', 'zh_MO.UTF-8', 'zh-HK', 'zh-MO',
                       'zh-Hant', 'zh-Hant-TW', 'zh_Hant_CN', 'zh_hant', 'zh_hk.UTF-8']:
            cases.append(('auto', {'LC_ALL': locale}, 'zh-Hant'))
        cases += [('auto', {'LC_MESSAGES': 'zh_HK.UTF-8', 'LANG': 'zh_CN.UTF-8'}, 'zh-Hant'),
                  ('auto', {'LANG': 'zh_MO.UTF-8'}, 'zh-Hant'),
                  ('auto', {'LC_ALL': 'zh_CN.UTF-8', 'LC_MESSAGES': 'zh_HK.UTF-8'}, 'zh-Hans'),
                  ('auto', {'LC_ALL': 'ja_JP.UTF-8'}, 'ja'), ('auto', {'LC_ALL': 'C'}, 'en-US')]
    count = 0
    for newline in ['\n', '\r\n']:
        for setting, locale, code in cases:
            for seed in ['Regression seed', '']:
                ini = directory / 'test.ini'
                lines = [f'language = {setting}', 'aspect = original', 'upscaler = bilinear',
                         'prompts = xbox', 'volume = 1.25', 'volume =', 'language =', f'rando_seed = {seed}']
                ini.write_bytes((newline.join(lines) + newline).encode())
                env = dict(os.environ, CEUS_SETTINGS=str(ini), LC_ALL='', LC_MESSAGES='', LANG='C')
                env.update(locale)
                subprocess.run([str(exe), code, seed], env=env, check=True, capture_output=True)
                saved = ini.read_text()
                expected = 'auto' if setting in ['auto', 'unknown'] else code
                assert f'language = {expected}\n' in saved
                assert f'rando_seed = {seed}\n' in saved
                count += 1
    # the upscaler's default follows the GPU until the player picks one (settings_resolve_defaults)
    for lines, mode in [(['upscaler = auto'], 'upscaler-auto'), (['volume = 1'], 'upscaler-auto'),
                        (['upscaler = fsr1'], 'upscaler-chosen'), (['upscaler = metalfx'], 'upscaler-chosen')]:
        ini = directory / 'test.ini'
        ini.write_text('\n'.join(lines) + '\n')
        subprocess.run([str(exe), mode], env=dict(os.environ, CEUS_SETTINGS=str(ini)), check=True, capture_output=True)
        if mode == 'upscaler-auto':
            assert 'upscaler = auto\n' in ini.read_text()
        count += 1
    # likewise the resolution: Match display until the player picks one (also on integrated GPUs); a saved one is kept
    for lines, mode, saved in [(['resolution = auto'], 'res-auto', 'auto'), (['volume = 1'], 'res-auto', 'auto'),
                               (['resolution = match'], 'res-chosen', 'match'), (['resolution = 1x'], 'res-chosen', '1x'),
                               (['resolution = 75%'], 'res-chosen', '75%'), (['resolution = dynamic'], 'res-chosen', 'dynamic')]:
        ini = directory / 'test.ini'
        ini.write_text('\n'.join(lines) + '\n')
        env = dict(os.environ, CEUS_SETTINGS=str(ini))
        env.pop('CEUS_INTEGRATED', None)
        subprocess.run([str(exe), mode], env=env, check=True, capture_output=True)
        assert f'resolution = {saved}\n' in ini.read_text(), (lines, ini.read_text())
        count += 1
    # Cosmetics colour rows (shared palette): older names map onto it, Custom is a hex value, unknown -> Default
    ini = directory / 'test.ini'
    ini.write_text('tunic = Yellow\nhearts = Pink\nhair = #12ab34\nshield = Sparkly\nskin = Random\n')
    subprocess.run([str(exe), 'colours'], env=dict(os.environ, CEUS_SETTINGS=str(ini)), check=True, capture_output=True)
    saved = ini.read_text()
    for line in ['tunic = Gold', 'hearts = Pink', 'hair = #12AB34', 'shield = Default', 'skin = Random']:
        assert line + '\n' in saved, (line, saved)
    count += 1
    # the Randomizer tab's New seed options: an older file without the key stays without it (the defaults)
    for lines, value in [(['rando_options = 50000-00004-20000-40G20-04000-0G11R', 'rando_seed = X'],
                          '50000-00004-20000-40G20-04000-0G11R'), (['rando_seed = X'], '')]:
        ini = directory / 'test.ini'
        ini.write_text('\n'.join(lines) + '\n')
        subprocess.run([str(exe), 'rando-options', value], env=dict(os.environ, CEUS_SETTINGS=str(ini)), check=True,
                       capture_output=True)
        saved = ini.read_text()
        assert (f'rando_options = {value}\n' in saved) if value else 'rando_options' not in saved, saved
        count += 1
    # frame_rate = 30|60 (default 30, any other value -> 30, saved back; legacy fps60/framegen never turn it on)
    for lines, expected in [(['volume = 1'], '30'), (['frame_rate = 30'], '30'), (['frame_rate = 60'], '60'),
                            (['frame_rate = 120'], '30'), (['frame_rate = 0'], '30'), (['frame_rate = 1'], '30'),
                            (['frame_rate = 60fps'], '30'), (['frame_rate = auto'], '30'),
                            (['fps60 = 1', 'fps60_lock = 1', 'framegen = 1'], '30')]:
        ini = directory / 'test.ini'
        ini.write_text('\n'.join(lines) + '\n')
        subprocess.run([str(exe), 'frame-rate', expected], env=dict(os.environ, CEUS_SETTINGS=str(ini)), check=True,
                       capture_output=True)
        saved = ini.read_text()
        assert f'frame_rate = {expected}\n' in saved, (lines, saved)
        assert 'fps60 = 0\nfps60_lock = 0\nframegen = 0\n' in saved, (lines, saved)
        count += 1
    # Painted grass uses the new default only when no height was saved.
    ini = directory / 'test.ini'
    env = {k: v for k, v in os.environ.items() if not k.startswith('CEUS_')}
    env['CEUS_SETTINGS'] = str(ini)
    for value, expected in [('nan', 70), ('-10', 0), ('203', 200), ('147', 145), ('150', 150)]:
        ini.write_text(f'remaster_water_vibrance = {value}\n')
        subprocess.run([str(exe), 'grass'], cwd=directory, env=env, capture_output=True, check=True, timeout=15)
        assert f'remaster_water_vibrance = {expected}' in ini.read_text().splitlines()
        count += 1
    for raw, colour, vibrance in [
        ('', 'meadow', 100), ('fresh', 'fresh', 0), ('late_summer', 'late_summer', 200),
        ('dry', 'dry', 95), ('unknown', 'meadow', 100),
    ]:
        value = {0: -5, 200: 250, 95: 96, 100: 'bad'}[vibrance]
        ini.write_text(f'remaster_grass_colour = {raw}\nremaster_grass_vibrance = {value}\n')
        subprocess.run([str(exe), 'grass'], cwd=directory, env=env, capture_output=True, check=True, timeout=15)
        saved = ini.read_text().splitlines()
        assert f'remaster_grass_colour = {colour}' in saved
        assert f'remaster_grass_vibrance = {vibrance}' in saved
        count += 1
    keys = ('wind', 'gust', 'speed', 'distance', 'height', 'ground')
    for raw, expected in [
        ([], ['0.3', '1750', '72', '32', '225', '1']),
        (['0.3', '1750', '72', '32', '100'], ['0.3', '1750', '72', '32', '100', '1']),
        (['-4', '2050', '-1', '80', '501', '-1'], ['0', '2000', '0', '36', '500', '0']),
        (['3', '-1', '350', '0', '1', '4'], ['2', '300', '300', '8', '50', '1']),
        (['nan', 'bad', 'inf', '30m', '125', '0'], ['0.3', '1750', '72', '32', '125', '0']),
        (['0.36', '1524', '87', '29', '146', '1'], ['0.35', '1500', '88', '29', '145', '1']),
    ]:
        ini.write_text(''.join(f'remaster_grass_{k} = {v}\n' for k, v in zip(keys, raw)))
        subprocess.run([str(exe), 'grass'], cwd=directory, env=env, capture_output=True, check=True, timeout=15)
        saved = ini.read_text().splitlines()
        for key, value in zip(keys, expected):
            assert f'remaster_grass_{key} = {value}' in saved, (key, value)
        count += 1
    # settings_save: whole when several threads save at once, and a failed save leaves the old file and no leftovers
    ini = directory / 'test.ini'
    ini.write_text('volume = 2\nrando_seed = threads\n')
    subprocess.run([str(exe), 'save-threads'], env=dict(os.environ, CEUS_SETTINGS=str(ini)), check=True, capture_output=True)
    lines = ini.read_text().splitlines()
    assert lines[0].startswith('# Ceus settings') and lines[-1].startswith('launcher_language =')
    assert not any(l.startswith(('mods_order', 'mods_off')) for l in lines)
    assert lines.count('rando_seed = threads') == 1 and not (directory / 'test.ini.tmp').exists()
    before = ini.read_bytes()
    (directory / 'test.ini.tmp').mkdir()  # (the temporary file can't be written)
    subprocess.run([str(exe), 'save-threads'], env=dict(os.environ, CEUS_SETTINGS=str(ini)), check=True, capture_output=True)
    assert ini.read_bytes() == before
    count += 2
    print(f'{count} parser, locale, upscaler / resolution default and roundtrip cases passed (LF/CRLF, empty/nonempty seeds)')
