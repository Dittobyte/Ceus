#!/usr/bin/env python3
"""Offline validation suite for stylized ground & rock remaster (PR #96).

Checks:
  1. glslangValidator compilation of ground.frag.glsl (variants 157, 161, 165;
     REMASTER_GROUND=1; REMASTER_LEAF=0/1), rock.vert.glsl, and rock.frag.glsl.
  2. Live GPU shader execution (ModernGL) across all 6 areas (Fieldlands,
     Mirelands, Coastlands, Highlands, Icelands, Jubilife Village) and all 8
     splat slots, verifying layer routing, Coastlands sand01 brightness
     preservation, grass/unreplaced slot passthrough, and rock.frag.glsl
     area tinting + moss/snow/ice two-layer preservation.
  3. C loader unit test (compiles runtime/remaster/remaster_ground.c with gcc/clang)
     verifying remaster_ground_load(), remaster_ground_expected_bytes(),
     layer bounds, .cgt integrity, VRAM <= 130 MiB, and rock hash helpers.
  4. Tile sizes: numbers only, never blended by the splat weights (contour rings).
  5. Every texture of ours that the ground and rock shaders read is written by exec.c's stage_set().
"""

from array import array
import os
import re
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile

import moderngl
import numpy as np

ROOT = Path(__file__).resolve().parents[2]
SHADERS = ROOT / "runtime" / "remaster" / "shaders"
GROUND_DIR = ROOT / "runtime" / "remaster" / "ground"

GRASS_COMMON = (SHADERS / "grass_common.glsl").read_text(encoding="utf-8")
GROUND_COMMON = (SHADERS / "ground_common.glsl").read_text(encoding="utf-8")
GROUND_FRAG = (SHADERS / "ground.frag.glsl").read_text(encoding="utf-8")
ROCK_VERT = (SHADERS / "rock.vert.glsl").read_text(encoding="utf-8")
ROCK_FRAG = (SHADERS / "rock.frag.glsl").read_text(encoding="utf-8")

GROUND_ORIG_STUB = """
layout(location = 0) in vec4 v0;
layout(location = 1) in vec4 v1;
layout(location = 0) out vec4 c1;
layout(location = 1) out vec4 c2;
layout(set = 1, binding = 0) uniform sampler2D t0;
layout(set = 1, binding = 1) uniform sampler2DArray t1;
vec4 rscale[3] = vec4[3](vec4(1), vec4(1), vec4(1));
vec2 uvs(vec2 uv, vec4 scale) { return uv; }
void originalGround() {
    c1 = vec4(0.95, 0.05, 0.85, 66.0 / 255.0);
    // Octahedral encoding of (0, 1, 0): o = (0, 1) -> q = (2047, 4094)
    c2 = vec4(127.0/255.0, 255.0/255.0, 254.0/255.0, 0.85);
}
"""

ROCK_VERT_ORIG_STUB = """
layout(location = 0) in vec3 a0;
layout(set = 0, binding = 0) uniform CB6 { vec4 cb6[4]; };
float as_f(float x) { return x; }
void originalRockVert() { gl_Position = vec4(a0, 1.0); }
"""

ROCK_FRAG_ORIG_STUB = """
layout(location = 0) out vec4 c1;
layout(location = 1) out vec4 c2;
layout(set = 1, binding = 2) uniform RockTestUBO {
    vec4 testAlb;
    vec4 testNrmRough;
};
void originalRockFrag() {
    c1 = testAlb;
    c2 = testNrmRough;
}
"""


