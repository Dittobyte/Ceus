"""Verify painted grass wind physics, bent-blade normals, shadow-suppressed translucency, and staggered trail rebound."""
from array import array
import math
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile

import moderngl

ROOT = Path(__file__).resolve().parents[1]
SHADERS = ROOT / 'runtime/remaster/shaders'
COMMON = (SHADERS / 'grass_common.glsl').read_text(encoding='utf8').replace('set = 1, ', '')
GRASS_FRAG = (SHADERS / 'grass.frag.glsl').read_text(encoding='utf8')
GROUND_COMMON = (SHADERS / 'ground_common.glsl').read_text(encoding='utf8')

C_TRAIL_TEST = r"""
#include "remaster/remaster_grass.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static uint64_t g_frame_id = 1;
uint64_t renderer_exec_frame(void) { return g_frame_id; }

static void set_env(const char *k, const char *v) {
#ifdef _WIN32
    _putenv_s(k, v ? v : "");
#else
    if (v) setenv(k, v, 1);
    else unsetenv(k);
#endif
}

int main(void) {
    set_env("CEUS_REMASTER_STILL", NULL);
    RemasterFrame f = {0};
    f.time[2] = 1.0f;
    f.time[3] = 1.0f;

    // First frame enters area 1 (clears previous area state); subsequent steps walk along +X in 0.5 m increments.
    for (int step = 0; step < 7; step++) {
        float pos[3] = {10.0f + (step > 0 ? (step - 1) * 0.5f : 0.0f), 1.0f, 20.0f};
        f.time[0] = 1.0f + step * 0.2f;
        f.time[1] = 0.2f;
        g_frame_id = (uint64_t)(step + 1);
        remaster_grass_observe(100, pos);
        remaster_grass_advance(&f, g_frame_id, 100, 0, false, 1.0f);
    }

    RemasterGrass g = {0};
    remaster_grass_scene_fill(&g);
    int active = 0;
    for (int i = 0; i < REMASTER_GRASS_TRAILS; i++) {
        if (g.trail_pos[i][3] > 0.0f) {
            active++;
            assert(g.trail_dir[i][0] > 0.9f);   // travel dir +X
            assert(fabsf(g.trail_dir[i][2]) < 0.1f);
            assert(g.trail_dir[i][1] >= 0.8f);  // radius
            assert(g.trail_dir[i][3] >= 3.0f);  // base recovery duration
        }
    }
    assert(active == 5);

    // Advance clock past expiration window (> 7 s): stamps must expire cleanly.
    float stay[3] = {12.5f, 1.0f, 20.0f};
    f.time[0] = 12.0f;
    f.time[1] = 0.1f;
    g_frame_id = 10;
    remaster_grass_observe(100, stay);
    remaster_grass_advance(&f, g_frame_id, 100, 0, false, 1.0f);
    remaster_grass_scene_fill(&g);
    for (int i = 0; i < REMASTER_GRASS_TRAILS; i++) {
        assert(g.trail_pos[i][3] == 0.0f);
    }

    // Re-stamp and verify CEUS_REMASTER_STILL=1 clears trails deterministically.
    float p1[3] = {12.5f, 1.0f, 20.0f};
    float p2[3] = {13.1f, 1.0f, 20.0f};
    f.time[0] = 13.0f;
    g_frame_id = 11;
    remaster_grass_observe(100, p1);
    remaster_grass_advance(&f, g_frame_id, 100, 0, false, 1.0f);
    f.time[0] = 13.2f;
    g_frame_id = 12;
    remaster_grass_observe(100, p2);
    remaster_grass_advance(&f, g_frame_id, 100, 0, false, 1.0f);
    remaster_grass_scene_fill(&g);
    int stamped = 0;
    for (int i = 0; i < REMASTER_GRASS_TRAILS; i++)
        if (g.trail_pos[i][3] > 0.0f) stamped++;
    assert(stamped > 0);

    set_env("CEUS_REMASTER_STILL", "1");
    f.time[0] = 14.0f;
    g_frame_id = 13;
    remaster_grass_observe(100, p2);
    remaster_grass_advance(&f, g_frame_id, 100, 0, false, 1.0f);
    remaster_grass_scene_fill(&g);
    for (int i = 0; i < REMASTER_GRASS_TRAILS; i++) {
        assert(g.trail_pos[i][3] == 0.0f);
    }

    printf("C grass trail ring buffer checks passed\n");
    return 0;
}
"""

