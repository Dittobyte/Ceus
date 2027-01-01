"""Run the undergrowth placement, bush mesh integrity and shader checks without graphics or game assets."""
import math
import os
from pathlib import Path
import shlex
import shutil
import struct
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]


def find_cc():
    if os.environ.get('CC'):
        return shlex.split(os.environ['CC'])
    for candidate in ('clang', 'gcc', r'C:\msys64\ucrt64\bin\clang.exe', r'C:\msys64\ucrt64\bin\gcc.exe'):
        found = shutil.which(candidate) or (candidate if Path(candidate).is_file() else None)
        if found:
            return [found]
    return ['clang']


def check_bush_meshes():
    trees_dir = root / 'runtime/remaster/painted/trees'
    for idx in range(3):
        path = trees_dir / f'bush_lush_{idx}.cvm'
        assert path.is_file(), f'missing {path}'
        data = path.read_bytes()
        assert data[:4] == b'CVM1', f'bad magic in {path.name}'
        levels, stride, reserved = struct.unpack_from('<III', data, 4)
        assert levels == 1 and stride == 64 and reserved == 0
        nv, f0, f1, f2 = struct.unpack_from('<IIII', data, 16)
        assert f0 == 0 and f1 == 0 and f2 % 3 == 0
        tris = f2 // 3
        assert 180 <= tris <= 260, f'{path.name} expected 180..260 tris, got {tris}'
        expected_size = 32 + nv * 64 + f2 * 2
        assert len(data) == expected_size, f'{path.name} size mismatch {len(data)} != {expected_size}'

        min_y, max_y = math.inf, -math.inf
        pinned = 0
        for i in range(nv):
            v = struct.unpack_from('<16f', data, 32 + i * 64)
            assert all(math.isfinite(x) for x in v), f'non-finite vertex in {path.name}'
            x, y, z = v[0], v[1], v[2]
            u, tv, tip, kind = v[6], v[7], v[8], v[9]
            nx, ny, nz = v[10], v[11], v[12]
            rrx, own, role = v[13], v[14], v[15]
            min_y = min(min_y, y)
            max_y = max(max_y, y)
            if y < 0: assert tip == 0 and abs(y + .08) < 1e-5
            if y == 0.0:
                assert tip == 0.0, f'{path.name} pinned base vertex must have tip == 0'
                pinned += 1
            assert 1.0 <= u < 4/3 and 0.0 <= tv < 1.0, f'{path.name} UV outside seeded broadleaf cells'
            assert 0.0 <= tip <= 1.0 and kind == 3.0 and 0.7 <= rrx <= 1.0 and 0.0 <= own <= 1.0 and role == 2.0
            nlen = math.sqrt(nx * nx + ny * ny + nz * nz)
            assert abs(nlen - 1.0) < 1e-3, f'{path.name} non-unit normal {nlen}'

        assert abs(min_y + .08) < 1e-5 and abs(max_y - 1.0) < 1e-4, f'{path.name} bad y bounds [{min_y}, {max_y}]'
        assert pinned >= 12, f'{path.name} expected >= 12 pinned base verts, got {pinned}'

        idx_off = 32 + nv * 64
        indices = struct.unpack_from(f'<{f2}H', data, idx_off)
        assert all(idx_val < nv for idx_val in indices), f'{path.name} index out of bounds'


def check_fragment_shader():
    validator = shutil.which('glslangValidator')
    if not validator:
        return
    sdir = root / 'runtime/remaster/painted/shaders'
    src = (sdir / 'tree.frag.glsl').read_text(encoding='utf-8')
    assert src.startswith('#version 460\n')
    body = src.split('\n', 1)[1]
    for inc in ('tree_common.glsl', 'vegetation_light.glsl', 'prop_common.glsl'):
        body = body.replace(f'#include "{inc}"', (sdir / inc).read_text(encoding='utf-8'))
    configs = (
        ('pass0', '#define REMASTER_VERTEX 0\n#define REMASTER_PASS 0\n', ''),
        ('pass1', '#define REMASTER_VERTEX 0\n#define REMASTER_PASS 1\n', ''),
        ('pass2', '#define REMASTER_VERTEX 0\n#define REMASTER_PASS 2\n', ''),
        ('viewer', '#define REMASTER_VERTEX 0\n#define REMASTER_PASS 0\n#define VIEWER 1\n',
         'vec4 shadePreview(vec3 c,vec3 p,vec3 n,int role,vec3 diffuse,vec3 residual){return vec4(c,1.);}\n'),
    )
    with tempfile.TemporaryDirectory() as td:
        for name, defs, extra in configs:
            frag = Path(td) / f'{name}.frag'
            spv = Path(td) / f'{name}.spv'
            frag.write_text('#version 460\n' + defs + body + extra, encoding='utf-8')
            subprocess.run([validator, '-V', '-S', 'frag', str(frag), '-o', str(spv)], check=True)


def check_placement_c():
    with tempfile.TemporaryDirectory() as temp:
        exe = Path(temp) / ('plants.exe' if os.name == 'nt' else 'plants')
        subprocess.run(find_cc() + [
            '-std=c11', '-Iruntime/remaster', 'runtime/remaster/remaster_undergrowth.c',
            'tools/test_remaster_undergrowth.c', '-o', str(exe), '-lm'],
            cwd=root, check=True)
        subprocess.run([exe], check=True)


if __name__ == '__main__':
    check_bush_meshes()
    check_fragment_shader()
    check_placement_c()
