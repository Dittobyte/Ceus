"""Auto resolution's controller (runtime/nvn/output_scale.c) against simulated GPUs: each case's factor path.
tools/test_dynres.c: GPUs with a fixed speed. tools/test_dynres_clock.c: a GPU whose clock follows its load.
-v: the controller's own [dynres] log lines too."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parent.parent
verbose = '-v' in sys.argv
with tempfile.TemporaryDirectory() as directory:
    count = failed = 0
    for source in ('test_dynres', 'test_dynres_clock'):
        exe = Path(directory) / (source + ('.exe' if os.name == 'nt' else ''))
        subprocess.run(shlex.split(os.environ.get('CC', 'clang')) +
                       ['-std=gnu11', '-O1', '-Wall', '-Iruntime', 'runtime/nvn/output_scale.c', f'tools/{source}.c', '-lm',
                        '-o', str(exe)], cwd=ROOT, check=True)
        n = int(subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout)
        count += n
        for i in range(n):
            env = {k: v for k, v in os.environ.items() if not k.startswith('CEUS_')}
            r = subprocess.run([str(exe), str(i)], capture_output=True, text=True, env=env)
            print(r.stdout, end='')
            if verbose:
                print(''.join(f'    {line}\n' for line in r.stderr.splitlines() if line.startswith('[dynres]')))
            failed += r.returncode != 0
    print(f'{count - failed} of {count} Auto resolution cases passed')
    sys.exit(1 if failed else 0)