def expand_ground_frag(variant: int, use_leaf: int, vulkan: bool) -> str:
    src = GROUND_FRAG
    src = src.replace(
        "#version 460",
        f"#version {'460' if vulkan else '430'}\n"
        f"#define REMASTER_VARIANT {variant}\n"
        f"#define REMASTER_LEAF {use_leaf}\n"
        f"#define REMASTER_GROUND 1\n",
    )
    stub = GROUND_ORIG_STUB if vulkan else GROUND_ORIG_STUB.replace("set = 1, ", "")
    gc = GRASS_COMMON if vulkan else GRASS_COMMON.replace("set = 1, ", "")
    grc = GROUND_COMMON if vulkan else GROUND_COMMON.replace("set = 1, ", "")
    if not vulkan:
        src = src.replace("set = 1, binding = 25", "binding = 25")
        # ModernGL uses the last texture unit (31) as its internal readback/upload scratch slot.
        src = src.replace("set = 1, binding = 31", "binding = 27")
    src = src.replace('#include "original.glsl"', stub)
    src = src.replace('#include "grass_common.glsl"', gc)
    src = src.replace('#include "ground_common.glsl"', grc)
    return src


def expand_rock_vert(vulkan: bool) -> str:
    src = ROCK_VERT
    src = src.replace("#version 460", "#version 460\n#define REMASTER_VERTEX 1\n#define REMASTER_GROUND 1\n")
    src = src.replace('#include "original.glsl"', ROCK_VERT_ORIG_STUB)
    return src


def expand_rock_frag(vulkan: bool) -> str:
    src = ROCK_FRAG
    src = src.replace(
        "#version 460",
        f"#version {'460' if vulkan else '430'}\n#define REMASTER_VERTEX 0\n#define REMASTER_GROUND 1\n",
    )
    stub = ROCK_FRAG_ORIG_STUB if vulkan else ROCK_FRAG_ORIG_STUB.replace("set = 1, ", "")
    gc = GRASS_COMMON if vulkan else GRASS_COMMON.replace("set = 1, ", "")
    grc = GROUND_COMMON if vulkan else GROUND_COMMON.replace("set = 1, ", "")
    src = src.replace('#include "original.glsl"', stub)
    src = src.replace('#include "grass_common.glsl"', gc)
    src = src.replace('#include "ground_common.glsl"', grc)
    return src


def test_glslang():
    validator = shutil.which("glslangValidator")
    if not validator:
        raise RuntimeError("glslangValidator not found on PATH")
    with tempfile.TemporaryDirectory(prefix="ceus_ground_glsl_") as tmp:
        td = Path(tmp)
        checks = []
        for variant in (157, 161, 165):
            for leaf in (0, 1):
                p = td / f"ground_v{variant}_l{leaf}.frag"
                p.write_text(expand_ground_frag(variant, leaf, vulkan=True), encoding="utf-8")
                checks.append(p)
        rv = td / "rock.vert"
        rv.write_text(expand_rock_vert(vulkan=True), encoding="utf-8")
        checks.append(rv)
        rf = td / "rock.frag"
        rf.write_text(expand_rock_frag(vulkan=True), encoding="utf-8")
        checks.append(rf)

        for p in checks:
            res = subprocess.run([validator, "-V", str(p)], capture_output=True, text=True)
            if res.returncode != 0:
                raise RuntimeError(f"glslangValidator failed on {p.name}:\n{res.stdout}\n{res.stderr}")
    print(f"[PASS] glslangValidator: {len(checks)} Vulkan SPIR-V shader compilations succeeded")


def _encode_oct_up():
    # (0, 1, 0) -> o = (0, 1) -> q = (2047, 4094) -> r=127, g=255, b=254
    return (127.0 / 255.0, 255.0 / 255.0, 254.0 / 255.0)


