"""The game's image sits on whole window pixels at its own size (runtime/nvn/output_scale.c), for 830,000 window
sizes and both aspect settings: tools/test_output_rect.c."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parent.parent
with tempfile.TemporaryDirectory() as directory:
    exe = Path(directory) / ('test_output_rect' + ('.exe' if os.name == 'nt' else ''))
    subprocess.run(shlex.split(os.environ.get('CC', 'clang')) +
                   ['-std=gnu11', '-O1', '-Wall', '-Iruntime', 'runtime/nvn/output_scale.c', 'tools/test_output_rect.c',
                    '-lm', '-o', str(exe)], cwd=ROOT, check=True)
    env = {k: v for k, v in os.environ.items() if not k.startswith('CEUS_')}
    sys.exit(subprocess.run([str(exe)], env=env).returncode)
