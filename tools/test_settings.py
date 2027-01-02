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
            ini = directory / 'test.ini'
            lines = [f'language = {setting}', 'aspect = original', 'upscaler = bilinear',
                     'prompts = xbox', 'volume = 1.25', 'volume =', 'language =']
            ini.write_bytes((newline.join(lines) + newline).encode())
            env = dict(os.environ, CEUS_SETTINGS=str(ini), LC_ALL='', LC_MESSAGES='', LANG='C')
            env.update(locale)
            subprocess.run([str(exe), code], env=env, check=True, capture_output=True)
            saved = ini.read_text()
            expected = 'auto' if setting in ['auto', 'unknown'] else code
            assert f'language = {expected}\n' in saved
            count += 1
    # upscaler is always automatic from the GPU and no longer written
    for lines in (['upscaler = auto'], ['volume = 1'], ['upscaler = fsr1'], ['upscaler = xess']):
        ini = directory / 'test.ini'
        ini.write_text('\n'.join(lines) + '\n')
        subprocess.run([str(exe), 'upscaler-auto'], env=dict(os.environ, CEUS_SETTINGS=str(ini)), check=True, capture_output=True)
        assert 'upscaler =' not in ini.read_text()
        count += 1
    # resolution: Auto (dynamic) by default on every GPU; saved values (including old 75%, 3x) are kept
    for lines, mode, saved in [(['resolution = auto'], 'res-auto', 'dynamic'), (['volume = 1'], 'res-auto', 'dynamic'),
                               (['resolution = match'], 'res-chosen', 'match'), (['resolution = 1x'], 'res-chosen', '1x'),
                               (['resolution = 75%'], 'res-chosen', '75%'), (['resolution = 3x'], 'res-chosen', '3x'),
                               (['resolution = dynamic'], 'res-chosen', 'dynamic')]:
        ini = directory / 'test.ini'
        ini.write_text('\n'.join(lines) + '\n')
        env = dict(os.environ, CEUS_SETTINGS=str(ini))
        env.pop('CEUS_INTEGRATED', None)
        subprocess.run([str(exe), mode], env=env, check=True, capture_output=True)
        assert f'resolution = {saved}\n' in ini.read_text(), (lines, ini.read_text())
        count += 1
    # Old ceus.ini containing EVERY removed key loads and saves without losing any active value, and omits all removed keys
    removed_keys = [
        'fps60', 'fps60_lock', 'framegen', 'hud_decoupling', 'remaster_leaf_amount',
        'operation_mode', 'dynamic_res', 'ambient_occlusion', 'ambient_occlusion_strength',
        'indirect_light', 'indirect_light_strength', 'water_reflections', 'upscaler', 'xess_quality',
        'controller_light', 'inv_keys', 'dpad_move', 'move_360', 'blur_removal', 'hide_hero_icon',
        'mirror_mode', 'tracker', 'tracker_filters', 'aspect_asked', 'video_recommended',
        'screen_mode_set', 'menu_tip_seen', 'onedrive_kept', 'chaos_letters', 'cheat_hearts',
        'cheat_ammo', 'cheat_rupees', 'cheat_hookshot', 'no_buff_drops', 'diff_damage', 'diff_ohko',
        'diff_hero', 'walk_speed', 'walk_speed_dungeons', 'timer_position', 'timer', 'livesplit',
        'livesplit_host', 'tunic', 'hearts', 'hair', 'shield', 'skin', 'leaves', 'grass', 'sand',
        'enemy_colours', 'rando_seed', 'rando_options',
    ]
    ini = directory / 'test.ini'
    old_lines = [f'{k} = 1' for k in removed_keys] + [
        'aspect = original', 'fullscreen = 1', 'volume = 2.50', 'volume_v2 = 1',
        'frame_rate = 60', 'resolution = 75%', 'present_mode = immediate', 'vsync = 2',
        'game_ao = 1', 'instant_text = 1', 'shadow_resolution = 3', 'shadow_sharpness = 2',
        'temporal_aa = fsr3', 'fov = 75', 'draw_distance = ultra',
        'remaster = 1', 'remaster_ground = 1',
    ]
    ini.write_text('\n'.join(old_lines) + '\n')
    subprocess.run([str(exe), 'removed-keys'], env=dict(os.environ, CEUS_SETTINGS=str(ini)), check=True, capture_output=True)
    saved_lines = ini.read_text().splitlines()
    saved_keys = {l.split('=')[0].strip() for l in saved_lines if '=' in l and not l.startswith('#')}
    for k in removed_keys:
        assert k not in saved_keys, f'removed key still written: {k}'
    for expect in ['aspect = original', 'fullscreen = 1', 'volume = 2.50', 'frame_rate = 60',
                   'resolution = 75%', 'vsync = 0', 'present_mode = mailbox', 'game_ao = 1', 'instant_text = 1',
                   'shadow_resolution = 3', 'shadow_sharpness = 2', 'temporal_aa = fsr3',
                   'fov = 75', 'draw_distance = ultra', 'remaster = 1', 'remaster_ground = 1']:
        assert expect in saved_lines, (expect, saved_lines)
    count += 1
    # frame_rate = 30|45|60 (default 30, any other value -> 30, saved back; legacy fps60/framegen never turn it on)
    for lines, expected in [(['volume = 1'], '30'), (['frame_rate = 30'], '30'), (['frame_rate = 45'], '45'),
                            (['frame_rate = 60'], '60'), (['frame_rate = 120'], '30'), (['frame_rate = 0'], '30'),
                            (['frame_rate = 1'], '30'), (['frame_rate = 60fps'], '30'), (['frame_rate = auto'], '30'),
                            (['fps60 = 1', 'fps60_lock = 1', 'framegen = 1'], '30')]:
        ini = directory / 'test.ini'
        ini.write_text('\n'.join(lines) + '\n')
        subprocess.run([str(exe), 'frame-rate', expected], env=dict(os.environ, CEUS_SETTINGS=str(ini)), check=True,
                       capture_output=True)
        saved = ini.read_text()
        assert f'frame_rate = {expected}\n' in saved, (lines, saved)
        assert 'fps60 =' not in saved and 'framegen =' not in saved, saved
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
    for value, expected in [('nan', 100), ('-10', 0), ('203', 200), ('147', 145), ('0', 0)]:
        ini.write_text(f'remaster_particles = {value}\n')
        subprocess.run([str(exe), 'grass'], cwd=directory, env=env, capture_output=True, check=True, timeout=15)
        assert f'remaster_particles = {expected}' in ini.read_text().splitlines()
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
    ini.write_text('volume = 2\n')
    subprocess.run([str(exe), 'save-threads'], env=dict(os.environ, CEUS_SETTINGS=str(ini)), check=True, capture_output=True)
    lines = ini.read_text().splitlines()
    assert lines[0].startswith('# Ceus settings') and lines[-1].startswith('launcher_language =')
    assert not any(l.startswith(('mods_order', 'mods_off')) for l in lines)
    assert not (directory / 'test.ini.tmp').exists()
    before = ini.read_bytes()
    (directory / 'test.ini.tmp').mkdir()  # (the temporary file can't be written)
    subprocess.run([str(exe), 'save-threads'], env=dict(os.environ, CEUS_SETTINGS=str(ini)), check=True, capture_output=True)
    assert ini.read_bytes() == before
    count += 2
    print(f'{count} parser, locale, removed-keys, upscaler / resolution default and roundtrip cases passed')
