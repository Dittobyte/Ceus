#!/usr/bin/env python3
"""Offline validation suite for universal painted grass blades & distinct tall hiding grass."""

import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SHADERS = ROOT / "runtime" / "remaster" / "shaders"
GRASS_INI = ROOT / "runtime" / "remaster" / "grass.ini"

GRASS_COMMON = (SHADERS / "grass_common.glsl").read_text(encoding="utf-8")
LAWN_VERT = (SHADERS / "lawn.vert.glsl").read_text(encoding="utf-8")
LAWN_FRAG = (SHADERS / "lawn.frag.glsl").read_text(encoding="utf-8")
GRASS_VERT = (SHADERS / "grass.vert.glsl").read_text(encoding="utf-8")

C_LAWN_TEST = r"""
#include "remaster/remaster_lawn.h"
#include "remaster/remaster_tree_density.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t g_map[REMASTER_LAWN_PIX];
static uint64_t g_ver = 1;
static uint8_t g_carpet[REMASTER_LEAF_CARPET_PIX];
static uint64_t g_carpet_ver = 1;
static int g_mode = 0; // 0 = normal, 1 = steep cliff at x > 520, 2 = full open plain (cap test)

uint64_t remaster_tree_lawn(int area, uint64_t previous, uint8_t *density, float *extent) {
    if (area < 1 || area > 6 || !density) return 0;
    if (extent) *extent = 120.0f;
    if (previous != g_ver) memcpy(density, g_map, REMASTER_LAWN_PIX);
    return g_ver;
}

uint64_t remaster_tree_leaf_carpet(int area, uint64_t previous, uint8_t *out_512x512) {
    if (area < 0 || area > 6 || !out_512x512) return 0;
    if (previous != g_carpet_ver) memcpy(out_512x512, g_carpet, REMASTER_LEAF_CARPET_PIX);
    return g_carpet_ver;
}

bool remaster_tree_ground(float x, float z, float *height, float normal[3]) {
    if (x < 0 || x >= 1025 || z < 0 || z >= 1025) return false;
    *height = 50.0f + 0.05f * (x - 500.0f);
    if (g_mode == 1 && x > 520.0f) {
        normal[0] = 0.90f; normal[1] = 0.43f; normal[2] = 0.0f;
    } else {
        normal[0] = -0.05f; normal[1] = 0.9987f; normal[2] = 0.0f;
    }
    return true;
}

static void set_env(const char *k, const char *v) {
#ifdef _WIN32
    _putenv_s(k, v ? v : "");
#else
    if (v) setenv(k, v, 1);
    else unsetenv(k);
#endif
}

// Perspective looking along +Z from eye = (500, 52, 500).
static void make_vp(float vp[16], float ex, float ey, float ez, float yaw) {
    float fx = sinf(yaw), fz = cosf(yaw);
    float rx = cosf(yaw), rz = -sinf(yaw);
    float f = 1.73205f; // ~60 deg vertical FOV
    float aspect = 16.0f / 9.0f;
    float s_x = f / aspect, s_y = f;
    float nearp = 0.1f, farp = 1000.0f;
    float a = farp / (farp - nearp), b = -nearp * a;
    // Column-major view * proj (world -> clip, +Z forward)
    float v[16] = {
        rx, 0, fx, 0,
        0,  1, 0,  0,
        rz, 0, fz, 0,
        -(rx * ex + rz * ez), -ey, -(fx * ex + fz * ez), 1
    };
    float p[16] = {
        s_x, 0,   0, 0,
        0,   s_y, 0, 0,
        0,   0,   a, 1,
        0,   0,   b, 0
    };
    memset(vp, 0, 64);
    for (int c = 0; c < 4; ++c)
        for (int r = 0; r < 4; ++r)
            for (int k = 0; k < 4; ++k)
                vp[c * 4 + r] += p[k * 4 + r] * v[c * 4 + k];
}

int main(void) {
    set_env("CEUS_UNIVERSAL_GRASS_DENSITY", NULL);
    static RemasterLawn lawn;
    RemasterGrass g = {0};
    g.time[2] = 1.0f; // Fieldlands
    g.time[3] = 1.0f; // valid
    g.eye[0] = 500.0f; g.eye[1] = 52.0f; g.eye[2] = 500.0f; g.eye[3] = 21.44f;
    g.shape[2] = 32.0f;
    g.debug[2] = 1.0f; // high quality

    // Fill grass everywhere except a road strip (x in [498, 502]) and a stealth hiding patch (z in [506, 512], x in [505, 512]).
    memset(g_map, 255, sizeof g_map);
    for (int z = 0; z < 1024; ++z) {
        for (int x = 498; x <= 502; ++x) g_map[z * 1024 + x] = 0;
        g_map[z * 1024 + 503] = 90; // verge taper
    }
    for (int z = 506; z <= 512; ++z)
        for (int x = 505; x <= 512; ++x)
            g_map[z * 1024 + x] = 0;

    float vp[16];
    make_vp(vp, 500.0f, 52.0f, 500.0f, 0.0f);

    // 1. All 6 areas (including Highlands=4 and Village=6) must generate blades cleanly.
    for (int area = 1; area <= 6; ++area) {
        g.time[2] = (float)area;
        remaster_lawn_build(&lawn, &g, vp);
        assert(lawn.near_count > 50);
        assert(lawn.far_count > 50);
        assert(lawn.near_count + lawn.far_count <= REMASTER_LAWN_CAP);
    }

    // 2. Verify strict exclusion over road strip & stealth hiding grass, plus verge taper.
    g.time[2] = 1.0f;
    remaster_lawn_build(&lawn, &g, vp);
    int found_verge = 0;
    float verge_sum = 0.0f;
    uint32_t total = lawn.near_count + lawn.far_count;
    for (uint32_t i = 0; i < total; ++i) {
        float x = lawn.inst[i].pos_scale[0];
        float z = lawn.inst[i].pos_scale[2];
        int ix = (int)(x * (1024.0f / 1025.0f));
        int iz = (int)(z * (1024.0f / 1025.0f));
        assert(g_map[iz * 1024 + ix] > 0);
        assert(!(ix >= 498 && ix <= 502));
        assert(!(ix >= 505 && ix <= 512 && iz >= 506 && iz <= 512));
        if (ix == 503) {
            found_verge++;
            verge_sum += lawn.inst[i].norm_edge[3];
        }
    }
    assert(found_verge > 0);
    assert(verge_sum / (float)found_verge < 0.75f);

    // 3. Steep cliff rejection (norm.y < 0.58)
    g_mode = 1;
    remaster_lawn_build(&lawn, &g, vp);
    for (uint32_t i = 0; i < lawn.near_count + lawn.far_count; ++i) {
        assert(lawn.inst[i].pos_scale[0] <= 520.0f);
    }
    g_mode = 0;

    // 4. World-space stability across camera rotation (same cell stays at exact same world coords)
    RemasterLawn a_view, b_view;
    remaster_lawn_build(&a_view, &g, vp);
    float vp_rot[16];
    make_vp(vp_rot, 500.0f, 52.0f, 500.0f, 0.15f);
    remaster_lawn_build(&b_view, &g, vp_rot);
    int exact_matches = 0;
    for (uint32_t i = 0; i < a_view.near_count && i < 64; ++i) {
        for (uint32_t j = 0; j < b_view.near_count; ++j) {
            if (fabsf(a_view.inst[i].pos_scale[0] - b_view.inst[j].pos_scale[0]) < 1e-5f &&
                fabsf(a_view.inst[i].pos_scale[2] - b_view.inst[j].pos_scale[2]) < 1e-5f) {
                exact_matches++;
                break;
            }
        }
    }
    assert(exact_matches >= 40);

    // 5. Density override scales instance counts
    set_env("CEUS_UNIVERSAL_GRASS_DENSITY", "0.5");
    RemasterLawn half_view;
    remaster_lawn_build(&half_view, &g, vp);
    assert(half_view.near_count + half_view.far_count < (a_view.near_count + a_view.far_count) * 3 / 4);
    set_env("CEUS_UNIVERSAL_GRASS_DENSITY", NULL);

    // 6. Cap & nearest-priority eviction in huge open field (vp = NULL disables frustum cull)
    memset(g_map, 255, sizeof g_map);
    g_ver++;
    g.shape[2] = 36.0f;
    remaster_lawn_build(&lawn, &g, NULL);
    assert(lawn.near_count + lawn.far_count == REMASTER_LAWN_CAP);
    // All near instances must survive eviction before far ones.
    assert(lawn.near_count > 1000);

    // 7. Canopy leaf-carpet clearing & height thinning (probabilistic clear + 0.25..0.55x surviving scale;
    // exact 1.0x count and scale restored when CEUS_LEAF_CARPET=0)
    set_env("CEUS_LEAF_CARPET", NULL);
    g.shape[2] = 28.0f;
    memset(g_carpet, 0, sizeof g_carpet);
    g_carpet_ver++;
    RemasterLawn open_meadow, heavy_carpet, carpet_off;
    remaster_lawn_build(&open_meadow, &g, vp);
    assert(open_meadow.near_count > 100);

    memset(g_carpet, 255, sizeof g_carpet);
    g_carpet_ver++;
    remaster_lawn_build(&heavy_carpet, &g, vp);
    assert(heavy_carpet.near_count > 0);
    assert(heavy_carpet.near_count < open_meadow.near_count * 35 / 100);

    double ratio_sum = 0.0;
    uint32_t matched = 0;
    for (uint32_t i = 0; i < heavy_carpet.near_count; ++i) {
        float hx = heavy_carpet.inst[i].pos_scale[0];
        float hz = heavy_carpet.inst[i].pos_scale[2];
        for (uint32_t j = 0; j < open_meadow.near_count; ++j) {
            if (fabsf(open_meadow.inst[j].pos_scale[0] - hx) < 1e-5f &&
                fabsf(open_meadow.inst[j].pos_scale[2] - hz) < 1e-5f) {
                float r = heavy_carpet.inst[i].pos_scale[3] / open_meadow.inst[j].pos_scale[3];
                assert(r >= 0.249f && r <= 0.551f);
                ratio_sum += (double)r;
                matched++;
                break;
            }
        }
    }
    assert(matched == heavy_carpet.near_count);
    double mean_ratio = ratio_sum / (double)matched;
    assert(mean_ratio > 0.30 && mean_ratio < 0.50);

    set_env("CEUS_LEAF_CARPET", "0");
    remaster_lawn_build(&carpet_off, &g, vp);
    assert(carpet_off.near_count == open_meadow.near_count);
    for (uint32_t i = 0; i < open_meadow.near_count; ++i) {
        assert(fabsf(carpet_off.inst[i].pos_scale[3] - open_meadow.inst[i].pos_scale[3]) < 1e-6f);
    }
    set_env("CEUS_LEAF_CARPET", NULL);

    // 8. Walking forward must not make grass pop: a tuft keeps its place, and within the outer fade its size changes
    // by little per step (two lattices with a seam swapped every tuft at 13.5 m). Half density keeps the full circle
    // (no view) below the cap. Size = blade scale * the normal's length (the growth).
    memset(g_map, 255, sizeof g_map);
    g_ver++;
    set_env("CEUS_LEAF_CARPET", "0");
    set_env("CEUS_UNIVERSAL_GRASS_DENSITY", "0.5");
    g.shape[2] = 28.0f;
    static RemasterLawn walk[2];
    float worst = 0.0f;
    g.eye[2] = 500.0f;
    remaster_lawn_build(&walk[0], &g, NULL);
    for (int step = 1; step <= 60; ++step) {
        RemasterLawn *was = &walk[(step - 1) & 1], *now = &walk[step & 1];
        g.eye[2] = 500.0f + 0.1f * step;
        remaster_lawn_build(now, &g, NULL);
        assert(now->near_count + now->far_count < REMASTER_LAWN_CAP);
        for (int dir = 0; dir < 2; ++dir) { // appeared or grew, then vanished or shrank
            const RemasterLawn *a = dir ? now : was, *b = dir ? was : now;
            for (uint32_t i = 0; i < b->near_count + b->far_count; ++i) {
                const float *p = b->inst[i].pos_scale, *n = b->inst[i].norm_edge;
                if (hypotf(p[0] - g.eye[0], p[2] - g.eye[2]) > 24.0f) continue;
                float size = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]), before = 0.0f;
                for (uint32_t j = 0; j < a->near_count + a->far_count; ++j) {
                    const float *q = a->inst[j].pos_scale, *m = a->inst[j].norm_edge;
                    if (p[0] != q[0] || p[2] != q[2]) continue;
                    assert(p[1] == q[1] && p[3] == q[3]);
                    before = sqrtf(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]);
                    break;
                }
                worst = fmaxf(worst, fabsf(size - before));
            }
        }
    }
    printf("largest size change of a tuft in a 10 cm step: %.3f\n", worst);
    fflush(stdout);
    assert(worst < 0.05f);

    // 9. The densest setting at the longest distance still fits, so the cap never cuts the meadow's far edge in play.
    set_env("CEUS_UNIVERSAL_GRASS_DENSITY", "1.5");
    g.shape[2] = 36.0f;
    g.eye[2] = 500.0f;
    remaster_lawn_build(&lawn, &g, vp);
    assert(lawn.near_count + lawn.far_count < REMASTER_LAWN_CAP);
    set_env("CEUS_UNIVERSAL_GRASS_DENSITY", NULL);

    // 10. Low quality: only the 13-blade tufts that always stand.
    uint32_t high = (remaster_lawn_build(&lawn, &g, vp), lawn.near_count + lawn.far_count);
    g.debug[2] = 0.0f;
    remaster_lawn_build(&lawn, &g, vp);
    assert(lawn.near_count == 0 && lawn.far_count > 100 && lawn.far_count < high);
    set_env("CEUS_LEAF_CARPET", NULL);

    printf("C universal lawn + leaf-carpet checks passed (near=%u far=%u cap=%u carpet_kept=%u/%u mean=%.3fx)\n",
           lawn.near_count, lawn.far_count, (unsigned)REMASTER_LAWN_CAP,
           heavy_carpet.near_count, open_meadow.near_count, mean_ratio);
    return 0;
}
"""


