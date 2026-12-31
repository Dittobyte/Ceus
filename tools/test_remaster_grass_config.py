"""Exercise the grass reader without game files or a graphics device."""
import json
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
ini = (ROOT / 'runtime/remaster/grass.ini').read_text(encoding='utf8')
debug = ini.replace('mode = 0', 'mode = 4').replace('layers = 1022', 'layers = 0x200')
with tempfile.TemporaryDirectory() as temp:
    folder = Path(temp)
    exe = folder / ('grass.exe' if os.name == 'nt' else 'grass')
    data = folder / 'grass.c'
    # Deliberately embed a nonzero debug mode. Normal builds must ignore it.
    data.write_text('const char remaster_grass_ini[] = ' + json.dumps(debug) + ';\n')
    subprocess.run(shlex.split(os.environ.get('CC', 'clang')) + [
        '-std=gnu11', '-Iruntime', 'runtime/remaster/remaster_grass_config.c',
        'tools/test_remaster_grass_config.c', str(data), '-o', str(exe), '-lm'],
        cwd=ROOT, check=True)
    for args, flags in [
        ([], {}),
        (['dev'], {'CEUS_DEV': '1'}),
        (['dev', 'env'], {'CEUS_REMASTER_DIR': temp, 'CEUS_GRASS_DEBUG': '1',
                          'CEUS_GRASS_LAYERS': '0x20'}),
    ]:
        (folder / 'grass.ini').write_text(debug)
        env = {k: v for k, v in os.environ.items() if not k.startswith('CEUS_')}
        run = subprocess.run([str(exe), *args], cwd=folder, env={**env, **flags},
                             capture_output=True, timeout=15)
        assert run.returncode == 0, run.stderr
        assert run.stderr.count(b'invalid or missing') == bool(args), run.stderr
print('Grass palettes, area blend, fallback, reload and debug checks passed')
