"""Unit tests for shadow quality defaults (PR #68), tall casters (PR #69), and shadow distance (PR #70)."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parent.parent
CC = shlex.split(os.environ.get('CC', 'clang'))

with tempfile.TemporaryDirectory() as directory:
    directory = Path(directory)
    exe = directory / ('shadows-test.exe' if os.name == 'nt' else 'shadows-test')
    subprocess.run(
        CC + ['-std=gnu11', '-O1', '-g', '-Wall', '-Iruntime',
              'runtime/settings.c', 'runtime/cosmetic_colour.c', 'tools/test_shadows.c',
              '-o', str(exe), '-lm'],
        cwd=ROOT, check=True,
    )

    def clean_env(ini):
        env = {k: v for k, v in os.environ.items() if not k.startswith('CEUS_')}
        env['CEUS_SETTINGS'] = str(ini)
        return env

    ini = directory / 'ceus.ini'
    # 1. Pure math & GPU tier unit tests
    subprocess.run([str(exe), 'unit'], env=clean_env(ini), check=True)

    # 2. Unset shadow_resolution resolves to 4x on RTX 4090 (auto distance 2x, tall casters on)
    ini.write_text('volume = 2.0\n')
    subprocess.run([str(exe), 'auto-rtx4090'], env=clean_env(ini), check=True)
    saved = ini.read_text().splitlines()
    assert 'shadow_resolution = 4' in saved, saved
    assert 'shadow_sharpness = 4' in saved, saved
    assert 'shadow_tall_casters = 1' in saved, saved
    assert 'shadow_distance = auto' in saved, saved

    # 3. Explicit shadow_resolution = auto resolves to 1x on integrated GPU (auto distance 1x)
    ini.write_text('shadow_resolution = auto\nshadow_distance = auto\n')
    subprocess.run([str(exe), 'auto-igpu'], env=clean_env(ini), check=True)
    saved = ini.read_text().splitlines()
    assert 'shadow_resolution = 1' in saved, saved
    assert 'shadow_sharpness = 1' in saved, saved
    assert 'shadow_distance = auto' in saved, saved

    # 4. Explicit player choices persist and are never overwritten by GPU recommendation
    ini.write_text('shadow_resolution = 2\nshadow_tall_casters = 0\nshadow_distance = 1.75\n')
    subprocess.run([str(exe), 'explicit-keep'], env=clean_env(ini), check=True)
    saved = ini.read_text().splitlines()
    assert 'shadow_resolution = 2' in saved, saved
    assert 'shadow_sharpness = 2' in saved, saved
    assert 'shadow_tall_casters = 0' in saved, saved
    assert 'shadow_distance = 1.75' in saved, saved

    # 5. Environment variable overrides take precedence over ini
    ini.write_text('shadow_resolution = 1\nshadow_tall_casters = 1\nshadow_distance = 1.00\n')
    env = clean_env(ini)
    env['CEUS_SHADOW_TALL_CASTERS'] = '0'
    env['CEUS_SHADOW_DISTANCE'] = '2.5'
    subprocess.run([str(exe), 'env-override'], env=env, check=True)

    print('PASS: shadow GPU-tier defaults, depth-clamp invariants, distance/split math, and settings roundtrip')
