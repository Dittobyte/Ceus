"""Compile the runtime reader and exercise it in an isolated directory."""
import json
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
areas = (ROOT / 'runtime/remaster/areas.ini').read_text(encoding='utf8')
with tempfile.TemporaryDirectory() as temp:
    folder = Path(temp)
    exe = folder / ('config.exe' if os.name == 'nt' else 'config')
    data = folder / 'areas.c'
    data.write_text('const char remaster_areas[] = ' + json.dumps(areas) + ';\n')
    subprocess.run(shlex.split(os.environ.get('CC', 'clang')) + [
        '-std=gnu11', '-Iruntime', 'runtime/settings.c', 'runtime/cosmetic_colour.c',
        'runtime/remaster/remaster_config.c', 'tools/test_remaster_config.c', str(data),
        '-o', str(exe), '-lm', '-lpthread'], cwd=ROOT, check=True)
    ini = folder / 'ceus.ini'
    for args, settings, flags in [
        ([], '', {}),
        ([], 'remaster = 1\nremaster_water = 0\n', {}),
        (['dev'], 'remaster = 1\nremaster_grass = 0\n', {'CEUS_DEV': '1'}),
        (['dev', 'env'], 'remaster = 1\n', {'CEUS_REMASTER_DIR': temp,
                                          'CEUS_REMASTER_DEBUG': '1', 'CEUS_REMASTER_LAYERS': '0x20'}),
    ]:
        ini.write_text(settings)
        (folder / 'areas.ini').write_text(areas.replace('mode = 0', 'mode = 4').replace('layers = 254', 'layers = 2'))
        env = {k: v for k, v in os.environ.items() if not k.startswith('CEUS_')}
        env.update(CEUS_SETTINGS=str(ini), **flags)
        run = subprocess.run([str(exe), *args], cwd=folder, env=env, capture_output=True, timeout=15)
        assert run.returncode == 0, run.stderr
        assert run.stderr.count(b'invalid or missing') == bool(args), run.stderr
        saved = ini.read_text()
        assert f'remaster = {int(bool(settings))}\n' in saved
        assert f'remaster_water = {int("remaster_water = 0" not in settings)}\n' in saved
        assert f'remaster_grass = {int("remaster_grass = 0" not in settings)}\n' in saved
    env = {k: v for k, v in os.environ.items() if not k.startswith('CEUS_')}
    env['CEUS_SETTINGS'] = str(ini)
    keys = ('wind', 'gust', 'speed', 'distance', 'height', 'ground')
    for raw, expected in [
        ([], ['0.3', '1750', '72', '32', '100', '1']),
        (['-4', '2050', '-1', '80', '201', '-1'], ['0', '2000', '0', '36', '200', '0']),
        (['3', '-1', '350', '0', '1', '4'], ['2', '300', '300', '8', '50', '1']),
        (['nan', 'bad', 'inf', '30m', '125', '0'], ['0.3', '1750', '72', '32', '125', '0']),
        (['0.36', '1524', '87', '29', '146', '1'], ['0.35', '1500', '88', '29', '145', '1']),
    ]:
        ini.write_text(''.join(f'remaster_grass_{k} = {v}\n' for k, v in zip(keys, raw)))
        subprocess.run([str(exe)], cwd=folder, env=env, capture_output=True, check=True, timeout=15)
        saved = ini.read_text().splitlines()
        for key, value in zip(keys, expected):
            assert f'remaster_grass_{key} = {value}' in saved, (key, value)
print('Remaster settings, colours, blending, fallback, reload and debug checks passed')
