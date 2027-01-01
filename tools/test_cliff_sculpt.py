#!/usr/bin/env python3
"""Offline validation suite for Remaster PR #6:
Sculpted Painterly Cliffs, Faceted Stone Relief & Ecological Mossy Boulders.

Checks:
  1. glslangValidator -V (zero warnings) on:
     - runtime/remaster/shaders/rock.frag.glsl
     - a Vulkan fragment shader wrapper exercising sculptCliffFace(...) and
       groundCliffSculptEnabled(...) from runtime/remaster/shaders/ground_common.glsl
     - ground_common.glsl with REMASTER_GROUND=0 (passthrough guard)
  2. Live ModernGL GPU checks for sculptCliffFace(...) across steep cliffs,
     flat terrain, verdant ledge moss (Fieldlands), Coastlands palette harmony,
     alpine snow ledges (Icelands), and distant mountain faces (40-250 m),
     plus faceted boulder shading in rock.frag.glsl.
  3. CVM1 binary validation of boulder_moss_{0,1,2}.cvm: header, 4 LODs,
     finite vertices, unit normals, kind=7/role=0, walk-through bounds
     (minY < 0, maxY <= 0.35 m), and LOD0 triangle budget (80-140 tris),
     plus standalone Clang unit tests against remaster_mesh.c & remaster_ground.c.
  4. debris.inc registration check for boulder_moss_{0,1,2}.
"""

from array import array
import math
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile

import moderngl
import numpy as np

ROOT = Path(__file__).resolve().parents[1]
SHADERS = ROOT / "runtime" / "remaster" / "shaders"
TREES_DIR = ROOT / "runtime" / "remaster" / "painted" / "trees"
DEBRIS_INC = ROOT / "runtime" / "nvn" / "vulkan" / "debris.inc"

GRASS_COMMON = (SHADERS / "grass_common.glsl").read_text(encoding="utf-8")
GROUND_COMMON = (SHADERS / "ground_common.glsl").read_text(encoding="utf-8")
ROCK_FRAG = (SHADERS / "rock.frag.glsl").read_text(encoding="utf-8")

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

CLIFF_WRAPPER_TMPL = """#version {version}
#define REMASTER_VERTEX 0
#define REMASTER_GROUND {remaster_ground}
{grass_common}
{ground_common}

layout(location = 0) in vec4 vWorld;
layout(location = 0) out vec4 outAlbedo;
layout(location = 1) out vec4 outNormalRough;

layout({ubo_set}binding = 2) uniform CliffTestUBO {{
    vec4 baseNormalArea;   // xyz = baseN, w = area
    vec4 distGrassFlag;    // x = dist, y = grassEdge, z = groundFlag, w = unused
    vec4 baseAlbedoRough;  // rgb = initial stone albedo, a = initial rough
}};

void main() {{
#if REMASTER_GROUND
    GroundSample s;
    s.albedo = baseAlbedoRough.rgb;
    s.normal = normalize(baseNormalArea.xyz);
    s.rough = baseAlbedoRough.a;
    s.height = 0.5;
    if (groundCliffSculptEnabled(distGrassFlag.z)) {{
        sculptCliffFace(vWorld.xyz, normalize(baseNormalArea.xyz),
                        distGrassFlag.x, int(baseNormalArea.w + 0.5),
                        distGrassFlag.y, s);
    }}
    outAlbedo = vec4(s.albedo, s.height);
    outNormalRough = vec4(s.normal, s.rough);
#else
    outAlbedo = vec4(baseAlbedoRough.rgb, 0.5);
    outNormalRough = vec4(normalize(baseNormalArea.xyz), baseAlbedoRough.a);
#endif
}}
"""