def expand_lawn(vertex: bool, depth_only: bool, flip_x: int, flip_y: int, minus_one: int) -> str:
    src = LAWN_VERT if vertex else LAWN_FRAG
    header = (
        "#version 460\n"
        f"#define REMASTER_VERTEX {int(vertex)}\n"
        f"#define REMASTER_DEPTH {int(depth_only)}\n"
        f"#define REMASTER_FLIP_X {flip_x}\n"
        f"#define REMASTER_FLIP_Y {flip_y}\n"
        f"#define REMASTER_DEPTH_MINUS_ONE {minus_one}\n"
    )
    src = src.replace("#version 460\n", header, 1)
    src = src.replace('#include "grass_common.glsl"', GRASS_COMMON)
    return src


def test_glslang():
    validator = shutil.which("glslangValidator")
    if not validator:
        raise RuntimeError("glslangValidator not found on PATH")
    with tempfile.TemporaryDirectory(prefix="ceus_lawn_glsl_") as tmp:
        td = Path(tmp)
        checks = []
        for depth_only in (False, True):
            for fx, fy, mo in ((0, 0, 0), (1, 1, 1)):
                vp = td / f"lawn_d{int(depth_only)}_{fx}{fy}{mo}.vert"
                vp.write_text(expand_lawn(True, depth_only, fx, fy, mo), encoding="utf-8")
                checks.append(vp)
            fp = td / f"lawn_d{int(depth_only)}.frag"
            fp.write_text(expand_lawn(False, depth_only, 0, 0, 0), encoding="utf-8")
            checks.append(fp)
        # Also validate grass.vert.glsl with updated tall hiding grass styling.
        for kind in (1, 2):
            gv = GRASS_VERT.replace(
                "#version 460\n",
                f"#version 460\n#define REMASTER_VERTEX 1\n#define REMASTER_DEPTH 0\n"
                f"#define REMASTER_KIND {kind}\n#define REMASTER_TUFTS 3\n"
                f"#define REMASTER_FLIP_X 0\n#define REMASTER_FLIP_Y 0\n#define REMASTER_DEPTH_MINUS_ONE 0\n",
                1,
            ).replace('#include "grass_common.glsl"', GRASS_COMMON)
            gp = td / f"grass_k{kind}.vert"
            gp.write_text(gv, encoding="utf-8")
            checks.append(gp)
        for p in checks:
            res = subprocess.run([validator, "-V", str(p)], capture_output=True, text=True)
            if res.returncode != 0:
                raise RuntimeError(f"glslangValidator failed on {p.name}:\n{res.stdout}\n{res.stderr}")
    print(f"[PASS] glslangValidator: {len(checks)} Vulkan SPIR-V compilations succeeded")


