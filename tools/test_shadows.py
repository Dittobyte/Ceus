"""Unit tests for shadow quality defaults (PR #68), tall casters (PR #69), shadow distance (PR #70),
and optional 4 shadow cascades (PR #71)."""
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
    # 1. Pure math, GPU tier, 4-cascade PSSM split, receiver cascade selection, and VRAM unit tests
    subprocess.run([str(exe), 'unit'], env=clean_env(ini), check=True)

    # 2. Unset shadow_resolution resolves to 4x on RTX 4090 (auto distance 2x, tall casters on, cascades default 2)
    ini.write_text('volume = 2.0\n')
    subprocess.run([str(exe), 'auto-rtx4090'], env=clean_env(ini), check=True)
    saved = ini.read_text().splitlines()
    assert 'shadow_resolution = 4' in saved, saved
    assert 'shadow_sharpness = 4' in saved, saved
    assert 'shadow_tall_casters = 1' in saved, saved
    assert 'shadow_distance = auto' in saved, saved
    assert 'shadow_cascades = 2' in saved, saved

    # 3. Explicit shadow_resolution = auto resolves to 1x on integrated GPU (auto distance 1x, cascades 2)
    ini.write_text('shadow_resolution = auto\nshadow_distance = auto\n')
    subprocess.run([str(exe), 'auto-igpu'], env=clean_env(ini), check=True)
    saved = ini.read_text().splitlines()
    assert 'shadow_resolution = 1' in saved, saved
    assert 'shadow_sharpness = 1' in saved, saved
    assert 'shadow_distance = auto' in saved, saved
    assert 'shadow_cascades = 2' in saved, saved

    # 4. Explicit player choices (including shadow_cascades = 4) persist and are never overwritten
    ini.write_text('shadow_resolution = 2\nshadow_tall_casters = 0\nshadow_distance = 1.75\nshadow_cascades = 4\n')
    subprocess.run([str(exe), 'explicit-keep'], env=clean_env(ini), check=True)
    saved = ini.read_text().splitlines()
    assert 'shadow_resolution = 2' in saved, saved
    assert 'shadow_sharpness = 2' in saved, saved
    assert 'shadow_tall_casters = 0' in saved, saved
    assert 'shadow_distance = 1.75' in saved, saved
    assert 'shadow_cascades = 4' in saved, saved

    # 5. Invalid shadow_cascades values safely fall back to 2
    for bad in ('0', '1', '3', '8', 'auto', 'invalid'):
        ini.write_text(f'shadow_cascades = {bad}\n')
        subprocess.run([str(exe), 'invalid-cascades'], env=clean_env(ini), check=True)
        assert 'shadow_cascades = 2' in ini.read_text().splitlines(), bad

    # 6. Environment variable overrides take precedence over ini (both 2 -> 4 and 4 -> 2)
    ini.write_text('shadow_resolution = 1\nshadow_tall_casters = 1\nshadow_distance = 1.00\nshadow_cascades = 2\n')
    env = clean_env(ini)
    env['CEUS_SHADOW_TALL_CASTERS'] = '0'
    env['CEUS_SHADOW_DISTANCE'] = '2.5'
    env['CEUS_SHADOW_CASCADES'] = '4'
    subprocess.run([str(exe), 'env-override'], env=env, check=True)

    ini.write_text('shadow_cascades = 4\n')
    env2 = clean_env(ini)
    env2['CEUS_SHADOW_CASCADES'] = '2'
    subprocess.run([str(exe), 'env-override-2'], env=env2, check=True)

    print('PASS: shadow GPU-tier defaults, depth-clamp invariants, 2/4-cascade split & VRAM math, and settings roundtrip')