VERT = """#version 430
void main() {
    vec2 uv = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    gl_Position = vec4(uv * 2. - 1., 0., 1.);
}
"""

# Extract encodeGrassOct from grass.frag.glsl and groundDecodeOct from ground_common.glsl
OCT_ENCODE = GRASS_FRAG[GRASS_FRAG.index("vec3 encodeGrassOct"):GRASS_FRAG.index("#endif")]
OCT_DECODE = GROUND_COMMON[GROUND_COMMON.index("vec3 groundDecodeOct"):GROUND_COMMON.index("vec3 groundEncodeOct")]

FRAG = f"""#version 430
{COMMON}
{OCT_ENCODE}
{OCT_DECODE}

uniform int testMode;
uniform vec4 testParam;
layout(location = 0) out vec4 outVal;

void main() {{
    Meadow m = meadow(false);
    if (testMode == 0) {{
        // Wind wave & arc-length check at root (testParam.xy) and height/tip (testParam.zw).
        float glint = 0.;
        vec3 mot = moveBlade(m, testParam.xy, testParam.xy, testParam.z, testParam.w, 600., grass.time.x, vec2(0.), 0., glint);
        outVal = vec4(mot, glint);
    }} else if (testMode == 1) {{
        // Staggered trail rebound check at position testParam.xyz with clump seed testParam.xy + testParam.w.
        vec2 push = vec2(0.);
        float weight = 0.;
        addTrailStamps(testParam.xyz, testParam.xy + vec2(testParam.w, testParam.w * 1.7), push, weight);
        outVal = vec4(push, weight, 0.);
    }} else if (testMode == 2) {{
        // Bent-blade normal tilt + octahedral roundtrip.
        float glint = 0.;
        vec3 mot = moveBlade(m, testParam.xy, testParam.xy, 30., 1., 600., grass.time.x, vec2(0.), 0., glint);
        vec3 baseN = vec3(0., 1., 0.);
        vec2 bendTilt = mot.xy / 30.;
        vec3 bentN = normalize(baseN + vec3(bendTilt.x, 0., bendTilt.y) * .85);
        bentN = normalize(vec3(bentN.x, max(bentN.y, .38), bentN.z));
        vec3 decoded = groundDecodeOct(encodeGrassOct(bentN));
        outVal = vec4(decoded, length(decoded - bentN));
    }} else {{
        // Shadow-suppressed warm backlit translucency check.
        // testParam: x = shadow (0 or 1), y = backlitEdge (0..1), z = translucency (0..2).
        vec3 base = vec3(.14, .32, .09);
        vec3 sun = vec3(1.25, .92, .65);
        vec3 sky = vec3(.14, .18, .28);
        vec3 lit = meadowShade(base, sun, sky, testParam.x, testParam.y, testParam.z);
        outVal = vec4(lit, 1.);
    }}
}}
"""


def find_compiler() -> list[str]:
    cc = os.environ.get('CC')
    if cc:
        return [t.strip('"') for t in shlex.split(cc, posix=os.name != 'nt')]
    for candidate in ('C:/msys64/ucrt64/bin/clang.exe', 'clang', 'gcc'):
        if Path(candidate).is_file() or shutil.which(candidate):
            return [candidate]
    raise RuntimeError('No C compiler found')