def test_c_lawn():
    cc_env = os.environ.get("CC")
    if cc_env:
        cc_cmd = shlex.split(cc_env, posix=(os.name != "nt"))
    else:
        cc = shutil.which("clang") or shutil.which("gcc")
        if not cc:
            raise RuntimeError("No C compiler (clang/gcc) found on PATH")
        cc_cmd = [cc]
    with tempfile.TemporaryDirectory(prefix="ceus_lawn_c_") as tmp:
        td = Path(tmp)
        harness = td / "test_lawn.c"
        harness.write_text(C_LAWN_TEST, encoding="utf-8")
        exe = td / ("test_lawn.exe" if os.name == "nt" else "test_lawn")
        cmd = cc_cmd + [
            "-std=c11",
            "-O2",
            "-I",
            str(ROOT / "runtime"),
            str(harness),
            str(ROOT / "runtime" / "remaster" / "remaster_lawn.c"),
            "-lm",
            "-o",
            str(exe),
        ]
        res = subprocess.run(cmd, capture_output=True, text=True)
        if res.returncode != 0:
            raise RuntimeError(f"C compile failed:\n{res.stdout}\n{res.stderr}")
        run = subprocess.run([str(exe)], capture_output=True, text=True)
        if run.returncode != 0:
            raise RuntimeError(f"C test failed:\n{run.stdout}\n{run.stderr}")
        print(f"[PASS] {run.stdout.strip()}")