def expand_rock_frag(vulkan: bool) -> str:
    src = ROCK_FRAG.replace(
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


def expand_cliff_wrapper(vulkan: bool, remaster_ground: int = 1) -> str:
    gc = GRASS_COMMON if vulkan else GRASS_COMMON.replace("set = 1, ", "")
    grc = GROUND_COMMON if vulkan else GROUND_COMMON.replace("set = 1, ", "")
    return CLIFF_WRAPPER_TMPL.format(
        version="460" if vulkan else "430",
        remaster_ground=remaster_ground,
        grass_common=gc,
        ground_common=grc,
        ubo_set="set = 1, " if vulkan else "",
    )


def test_glslang_zero_warnings():
    validator = shutil.which("glslangValidator")
    if not validator:
        raise RuntimeError("glslangValidator not found on PATH")
    with tempfile.TemporaryDirectory(prefix="ceus_cliff_glsl_") as tmp:
        td = Path(tmp)
        cases = [
            ("rock.frag", expand_rock_frag(vulkan=True)),
            ("cliff_sculpt.frag", expand_cliff_wrapper(vulkan=True, remaster_ground=1)),
            ("cliff_guard_off.frag", expand_cliff_wrapper(vulkan=True, remaster_ground=0)),
        ]
        for name, src in cases:
            p = td / name
            p.write_text(src, encoding="utf-8")
            spv = td / (name + ".spv")
            res = subprocess.run([validator, "-V", "-o", str(spv), str(p)],
                                 capture_output=True, text=True)
            combined = (res.stdout + "\n" + res.stderr).strip()
            if res.returncode != 0:
                raise RuntimeError(f"glslangValidator failed on {name}:\n{combined}")
            if "WARNING" in combined.upper():
                raise RuntimeError(f"glslangValidator emitted warning on {name}:\n{combined}")
            assert spv.exists() and spv.stat().st_size > 0, f"Empty SPIR-V for {name}"
    print(f"[PASS] glslangValidator -V: {len(cases)} Vulkan SPIR-V compilations passed with zero warnings")


def test_gpu_cliff_and_boulder_math():
    ctx = moderngl.create_standalone_context(require=430)
    c0 = ctx.texture((32, 32), 4, dtype="f4")
    c1 = ctx.texture((32, 32), 4, dtype="f4")
    fbo = ctx.framebuffer(color_attachments=[c0, c1])
    fbo.use()

    vert = """#version 430
    layout(location = 0) out vec4 vWorld;
    void main() {
        vec2 uv = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
        // Span a 12 m x 12 m vertical cliff wall in world space
        vWorld = vec4(uv.x * 12.0 + 100.0, uv.y * 12.0 + 35.0, 220.0 + uv.x * 3.0, 1.0);
        gl_Position = vec4(uv * 2.0 - 1.0, 0.0, 1.0);
    }
    """
    prog = ctx.program(vertex_shader=vert, fragment_shader=expand_cliff_wrapper(vulkan=False, remaster_ground=1))
    vao = ctx.vertex_array(prog, [])

    # Synthetic 9-layer ground arrays matching layer indices 0..8 (6=snow, 7=ice)
    alb_data = np.full((9, 4, 4, 4), (0.40, 0.39, 0.38, 0.50), dtype=np.float32)
    alb_data[6, :, :, :] = (0.90, 0.93, 0.97, 0.50)  # snow
    alb_data[7, :, :, :] = (0.50, 0.78, 0.92, 0.50)  # glacial ice
    nrm_data = np.full((9, 4, 4, 2), 0.5, dtype=np.float32)
    rgh_data = np.full((9, 4, 4, 1), 0.88, dtype=np.float32)
    rgh_data[7, :, :, 0] = 0.22  # glossy glacial ice
    ctx.texture_array((4, 4, 9), 4, data=alb_data.tobytes(), dtype="f4").use(28)
    ctx.texture_array((4, 4, 9), 2, data=nrm_data.tobytes(), dtype="f4").use(29)
    ctx.texture_array((4, 4, 9), 1, data=rgh_data.tobytes(), dtype="f4").use(30)

    ubo_vals = array("f", [0.0] * (78 * 4))
    ubo_vals[3] = 1.0          # time.w = active
    ubo_vals[75 * 4 + 3] = 1.0 # variation.w = ground + cliff sculpt ON
    grass_ubo = ctx.buffer(ubo_vals)
    grass_ubo.bind_to_uniform_block(24)

    cliff_ubo = ctx.buffer(reserve=48)
    cliff_ubo.bind_to_uniform_block(2)

    def run_cliff(base_n, area, dist, grass_edge=0.0, flag=1.0, base_alb=(0.40, 0.39, 0.38)):
        cliff_ubo.write(array("f", [
            base_n[0], base_n[1], base_n[2], float(area),
            float(dist), float(grass_edge), float(flag), 0.0,
            base_alb[0], base_alb[1], base_alb[2], 0.88,
        ]))
        vao.render(vertices=3)
        alb = np.frombuffer(c0.read(), dtype=np.float32).reshape(32, 32, 4)
        nrm = np.frombuffer(c1.read(), dtype=np.float32).reshape(32, 32, 4)
        assert np.all(np.isfinite(alb)) and np.all(np.isfinite(nrm)), "NaN/Inf detected"
        return alb, nrm

    # 1. Flat ground (baseN.y = 1.0) at near distance must stay untouched
    alb_flat, nrm_flat = run_cliff((0.0, 1.0, 0.0), area=1, dist=15.0)
    assert np.max(np.abs(alb_flat[:, :, :3] - np.array([0.40, 0.39, 0.38]))) < 1e-4, "Flat ground was modified"

    # 2. Toggle off (flag=0.75, CEUS_CLIFF_SCULPT=0) must leave steep cliff untouched
    alb_off, _ = run_cliff((0.92, 0.39, 0.0), area=1, dist=18.0, flag=0.75)
    assert np.max(np.abs(alb_off[:, :, :3] - np.array([0.40, 0.39, 0.38]))) < 1e-4, "Toggle off modified cliff"

    # 3. Steep Fieldlands cliff (baseN.y = 0.39) at 18 m -> chiseled facets + ledge moss + crevice AO
    alb_f1, nrm_f1 = run_cliff((0.92, 0.39, 0.0), area=1, dist=18.0)
    nrm_std_near = float(np.linalg.norm(np.std(nrm_f1[:, :, :3], axis=(0, 1))))
    assert nrm_std_near > 0.12, f"Expected faceted normal breakup on steep cliff, std={nrm_std_near:.4f}"
    # Verify unit normals
    nlen = np.linalg.norm(nrm_f1[:, :, :3], axis=2)
    assert np.max(np.abs(nlen - 1.0)) < 1e-3, "Sculpted cliff normals not unit length"
    # Verify crevice AO creates dark pockets (< 0.36) and ledges pick up green moss (g > r on moss ledges)
    assert float(np.min(alb_f1[:, :, 0])) < 0.36, "Expected crevice AO darkening in fissures"
    moss_pixels = np.sum(alb_f1[:, :, 1] > alb_f1[:, :, 0] + 0.01)
    assert moss_pixels > 10, f"Expected upward-ledge moss cushions in Fieldlands, found {moss_pixels} px"

    # 4. Coastlands steep cliff (area = 3) -> sculpted facets, zero heavy green moss or snow
    alb_coast, nrm_coast = run_cliff((0.92, 0.39, 0.0), area=3, dist=18.0)
    assert float(np.linalg.norm(np.std(nrm_coast[:, :, :3], axis=(0, 1)))) > 0.12, \
        "Coastlands cliff should still be sculpted"
    assert float(np.mean(alb_coast[:, :, 1] - alb_coast[:, :, 0])) < 0.005, "Coastlands got unwanted green moss"
    assert float(np.mean(alb_coast[:, :, :3])) < 0.55, "Coastlands got unwanted snow"

    # 5. Alabaster Icelands mountain face (area = 5) at 120 m -> alpine snow ledges & macro strata, attenuated micro variance
    alb_ice, nrm_ice = run_cliff((0.80, 0.60, 0.0), area=5, dist=120.0)
    assert float(np.max(alb_ice[:, :, :3])) > 0.55, "Expected alpine snow shelves on Icelands mountain face"
    # High-frequency pixel-to-pixel gradient must drop sharply at 120 m vs 18 m (zero shimmer!)
    grad_near = float(np.mean(np.abs(np.diff(nrm_f1[:, :, :3], axis=1))))
    grad_far = float(np.mean(np.abs(np.diff(nrm_ice[:, :, :3], axis=1))))
    assert grad_far < grad_near * 0.65, f"Distant mountain not shimmer-attenuated: far={grad_far:.4f} vs near={grad_near:.4f}"

    # 6. Verify rock.frag.glsl faceted shading produces crisp normal variation when enabled vs off
    rock_vert = """#version 430
    layout(location = 1) out vec4 v1;
    void main() {
        vec2 uv = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
        v1 = vec4(uv.x * 3.0 + 10.0, 1.2 + uv.y * 2.0, uv.y * 3.0 + 20.0, 0.25);
        gl_Position = vec4(uv * 2.0 - 1.0, 0.0, 1.0);
    }
    """
    rprog = ctx.program(vertex_shader=rock_vert, fragment_shader=expand_rock_frag(vulkan=False))
    rvao = ctx.vertex_array(rprog, [])
    rubo = ctx.buffer(reserve=32)
    rubo.bind_to_uniform_block(2)
    # Encoded oct normal for (0, 1, 0)
    ox, oy, oz = 127.0 / 255.0, 255.0 / 255.0, 254.0 / 255.0

    def decode_oct_img(enc):
        b = np.floor(enc * 255.0 + 0.5)
        ox12 = b[:, :, 0] * 16.0 + np.floor(b[:, :, 1] / 16.0)
        oy12 = np.mod(b[:, :, 1], 16.0) * 256.0 + b[:, :, 2]
        ox = np.clip((ox12 - 2047.0) / 2047.0, -1.0, 1.0)
        oy = np.clip((oy12 - 2047.0) / 2047.0, -1.0, 1.0)
        nz = 1.0 - np.abs(ox) - np.abs(oy)
        nx = np.where(nz < 0.0, (1.0 - np.abs(oy)) * np.where(ox < 0.0, -1.0, 1.0), ox)
        ny = np.where(nz < 0.0, (1.0 - np.abs(ox)) * np.where(oy < 0.0, -1.0, 1.0), oy)
        n = np.stack([nx, ny, nz], axis=-1)
        return n / np.maximum(np.linalg.norm(n, axis=-1, keepdims=True), 1e-6)

    ubo_vals[2] = 1.0           # Fieldlands
    ubo_vals[75 * 4 + 3] = 1.0  # variation.w = ground + sculpt ON
    grass_ubo.write(ubo_vals)
    rubo.write(array("f", [0.30, 0.30, 0.30, 1.0, ox, oy, oz, 0.90]))
    rvao.render(vertices=3)
    rock_alb_on = np.frombuffer(c0.read(), dtype=np.float32).reshape(32, 32, 4)
    rock_c2_on = np.frombuffer(c1.read(), dtype=np.float32).reshape(32, 32, 4)
    rock_nrm_on = decode_oct_img(rock_c2_on[:, :, :3])
    assert np.all(np.isfinite(rock_alb_on)) and np.all(np.isfinite(rock_nrm_on))
    spatial_on = float(np.linalg.norm(np.std(rock_nrm_on, axis=(0, 1))))
    assert spatial_on > 0.08, f"Expected faceted normal planes on boulder, spatial_std={spatial_on:.4f}"
    # Plain Fieldlands boulder red channel stays well inside neutral stone budget (0.38..0.55)
    mean_r = float(np.mean(rock_alb_on[:, :, 0]))
    assert 0.38 < mean_r < 0.55, f"Fieldlands boulder neutral stone drifted: mean_r={mean_r:.4f}"

    ubo_vals[75 * 4 + 3] = 0.75  # variation.w = ground ON, sculpt OFF
    grass_ubo.write(ubo_vals)
    rvao.render(vertices=3)
    rock_c2_off = np.frombuffer(c1.read(), dtype=np.float32).reshape(32, 32, 4)
    rock_nrm_off = decode_oct_img(rock_c2_off[:, :, :3])
    spatial_off = float(np.linalg.norm(np.std(rock_nrm_off, axis=(0, 1))))
    assert spatial_on > spatial_off + 0.08, \
        f"Faceted rock sculpting did not increase plane facet definition: on={spatial_on:.4f}, off={spatial_off:.4f}"

    # 7. Additional rock.frag.glsl archetypes with sculpt ON (variation.w = 1.0)
    ubo_vals[75 * 4 + 3] = 1.0
    # 7a. Mossy mound / two-layer cliff top in Fieldlands -> preserves green moss top
    ubo_vals[2] = 1.0
    grass_ubo.write(ubo_vals)
    rubo.write(array("f", [0.08, 0.28, 0.06, 1.0, ox, oy, oz, 0.92]))
    rvao.render(vertices=3)
    c1_moss = np.frombuffer(c0.read(), dtype=np.float32).reshape(32, 32, 4)[:, :, :3].mean(axis=(0, 1))
    assert c1_moss[1] > c1_moss[0] * 1.25, f"Mossy rock top not preserved: {c1_moss}"

    # 7b. Coastlands boulder -> clean stone palette, no heavy green moss
    ubo_vals[2] = 3.0
    grass_ubo.write(ubo_vals)
    rubo.write(array("f", [0.30, 0.30, 0.30, 1.0, ox, oy, oz, 0.90]))
    rvao.render(vertices=3)
    c1_coast = np.frombuffer(c0.read(), dtype=np.float32).reshape(32, 32, 4)[:, :, :3].mean(axis=(0, 1))
    assert c1_coast[1] - c1_coast[0] < 0.02, f"Coastlands boulder got unwanted green tint: {c1_coast}"

    # 7c. Snow-capped rock in Icelands -> bright snow cap preserved
    ubo_vals[2] = 5.0
    grass_ubo.write(ubo_vals)
    rubo.write(array("f", [0.75, 0.78, 0.80, 1.0, ox, oy, oz, 0.90]))
    rvao.render(vertices=3)
    c1_snow = np.frombuffer(c0.read(), dtype=np.float32).reshape(32, 32, 4)[:, :, :3].mean(axis=(0, 1))
    assert c1_snow.mean() > 0.70, f"Icelands snow cap too dark: {c1_snow}"

    # 7d. Glacial ice outcrop in Icelands -> glossy low roughness preserved
    rubo.write(array("f", [0.30, 0.55, 0.75, 1.0, ox, oy, oz, 0.22]))
    rvao.render(vertices=3)
    c2_ice = float(np.frombuffer(c1.read(), dtype=np.float32).reshape(32, 32, 4)[:, :, 3].mean())
    assert c2_ice < 0.45, f"Icelands ice outcrop roughness not glossy: {c2_ice}"

    print("[PASS] ModernGL GPU checks: sculptCliffFace (flat/toggle/Fieldlands/Coastlands/Icelands/120m) + 5 rock.frag cases passed")


def test_boulder_cvm_meshes_and_c_helpers():
    summary = []
    for idx in range(3):
        name = f"boulder_moss_{idx}"
        path = TREES_DIR / f"{name}.cvm"
        assert path.exists(), f"Missing generated mesh {path}"
        data = path.read_bytes()
        assert len(data) >= 16, f"{name}: truncated header"
        magic, levels, stride, flags = struct.unpack_from("<4s3I", data, 0)
        assert magic == b"CVM1", f"{name}: bad magic {magic!r}"
        assert levels == 4, f"{name}: expected 4 LODs, got {levels}"
        assert stride == 64, f"{name}: expected stride 64, got {stride}"
        assert flags == 0, f"{name}: expected flags 0, got {flags}"

        off = 16
        lod_tris = []
        min_x = min_y = min_z = 1e9
        max_x = max_y = max_z = -1e9
        for lod in range(levels):
            nv, i_wood, i_core, i_spray = struct.unpack_from("<4I", data, off)
            off += 16
            assert 0 < nv <= 65535, f"{name} LOD{lod}: bad vertex count {nv}"
            assert i_wood > 0 and i_wood % 3 == 0 and i_core == 0 and i_spray == 0, \
                f"{name} LOD{lod}: unexpected role counts ({i_wood}, {i_core}, {i_spray})"
            vbytes = nv * 64
            ibytes = i_wood * 2
            assert off + vbytes + ibytes <= len(data), f"{name} LOD{lod}: truncated payload"
            for vi in range(nv):
                v = struct.unpack_from("<16f", data, off + vi * 64)
                assert all(math.isfinite(x) and abs(x) < 65536.0 for x in v), f"{name} LOD{lod} v{vi}: non-finite"
                px, py, pz = v[0], v[1], v[2]
                u = v[6]
                kind = v[9]
                nx, ny, nz = v[10], v[11], v[12]
                role = v[15]
                assert role == 0.0, f"{name} LOD{lod} v{vi}: expected role 0, got {role}"
                assert kind == 7.0, f"{name} LOD{lod} v{vi}: expected kind 7 (rock), got {kind}"
                assert u > 25.0, f"{name} LOD{lod} v{vi}: expected u > 25 for Icelands snow lip, got {u}"
                nlen = math.sqrt(nx * nx + ny * ny + nz * nz)
                assert abs(nlen - 1.0) < 0.02, f"{name} LOD{lod} v{vi}: non-unit normal {nlen}"
                min_x, max_x = min(min_x, px), max(max_x, px)
                min_y, max_y = min(min_y, py), max(max_y, py)
                min_z, max_z = min(min_z, pz), max(max_z, pz)
            indices = struct.unpack_from(f"<{i_wood}H", data, off + vbytes)
            assert max(indices) < nv, f"{name} LOD{lod}: index out of bounds"
            lod_tris.append(i_wood // 3)
            off += vbytes + ibytes

        assert off == len(data), f"{name}: trailing bytes ({len(data) - off})"
        assert 80 <= lod_tris[0] <= 140, f"{name}: LOD0 tris {lod_tris[0]} outside 80-140 budget"
        assert lod_tris[0] > lod_tris[1] > lod_tris[2] > lod_tris[3] >= 12, \
            f"{name}: LOD tris not decreasing: {lod_tris}"
        assert min_y < -0.05, f"{name}: minY={min_y:.3f} not buried below ground"
        assert 0.15 <= max_y <= 0.35, f"{name}: maxY={max_y:.3f} outside walk-through height"
        assert max(abs(min_x), abs(max_x), abs(min_z), abs(max_z)) < 0.75, f"{name}: footprint too wide"
        summary.append(f"{name} tris={lod_tris} y=[{min_y:.3f},{max_y:.3f}] ({len(data)} B)")

    # Compile and run standalone C test against remaster_mesh.c & remaster_ground.c
    cc_candidates = [
        os.environ.get("CC"),
        shutil.which("clang"),
        r"C:\msys64\ucrt64\bin\clang.exe",
        r"C:\Program Files\LLVM\bin\clang.exe",
    ]
    cc = next((c for c in cc_candidates if c and (Path(c).exists() or shutil.which(c))), None)
    if not cc:
        raise RuntimeError("Clang not found for C unit tests")

    harness = r"""
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "remaster_ground.h"
#include "remaster_mesh.h"

bool remaster_cliff_sculpt_enabled(void);
float remaster_ground_shader_flag(bool ground_enabled);
const char *remaster_boulder_moss_model(int variant);
bool remaster_boulder_moss_name(const char *name);

bool rt_resource(const char *rel, const char *dev_rel, char *out, size_t cap) {
    (void)rel; (void)dev_rel; (void)out; (void)cap;
    return false;
}

static void check_mesh_file(const char *path) {
    FILE *f = fopen(path, "rb");
    assert(f != NULL);
    assert(fseek(f, 0, SEEK_END) == 0);
    long sz = ftell(f);
    assert(sz > 16);
    rewind(f);
    void *buf = malloc((size_t)sz);
    assert(buf != NULL);
    assert(fread(buf, 1, (size_t)sz, f) == (size_t)sz);
    fclose(f);
    RemasterMesh m;
    assert(remaster_mesh_read(&m, buf, (size_t)sz));
    assert(m.count == 4);
    assert(m.lod[0].wood >= 80 * 3 && m.lod[0].wood <= 140 * 3);
    free(buf);
}

int main(int argc, char **argv) {
    assert(argc == 4);
    for (int i = 1; i < 4; i++) check_mesh_file(argv[i]);

    // Default toggle (unset -> enabled)
    assert(remaster_cliff_sculpt_enabled());
    assert(remaster_ground_shader_flag(false) == 0.0f);
    assert(remaster_ground_shader_flag(true) == 1.0f);

    // Boulder model helpers
    assert(strcmp(remaster_boulder_moss_model(0), "boulder_moss_0") == 0);
    assert(strcmp(remaster_boulder_moss_model(1), "boulder_moss_1") == 0);
    assert(strcmp(remaster_boulder_moss_model(2), "boulder_moss_2") == 0);
    assert(remaster_boulder_moss_model(-1) == NULL);
    assert(remaster_boulder_moss_model(3) == NULL);
    assert(remaster_boulder_moss_name("boulder_moss_0"));
    assert(remaster_boulder_moss_name("boulder_moss_2"));
    assert(!remaster_boulder_moss_name("rock_flat_0"));
    assert(!remaster_boulder_moss_name(NULL));

    printf("C mesh + cliff toggle checks passed\n");
    return 0;
}
"""
    with tempfile.TemporaryDirectory(prefix="ceus_cliff_c_") as tmp:
        td = Path(tmp)
        test_c = td / "test_cliff.c"
        test_c.write_text(harness, encoding="utf-8")
        exe = td / ("test_cliff.exe" if os.name == "nt" else "test_cliff")
        cmd = [
            cc, "-std=c11", "-Wall", "-Wextra",
            f"-I{ROOT / 'runtime' / 'remaster'}",
            f"-I{ROOT / 'runtime'}",
            str(ROOT / "runtime" / "remaster" / "remaster_ground.c"),
            str(ROOT / "runtime" / "remaster" / "remaster_mesh.c"),
            str(test_c),
            "-o", str(exe),
        ]
        cc_env = os.environ.copy()
        cc_dir = str(Path(cc).parent)
        if cc_dir and Path(cc_dir).is_dir():
            cc_env["PATH"] = cc_dir + os.pathsep + cc_env.get("PATH", "")
        res = subprocess.run(cmd, env=cc_env, capture_output=True, text=True)
        if res.returncode != 0:
            raise RuntimeError(f"C compile failed:\n{res.stdout}\n{res.stderr}")

        args = [str(exe)] + [str(TREES_DIR / f"boulder_moss_{i}.cvm") for i in range(3)]
        run_env = cc_env.copy()
        run_env.pop("CEUS_CLIFF_SCULPT", None)
        r = subprocess.run(args, env=run_env, capture_output=True, text=True)
        if r.returncode != 0:
            raise RuntimeError(f"C test failed:\n{r.stdout}\n{r.stderr}")

        # Verify CEUS_CLIFF_SCULPT=0 disables cliff sculpting cleanly
        off_c = td / "test_off.c"
        off_c.write_text(
            '#include <assert.h>\n#include <stdbool.h>\n'
            'bool remaster_cliff_sculpt_enabled(void);\n'
            'float remaster_ground_shader_flag(bool ground_enabled);\n'
            'bool rt_resource(const char *a, const char *b, char *c, size_t d){(void)a;(void)b;(void)c;(void)d;return false;}\n'
            'int main(void){assert(!remaster_cliff_sculpt_enabled());assert(remaster_ground_shader_flag(true)==0.75f);return 0;}\n',
            encoding="utf-8",
        )
        off_exe = td / ("test_off.exe" if os.name == "nt" else "test_off")
        r2 = subprocess.run(
            [cc, "-std=c11", "-Wall", "-Wextra",
             f"-I{ROOT / 'runtime' / 'remaster'}", f"-I{ROOT / 'runtime'}",
             str(ROOT / "runtime" / "remaster" / "remaster_ground.c"), str(off_c),
             "-o", str(off_exe)],
            env=cc_env, capture_output=True, text=True,
        )
        assert r2.returncode == 0, f"test_off compile failed:\n{r2.stderr}"
        off_env = cc_env.copy()
        off_env["CEUS_CLIFF_SCULPT"] = "0"
        r3 = subprocess.run([str(off_exe)], env=off_env, capture_output=True, text=True)
        assert r3.returncode == 0, f"CEUS_CLIFF_SCULPT=0 test failed:\n{r3.stderr}"

    print("[PASS] CVM1 boulder meshes & C unit tests:\n  " + "\n  ".join(summary))


def test_debris_inc_wiring():
    src = DEBRIS_INC.read_text(encoding="utf-8")
    assert "DEBRIS_TYPES = 15" in src, "debris.inc missing DEBRIS_TYPES = 15"
    for i in range(3):
        assert f'"boulder_moss_{i}"' in src, f"debris.inc missing boulder_moss_{i}"
    assert "remaster_cliff_sculpt_enabled" in src, "debris.inc missing remaster_cliff_sculpt_enabled"
    print("[PASS] debris.inc: boulder_moss_{0,1,2} wired cleanly (DEBRIS_TYPES=15)")


def main():
    test_glslang_zero_warnings()
    test_gpu_cliff_and_boulder_math()
    test_boulder_cvm_meshes_and_c_helpers()
    test_debris_inc_wiring()
    print("ALL CLIFF SCULPT & FACETED BOULDER CHECKS PASSED!")


if __name__ == "__main__":
    main()