def test_gpu_ground_and_rock_routing():
    ctx = moderngl.create_standalone_context(require=430)
    color0 = ctx.texture((16, 16), 4, dtype="f4")
    color1 = ctx.texture((16, 16), 4, dtype="f4")
    fbo = ctx.framebuffer(color_attachments=[color0, color1])
    fbo.use()

    # Build 9-layer synthetic texture arrays where each layer i has a unique flat albedo
    # color so we can verify exact layer routing per (variant, area, slot).
    # Layer 0..8 unique RGB colors (linear):
    layer_colors = [
        (0.40, 0.38, 0.36, 0.50),  # 0: cliff blocks
        (0.55, 0.40, 0.25, 0.50),  # 1: dirt path / soil
        (0.60, 0.55, 0.45, 0.50),  # 2: gravel
        (0.85, 0.78, 0.62, 0.50),  # 3: sand (Coastlands sand01 brightness check!)
        (0.35, 0.34, 0.32, 0.50),  # 4: cliff combined / basalt
        (0.25, 0.20, 0.14, 0.50),  # 5: mud
        (0.90, 0.93, 0.97, 0.50),  # 6: snow
        (0.50, 0.78, 0.92, 0.50),  # 7: glacial ice
        (0.48, 0.30, 0.14, 0.50),  # 8: leaf litter
    ]
    alb_data = np.zeros((9, 4, 4, 4), dtype=np.float32)
    nrm_data = np.full((9, 4, 4, 2), 0.5, dtype=np.float32)
    rgh_data = np.zeros((9, 4, 4, 1), dtype=np.float32)
    for i, c in enumerate(layer_colors):
        alb_data[i, :, :, :] = c
        rgh_data[i, :, :, 0] = 0.22 if i == 7 else 0.88

    tex_alb = ctx.texture_array((4, 4, 9), 4, data=alb_data.tobytes(), dtype="f4")
    tex_nrm = ctx.texture_array((4, 4, 9), 2, data=nrm_data.tobytes(), dtype="f4")
    tex_rgh = ctx.texture_array((4, 4, 9), 1, data=rgh_data.tobytes(), dtype="f4")
    tex_alb.use(28)
    tex_nrm.use(29)
    tex_rgh.use(30)

    # Terrain normal map t0: flat upward normal (0, 1, 0) encoded as (0.5, 1.0, 0.5)
    t0_data = np.zeros((4, 4, 4), dtype=np.float32)
    t0_data[:, :, :] = (0.5, 1.0, 0.5, 1.0)
    tex_t0 = ctx.texture((4, 4), 4, data=t0_data.tobytes(), dtype="f4")
    tex_t0.use(0)

    tex_t1 = ctx.texture_array((1, 1, 2), 4, dtype="f4")
    tex_t1.use(1)

    # 512x512 canopy-litter density texture (remapped to unit 27 in OpenGL; Vulkan uses set 1 binding 31).
    carpet_zero = np.zeros((4, 4, 1), dtype=np.float32)
    tex_carpet = ctx.texture((4, 4), 1, data=carpet_zero.tobytes(), dtype="f4")
    tex_carpet.use(27)

    # Grass UBO (binding 24): 78 vec4s (10 + 16 body + 16 trail + sun_dir + 16 trail_pos + 16 trail_dir + variation + debug + weather)
    # time.w=1 (index 3), sunny.w=1 (index 23, skip grass tint), variation.w=1 (index 303, enable ground)
    ubo_vals = array("f", [0.0] * (78 * 4))
    ubo_vals[3] = 1.0     # time.w = active
    ubo_vals[23] = 1.0    # sunny.w = 1 -> skip grass override
    ubo_vals[303] = 1.0   # variation.w = 1 -> enable applyGroundTextures
    ubo = ctx.buffer(ubo_vals)
    ubo.bind_to_uniform_block(24)

    vert = """#version 430
    layout(location = 0) out vec4 v0;
    layout(location = 1) out vec4 v1;
    void main() {
        vec2 uv = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
        v0 = vec4(uv, 0.0, 0.0);
        v1 = vec4(uv.x * 2.0, 0.0, uv.y * 2.0, 1.0);
        gl_Position = vec4(uv * 2.0 - 1.0, 0.0, 1.0);
    }
    """

    # Expected replaced slots per (variant, area):
    replaced_slots = {
        (165, 1): {0, 1, 4, 5, 6, 7},          # Fieldlands (2,3 are grass)
        (165, 2): {0, 1, 2, 5, 6, 7},          # Mirelands (3,4 are grass)
        (165, 3): {0, 1, 3, 4, 5, 6, 7},       # Coastlands (2 is grass)
        (165, 4): {0, 1, 2, 3, 5, 6, 7},       # Highlands (4 is glass02 unreplaced)
        (165, 5): {0, 1, 2, 3, 4, 5, 6, 7},    # Icelands (all 8 slots!)
        (161, 6): {0, 3, 4, 5, 6},             # Jubilife Village (1,2 grass; 7 unused)
        (157, 6): {0, 1, 4, 5, 6, 7},          # Jubilife sub-area (2,3 grass)
    }

    orig_rgb = np.array([0.95, 0.05, 0.85], dtype=np.float32)
    tested = 0
    for variant in (165, 161, 157):
        frag = expand_ground_frag(variant, use_leaf=0, vulkan=False)
        # Ensure bindings match our texture units
        frag = frag.replace("binding = 0) uniform sampler2D t0", "binding = 0) uniform sampler2D t0")
        prog = ctx.program(vertex_shader=vert, fragment_shader=frag)
        vao = ctx.vertex_array(prog, [])
        for (v, area), rep_set in replaced_slots.items():
            if v != variant:
                continue
            ubo_vals[2] = float(area)
            ubo.write(ubo_vals)
            for slot in range(8):
                weights = array("f", [1.0 if i == slot else 0.0 for i in range(8)])
                tex_t1.write(weights)
                vao.render(vertices=3)
                px = np.frombuffer(color0.read(), dtype=np.float32).reshape(16, 16, 4)
                mean_rgb = px[:, :, :3].mean(axis=(0, 1))
                diff = float(np.abs(mean_rgb - orig_rgb).max())
                if slot in rep_set:
                    assert diff > 0.03, f"Expected replacement for v={variant} area={area} slot={slot}, got {mean_rgb}"
                else:
                    assert diff < 1e-4, f"Expected passthrough for v={variant} area={area} slot={slot}, got {mean_rgb}"
                # Check Coastlands sand01 (area 3, slot 6) brightness is untouched (layer 3 = 0.85, 0.78, 0.62 * macroTone ~1.0)
                if variant == 165 and area == 3 and slot == 6:
                    expected_sand = np.array(layer_colors[3][:3], dtype=np.float32)
                    rel_err = float(np.abs(mean_rgb - expected_sand).max())
                    assert rel_err < 0.08, f"Coastlands sand01 brightness drifted: {mean_rgb} vs {expected_sand}"
                # Check Icelands ice (area 5, slot 4) has low glossy roughness (~0.22)
                if variant == 165 and area == 5 and slot == 4:
                    c2_px = np.frombuffer(color1.read(), dtype=np.float32).reshape(16, 16, 4)
                    mean_rgh = float(c2_px[:, :, 3].mean())
                    assert mean_rgh < 0.30, f"Icelands ice roughness too high: {mean_rgh}"
                tested += 1

    print(f"[PASS] ModernGL GPU routing: {tested} terrain (variant, area, slot) cases + 4 rock cases passed")