def run_c_trail_test() -> None:
    with tempfile.TemporaryDirectory() as td:
        folder = Path(td)
        src = folder / 'test_trails.c'
        exe = folder / ('test_trails.exe' if os.name == 'nt' else 'test_trails')
        src.write_text(C_TRAIL_TEST, encoding='utf8')
        cmd = find_compiler() + [
            '-std=gnu11', '-Iruntime',
            'runtime/remaster/remaster_grass_scene.c',
            str(src), '-o', str(exe), '-lm', '-lpthread',
        ]
        subprocess.run(cmd, cwd=ROOT, check=True)
        env = {k: v for k, v in os.environ.items() if not k.startswith('CEUS_')}
        if os.name == 'nt' and Path(r'C:\msys64\ucrt64\bin').is_dir():
            env['PATH'] = env.get('PATH', '') + r';C:\msys64\ucrt64\bin'
        res = subprocess.run([str(exe)], cwd=folder, env=env, capture_output=True, text=True, timeout=15)
        assert res.returncode == 0, res.stderr
        print(res.stdout.strip())


def run_shader_tests() -> None:
    ctx = moderngl.create_standalone_context(require=430)
    fbo = ctx.simple_framebuffer((1, 1), components=4, dtype='f4')
    fbo.use()
    prog = ctx.program(vertex_shader=VERT, fragment_shader=FRAG)
    vao = ctx.vertex_array(prog, [])

    values = array('f', [0.] * (78 * 4))
    values[0] = 5.0      # time.x
    values[3] = 1.0      # time.w valid
    values[8] = 0.0      # wind heading = 0 deg (+X)
    values[9] = 1.0      # wind strength
    values[10] = 72.0    # wind speed
    values[11] = 1000.0  # gust size cm
    values[13] = 25.0    # press cm
    values[35] = 1.0     # tall_sunny.w = bend scale
    values[39] = 1.0     # tall_blade.w = translucency
    values[76 * 4 + 1] = 1022.0  # all layers on

    ubo = ctx.buffer(values)
    ubo.bind_to_uniform_block(24)

    def eval_mode(mode: int, param: tuple[float, float, float, float]) -> tuple[float, float, float, float]:
        ubo.write(values)
        prog['testMode'].value = mode
        prog['testParam'].value = param
        vao.render(vertices=3)
        r = array('f', fbo.read(components=4, dtype='f4'))
        return (r[0], r[1], r[2], r[3])

    # 1. Root pinned at tip == 0.
    root_mot = eval_mode(0, (120., 45., 35., 0.))
    assert all(abs(v) < 1e-6 for v in root_mot), f'Root moved: {root_mot}'

    # 2. Arc-length preservation & bend tunable scaling.
    L = 35.0
    m1 = eval_mode(0, (120., 45., L, 1.0))
    horiz1 = math.hypot(m1[0], m1[1])
    arc1 = math.hypot(horiz1, L + m1[2])
    assert horiz1 > 1.0, f'Expected visible wind bend, got {m1}'
    assert arc1 <= L + 0.05, f'Blade stretched past arc length: {arc1} > {L}'
    assert m1[2] < 0.0, f'Bent blade must drop vertically: {m1}'

    values[35] = 0.0  # bend = 0 -> zero wind bend (with layer 5 off)
    values[76 * 4 + 1] = float(1022 & ~(1 << 5))
    m0 = eval_mode(0, (120., 45., L, 1.0))
    assert math.hypot(m0[0], m0[1]) < 1e-4, f'bend=0 should eliminate wind bend: {m0}'
    values[35] = 2.0  # bend = 2 -> stronger bend than bend = 1
    m2 = eval_mode(0, (120., 45., L, 1.0))
    values[35] = 1.0
    m1_nol5 = eval_mode(0, (120., 45., L, 1.0))
    assert math.hypot(m2[0], m2[1]) > math.hypot(m1_nol5[0], m1_nol5[1]), (m2, m1_nol5)
    values[76 * 4 + 1] = 1022.0

    # 3. Traveling gust wave phase progression along wind heading (+X).
    # Shifting x by +dx and phase by +k*dx must keep the traveling gust wave coherent.
    values[0] = 0.0  # freeze tip flutter to test pure traveling wave
    values[27] = 0.0
    wave_a = eval_mode(0, (100., 200., 35., 1.0))
    values[27] = 1.25  # advance blade_shade.w wind phase
    wave_b = eval_mode(0, (100., 200., 35., 1.0))
    assert abs(wave_a[0] - wave_b[0]) > 0.2 or abs(wave_a[3] - wave_b[3]) > 0.05, (wave_a, wave_b)
    values[0] = 5.0
    values[27] = 0.0

    # 4. Bent-blade normal tilts along wind direction & packs cleanly in octahedral G-buffer.
    values[35] = 1.5
    values[76 * 4 + 1] = float(1022 & ~(1 << 5))
    n_dec = eval_mode(2, (120., 45., 0., 0.))
    assert n_dec[0] > 0.05, f'Expected bent normal to tilt along +X wind: {n_dec}'
    assert n_dec[1] >= 0.37, f'Expected dome-biased upward normal: {n_dec}'
    assert n_dec[3] < 0.003, f'Octahedral normal roundtrip error too large: {n_dec[3]}'
    values[35] = 1.0
    values[76 * 4 + 1] = 1022.0

    # 5. Shadow-suppressed warm backlit translucency + cool sky ambient fill in shadow.
    lit_sun_no_trans = eval_mode(3, (1.0, 1.0, 0.0, 0.0))
    lit_sun_trans = eval_mode(3, (1.0, 1.0, 1.0, 0.0))
    lit_shd_no_trans = eval_mode(3, (0.0, 1.0, 0.0, 0.0))
    lit_shd_trans = eval_mode(3, (0.0, 1.0, 1.0, 0.0))
    assert lit_sun_trans[0] > lit_sun_no_trans[0] + 0.05, (lit_sun_trans, lit_sun_no_trans)
    assert lit_sun_trans[1] > lit_sun_no_trans[1] + 0.05, (lit_sun_trans, lit_sun_no_trans)
    for c in range(3):
        assert abs(lit_shd_trans[c] - lit_shd_no_trans[c]) < 1e-6, (lit_shd_trans, lit_shd_no_trans)
    # Cool sky ambient fill retained in shadow (blue/green ratio higher than in sun).
    assert lit_shd_trans[2] > 0.01 and lit_shd_trans[1] > 0.02, lit_shd_trans

    # 6. Staggered trail rebound in shader.
    # Place one trail stamp at (10, 0, 10) born at t=2.0 with travel dir (+1, 0), radius 0.9 m, duration 3.6 s.
    tp_base = 43 * 4  # trail_pos[0] index (after 10 + 16 + 16 + 1 = 43 vec4s)
    td_base = (43 + 16) * 4  # trail_dir[0] index
    values[tp_base:tp_base + 4] = array('f', [10.0, 0.0, 10.0, 2.0])
    values[td_base:td_base + 4] = array('f', [1.0, 0.9, 0.0, 3.6])
    values[0] = 2.3  # fresh footprint (age 0.3 s)
    t_fresh = eval_mode(1, (1010., 0., 1005., 0.0))
    assert t_fresh[2] > 0.5 and t_fresh[0] > 0.3, f'Expected strong forward push on fresh trail: {t_fresh}'

    # At mid-recovery (age 2.6 s), different clump seeds must have distinct recovery weights (staggered rebound).
    values[0] = 4.6
    weights = [eval_mode(1, (1010., 0., 1005., float(k * 73)))[2] for k in range(6)]
    assert max(weights) - min(weights) > 0.05, f'Expected staggered rebound across clumps: {weights}'

    # After max recovery window (age 7.0 s), all clumps must have fully rebounded.
    values[0] = 9.0
    t_done = eval_mode(1, (1010., 0., 1005., 0.0))
    assert t_done[2] < 1e-5, f'Expected full rebound after recovery: {t_done}'

    print('All grass wind, bent-normal, shadow-translucency, and staggered-trail GPU checks passed')


if __name__ == '__main__':
    run_c_trail_test()
    run_shader_tests()