def test_hiding_grass_distinction():
    text = GRASS_INI.read_text(encoding="utf-8")
    sections = {}
    cur = None
    for raw in text.splitlines():
        line = raw.split(";", 1)[0].strip()
        if not line:
            continue
        if line.startswith("[") and line.endswith("]"):
            cur = line[1:-1]
            sections[cur] = {}
        elif "=" in line and cur:
            k, v = [p.strip() for p in line.split("=", 1)]
            sections[cur][k] = [float(x) for x in v.split()]

    def luma(rgb):
        return 0.2126 * rgb[0] + 0.7152 * rgb[1] + 0.0722 * rgb[2]

    assert sections["default"]["tall_height"][0] > 1.05, "tall_height must clearly exceed 1.0"
    for sec in ("default", "mirelands", "icelands"):
        base = sections["default"]
        s = {**base, **sections[sec]}
        short_lum = luma(s["sunny"])
        tall_lum = luma(s["tall_sunny"])
        assert tall_lum < short_lum * 0.65, f"{sec}: tall_sunny ({tall_lum:.3f}) should be distinctly darker than sunny ({short_lum:.3f})"
        short_shade_lum = luma(s["shade"])
        tall_shade_lum = luma(s["tall_shade"])
        assert tall_shade_lum < short_shade_lum * 0.65, f"{sec}: tall_shade should be distinctly darker than shade"
        # Tall hiding grass should stay cooler (higher blue-to-red ratio) than meadow grass.
        tall_cool = s["tall_sunny"][2] / max(s["tall_sunny"][0], 1e-4)
        short_cool = s["sunny"][2] / max(s["sunny"][0], 1e-4)
        assert tall_cool > short_cool * 1.5, f"{sec}: tall_sunny should be cooler emerald/teal than short sunny grass"
    print("[PASS] tall hiding grass palette & height distinction verified across default, mirelands, icelands")


if __name__ == "__main__":
    test_glslang()
    test_c_lawn()
    test_hiding_grass_distinction()
    print("All universal lawn & hiding grass offline tests passed.")