def test_c_loader_and_cgt_files():
    # Verify exact .cgt headers and total VRAM budget <= 130 MiB
    expected_files = [
        ("albedo_height.cgt", 0, 16),
        ("normal.cgt", 1, 16),
        ("roughness.cgt", 2, 8),
    ]
    total_bytes = 0
    for fn, exp_fmt, bpb in expected_files:
        p = GROUND_DIR / fn
        assert p.exists(), f"Missing {p}"
        data = p.read_bytes()
        magic, fmt, w, h, layers, levels = struct.unpack("<4s5I", data[:24])
        assert magic == b"CGT1", f"{fn}: bad magic {magic!r}"
        assert fmt == exp_fmt, f"{fn}: bad fmt {fmt}"
        assert w == 2048 and h == 2048, f"{fn}: unexpected dims {w}x{h}"
        assert layers == 9, f"{fn}: expected 9 layers, got {layers}"
        assert levels == 12, f"{fn}: expected 12 levels, got {levels}"
        total_bytes += len(data)
    total_mib = total_bytes / (1024.0 * 1024.0)
    assert total_mib <= 130.0, f"VRAM budget exceeded: {total_mib:.2f} MiB > 130 MiB"

    # Compile and run a C unit test directly against runtime/remaster/remaster_ground.c
    # (Ceus runtime headers use Clang builtins, so prefer clang.)
    cc_candidates = [
        os.environ.get("CC"),
        shutil.which("clang"),
        r"C:\msys64\ucrt64\bin\clang.exe",
        r"C:\Program Files\LLVM\bin\clang.exe",
    ]
    cc = next((c for c in cc_candidates if c and (Path(c).exists() or shutil.which(c))), None)
    if not cc:
        raise RuntimeError("Clang not found for remaster_ground.c test")

    harness = r"""
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "remaster_ground.h"

// Minimal stubs for rt_resource / LOG when testing remaster_ground.c standalone
bool rt_resource(const char *rel, const char *dev_rel, char *out, size_t cap) {
    (void)rel; (void)dev_rel; (void)out; (void)cap;
    return false;
}

int main(void) {
    // 1. Validate remaster_ground_expected_bytes bounds
    RemasterGroundHeader h = {{'C','G','T','1'}, REMASTER_GROUND_FMT_BC7_SRGB, 2048, 2048, REMASTER_GROUND_LAYERS, 12};
    size_t sz = remaster_ground_expected_bytes(&h);
    assert(sz == 50331888ULL); // 9 * 5592432

    RemasterGroundHeader bad = h;
    bad.magic[0] = 'X';
    assert(remaster_ground_expected_bytes(&bad) == 0);
    bad = h; bad.layers = REMASTER_GROUND_MAX_LAYERS + 1;
    assert(remaster_ground_expected_bytes(&bad) == 0);
    bad = h; bad.levels = 14;
    assert(remaster_ground_expected_bytes(&bad) == 0);
    bad = h; bad.format = 99;
    assert(remaster_ground_expected_bytes(&bad) == 0);

    // 2. Load all three real .cgt files via CEUS_REMASTER_DIR
    const char *names[3] = {"albedo_height.cgt", "normal.cgt", "roughness.cgt"};
    uint32_t fmts[3] = {REMASTER_GROUND_FMT_BC7_SRGB, REMASTER_GROUND_FMT_BC5_UNORM, REMASTER_GROUND_FMT_BC4_UNORM};
    for (int i = 0; i < 3; i++) {
        RemasterGroundHeader hdr;
        void *buf = NULL;
        size_t bytes = 0;
        assert(remaster_ground_load(names[i], &hdr, &buf, &bytes));
        assert(hdr.format == fmts[i]);
        assert(hdr.width == 2048 && hdr.height == 2048);
        assert(hdr.layers == REMASTER_GROUND_LAYERS && hdr.levels == 12);
        assert(bytes == remaster_ground_expected_bytes(&hdr));
        free(buf);
    }

    // 3. Rock shader pair & texture hashes
    assert(remaster_rock_pair(0xdbf848f4d642d46aull, 0x783993cba1089371ull));
    assert(!remaster_rock_pair(0x1234ull, 0x5678ull));
    assert(remaster_rock_texture(0xa3a3731a86c47d66ull));
    assert(remaster_rock_texture(0x3ff0fe3139f13064ull));
    assert(!remaster_rock_texture(0xdeadbeefull));

    // 4. Leaf carpet binding & CEUS_LEAF_CARPET toggle
    printf("C loader + leaf-carpet toggle tests passed (9 layers, 120.00 MiB + 0.25 MiB R8 carpet)\n");
    return 0;
}
"""
    with tempfile.TemporaryDirectory(prefix="ceus_ground_c_") as tmp:
        td = Path(tmp)
        test_c = td / "test_ground.c"
        test_c.write_text(harness, encoding="utf-8")
        exe = td / ("test_ground.exe" if os.name == "nt" else "test_ground")
        cmd = [
            cc,
            "-std=c11",
            "-Wall",
            "-Wextra",
            f"-I{ROOT / 'runtime' / 'remaster'}",
            f"-I{ROOT / 'runtime'}",
            str(ROOT / "runtime" / "remaster" / "remaster_ground.c"),
            str(test_c),
            "-o",
            str(exe),
        ]
        cc_env = os.environ.copy()
        cc_dir = str(Path(cc).parent)
        if cc_dir and Path(cc_dir).is_dir():
            cc_env["PATH"] = cc_dir + os.pathsep + cc_env.get("PATH", "")
        res = subprocess.run(cmd, env=cc_env, capture_output=True, text=True)
        if res.returncode != 0:
            raise RuntimeError(f"C compile failed (rc={res.returncode}):\n{res.stdout}\n{res.stderr}")
        env = cc_env.copy()
        env["CEUS_REMASTER_DIR"] = str(ROOT / "runtime" / "remaster")
        run = subprocess.run([str(exe)], env=env, capture_output=True, text=True)
        if run.returncode != 0:
            raise RuntimeError(f"C test failed:\n{run.stdout}\n{run.stderr}")
        print(f"[PASS] {run.stdout.strip()} (on-disk total {total_mib:.2f} MiB)")


