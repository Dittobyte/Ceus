"""Run the undergrowth placement checks without graphics or game assets."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory() as temp:
    exe = Path(temp) / ('plants.exe' if os.name == 'nt' else 'plants')
    subprocess.run(shlex.split(os.environ.get('CC', 'clang')) + [
        '-std=c11', '-Iruntime/remaster', 'runtime/remaster/remaster_undergrowth.c',
        'tools/test_remaster_undergrowth.c', '-o', str(exe), '-lm'],
        cwd=root, check=True)
    subprocess.run([exe], check=True)