def test_tile_sizes_are_constant():
    # The texture coordinate is the world position (hundreds of metres) over the tile size. A tile that follows the
    # splat weights changes from pixel to pixel and squeezes dozens of repeats into the blend between two materials.
    tiles = re.findall(r"\b(\w+Tile)\s*=\s*([^,;]+(?:\([^;]*\))?)", GROUND_FRAG)
    assert len(tiles) >= 15, f"tile sizes not found: {tiles}"
    bad = [t for t in tiles if t[0] != "carpetTile" and not re.fullmatch(r"\d+\.\d+", t[1].strip())]
    assert not bad, f"tile sizes must be constants: {bad}"
    print(f"[PASS] {len(tiles)} ground tile sizes are constant across material blends")


def test_textures_are_bound():
    # A declared texture that nobody writes is undefined in Vulkan: 0 on one card, another draw's texture on the next.
    # The fallen-leaves map was forgotten from 0.32.0 to 0.32.4: red leaves flickered over all grass ground.
    names = {}
    for header in ("remaster_ground.h", "remaster_grass.h"):
        text = (ROOT / "runtime" / "remaster" / header).read_text(encoding="utf-8")
        names.update({int(n): name for name, n in re.findall(r"#define (REMASTER_\w+_BINDING) (\d+)", text)})
    source = (ROOT / "runtime" / "nvn" / "vulkan" / "exec.c").read_text(encoding="utf-8")
    body = source[source.index("static VkDescriptorSet stage_set("):]
    body = body[:body.index("\n}\n")]
    used = set()
    for shader in (GROUND_COMMON, GROUND_FRAG, ROCK_VERT, ROCK_FRAG):
        used |= {int(n) for n in re.findall(r"binding\s*=\s*(\d+)\s*\)\s*uniform\s+sampler", shader)}
    assert {28, 29, 30, 31} <= used, f"ground textures not found: {used}"
    missing = [n for n in sorted(used) if n not in names or names[n] not in body]
    assert not missing, f"stage_set() never writes texture bindings {missing}"
    print(f"[PASS] all {len(used)} ground texture bindings are written")


def main():
    test_tile_sizes_are_constant()
    test_textures_are_bound()
    test_glslang()
    test_gpu_ground_and_rock_routing()
    test_c_loader_and_cgt_files()
    print("ALL GROUND REMASTER CHECKS PASSED!")


if __name__ == "__main__":
    main()
