"""Verify riverbed pebbles, refracted caustics, silhouette guards, and SPIR-V compilation."""
from array import array
import math
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile

import moderngl

ROOT = Path(__file__).resolve().parents[1]
WATER_VARIANTS = [48, 112, 118, 120, 124, 230, 248, 254, 308, 316, 382]


def find_glslang() -> str:
    env_val = os.environ.get("GLSLANG")
    if env_val and Path(env_val).is_file():
        return env_val
    sdk_default = Path(r"C:\VulkanSDK\1.4.363.0\Bin\glslangValidator.exe")
    if sdk_default.is_file():
        return str(sdk_default)
    found = shutil.which("glslangValidator")
    if found:
        return found
    raise RuntimeError("glslangValidator not found")


def expand_water(variant: int, defines: list[str]) -> str:
    shaders = ROOT / "runtime/remaster/shaders"
    common = (shaders / "common.glsl").read_text(encoding="utf8")
    water = (shaders / "water.frag.glsl").read_text(encoding="utf8")
    assert water.startswith("#version "), "water.frag.glsl must start with #version"
    head, body = water.split("\n", 1)
    prefix = f"#define REMASTER_VARIANT {variant}\n" + "".join(f"#define {d}\n" for d in defines)
    body = body.replace('#include "common.glsl"', common)
    return f"{head}\n{prefix}{body}"


def test_spirv_variants() -> None:
    glslang = find_glslang()
    configs = [
        ("full", []),
        ("fast", ["WATER_FAST"]),
        ("no_pebbles", ["WATER_NO_PEBBLES"]),
        ("still_full", ["REMASTER_STILL 1"]),
        ("still_fast", ["REMASTER_STILL 1", "WATER_FAST"]),
    ]
    compiled = 0
    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        for variant in WATER_VARIANTS:
            for tag, defines in configs:
                src = expand_water(variant, defines)
                src_path = folder / f"water_{variant}_{tag}.frag"
                spv_path = folder / f"water_{variant}_{tag}.spv"
                src_path.write_text(src, encoding="utf8")
                res = subprocess.run(
                    [glslang, "-V", "--target-env", "vulkan1.3", "-S", "frag", "-o", str(spv_path), str(src_path)],
                    capture_output=True,
                    text=True,
                    timeout=30,
                )
                if res.returncode != 0:
                    raise AssertionError(f"SPIR-V compile failed for variant {variant} ({tag}):\n{res.stdout}\n{res.stderr}")
                compiled += 1
    print(f"SPIR-V validation passed for all {compiled} water.frag.glsl variant combinations")


def common_glsl_for_gl() -> str:
    common = (ROOT / "runtime/remaster/shaders/common.glsl").read_text(encoding="utf8")
    # Standalone OpenGL compute shader uses binding without Vulkan set qualifier.
    return common.replace("layout(std140, set = 1, binding = 24)", "layout(std140, binding = 1)")


def test_gpu_guards_and_pebbles() -> None:
    ctx = moderngl.create_standalone_context(require=430)
    common = common_glsl_for_gl()

    # 1. Guard & fade matrix for pebbleWeight().
    # Columns: depth, pigment, steep, gap, signedBody, px, eyeY, fog, waterAlpha
    guard_cases = [
        # (label, params, expected_mode: 'zero' | 'high' | 'mid')
        ("depth<=0", (0.0, 0.0, 0.0, 1.0, 5.0, 0.01, 0.5, 0.0, 0.35), "zero"),
        ("depth_neg", (-0.1, 0.0, 0.0, 1.0, 5.0, 0.01, 0.5, 0.0, 0.35), "zero"),
        ("depth_edge_lo", (0.02, 0.02, 0.0, 1.0, 5.0, 0.01, 0.5, 0.0, 0.35), "zero"),
        ("depth_deep_2.2", (2.2, 2.2, 0.0, 5.0, 5.0, 0.01, 0.5, 0.0, 0.5), "zero"),
        ("depth_deep_5.0", (5.0, 5.0, 0.0, 10.0, 5.0, 0.01, 0.5, 0.0, 0.8), "zero"),
        ("steep_wall", (0.45, 0.45, 0.65, 1.0, 5.0, 0.01, 0.5, 0.0, 0.35), "zero"),
        ("steep_cliff", (0.45, 0.45, 1.0, 1.0, 5.0, 0.01, 0.5, 0.0, 0.35), "zero"),
        ("pier_object", (0.35, 0.72, 0.05, 1.0, 5.0, 0.01, 0.5, 0.0, 0.35), "zero"),
        ("ledge_drop", (0.95, 0.25, 0.05, 1.0, 5.0, 0.01, 0.5, 0.0, 0.35), "zero"),
        ("body_inside", (0.45, 0.45, 0.0, 1.0, -0.25, 0.01, 0.5, 0.0, 0.35), "zero"),
        ("body_edge", (0.45, 0.45, 0.0, 1.0, 0.04, 0.01, 0.5, 0.0, 0.35), "zero"),
        ("silhouette_gap", (0.45, 0.45, 0.0, 1e6, 5.0, 0.01, 0.5, 0.0, 0.35), "zero"),
        ("distant_px_0.14", (0.45, 0.45, 0.0, 1.0, 5.0, 0.14, 0.5, 0.0, 0.35), "zero"),
        ("distant_px_0.40", (0.45, 0.45, 0.0, 1.0, 5.0, 0.40, 0.5, 0.0, 0.35), "zero"),
        ("grazing_angle", (0.45, 0.45, 0.0, 1.0, 5.0, 0.01, 0.03, 0.0, 0.35), "zero"),
        ("full_fog", (0.45, 0.45, 0.0, 1.0, 5.0, 0.01, 0.5, 1.0, 0.35), "zero"),
        ("opaque_foam", (0.45, 0.45, 0.0, 1.0, 5.0, 0.01, 0.5, 0.0, 0.999), "zero"),
        ("shallow_clear", (0.45, 0.45, 0.05, 1.5, 5.0, 0.012, 0.5, 0.0, 0.35), "high"),
        ("shallow_mid", (0.85, 0.85, 0.10, 2.5, 5.0, 0.02, 0.4, 0.0, 0.45), "high"),
        ("fade_shallow", (0.09, 0.09, 0.0, 0.6, 5.0, 0.01, 0.5, 0.0, 0.30), "mid"),
        ("fade_deep", (1.65, 1.65, 0.0, 4.0, 5.0, 0.01, 0.5, 0.0, 0.55), "mid"),
        ("fade_px", (0.45, 0.45, 0.0, 1.5, 5.0, 0.09, 0.5, 0.0, 0.35), "mid"),
    ]

    packed_cases = array("f")
    for _, params, _ in guard_cases:
        packed_cases.extend(params)
        packed_cases.extend((0.0, 0.0, 0.0))  # pad to 12 floats (3 vec4s)

    guard_cs = ctx.compute_shader(
        "#version 430\nlayout(local_size_x=1) in;\n"
        + common
        + """
        layout(std430, binding = 0) readonly buffer Cases { vec4 c[]; };
        layout(std430, binding = 2) writeonly buffer Out { float w[]; };
        void main() {
            uint i = gl_GlobalInvocationID.x;
            vec4 a = c[3u * i + 0u];
            vec4 b = c[3u * i + 1u];
            vec4 d = c[3u * i + 2u];
            w[i] = pebbleWeight(a.x, a.y, a.z, a.w, b.x, b.y, b.z, b.w, d.x);
        }
        """
    )
    in_buf = ctx.buffer(packed_cases.tobytes())
    out_buf = ctx.buffer(reserve=len(guard_cases) * 4)
    in_buf.bind_to_storage_buffer(0)
    out_buf.bind_to_storage_buffer(2)
    guard_cs.run(len(guard_cases))
    ctx.memory_barrier()
    weights = array("f", out_buf.read())
    for (label, _, mode), val in zip(guard_cases, weights):
        assert math.isfinite(val), f"{label}: non-finite weight {val}"
        if mode == "zero":
            assert val == 0.0, f"{label}: expected 0.0, got {val}"
        elif mode == "high":
            assert val > 0.9, f"{label}: expected >0.9, got {val}"
        elif mode == "mid":
            assert 0.05 < val < 0.95, f"{label}: expected mid fade (0.05..0.95), got {val}"
    print(f"Guard matrix passed {len(guard_cases)} silhouette/depth/px/body/steep checks")

    # 2. 2-layer riverbed pebbles & biome mineral palettes across negative & positive coords.
    bed_cs = ctx.compute_shader(
        "#version 430\nlayout(local_size_x=8, local_size_y=8) in;\n"
        + common
        + """
        layout(std430, binding = 0) writeonly buffer Out { vec4 data[]; };
        uniform int uArea;
        uniform float uPx;
        uniform float uOcean;
        void main() {
            uvec2 g = gl_GlobalInvocationID.xy;
            if (g.x >= 32u || g.y >= 32u) return;
            vec2 bedXZ = (vec2(g) - 16.0) * 0.13 + vec2(-0.37, 0.51);
            PebbleBed pb = riverbedPebbles(bedXZ, uArea, uPx, uOcean);
            uint idx = (g.y * 32u + g.x) * 2u;
            data[idx + 0u] = vec4(pb.albedo, pb.ao);
            data[idx + 1u] = vec4(pb.normal, pb.height);
        }
        """
    )
    bed_buf = ctx.buffer(reserve=32 * 32 * 2 * 16)
    bed_buf.bind_to_storage_buffer(0)

    biome_means: dict[int, tuple[float, float, float]] = {}
    for area in (1, 2, 3, 4, 5):
        bed_cs["uArea"].value = area
        bed_cs["uPx"].value = 0.01
        bed_cs["uOcean"].value = 0.0
        bed_cs.run(4, 4)
        ctx.memory_barrier()
        raw = array("f", bed_buf.read())
        n_px = 32 * 32
        r_sum = g_sum = b_sum = 0.0
        min_ao, max_ao = 10.0, -10.0
        min_h, max_h = 10.0, -10.0
        max_tilt = 0.0
        for i in range(n_px):
            r, g, b, ao = raw[8 * i : 8 * i + 4]
            nx, ny, nz, h = raw[8 * i + 4 : 8 * i + 8]
            for v in (r, g, b, ao, nx, ny, nz, h):
                assert math.isfinite(v), f"Area {area}: non-finite output"
            nlen = math.sqrt(nx * nx + ny * ny + nz * nz)
            assert abs(nlen - 1.0) < 1e-3 and ny > 0.45, f"Area {area}: bad normal {(nx, ny, nz)}"
            assert 0.24 <= ao <= 1.001, f"Area {area}: AO out of bounds {ao}"
            assert 0.0 <= h <= 1.001, f"Area {area}: height out of bounds {h}"
            r_sum += r
            g_sum += g
            b_sum += b
            min_ao = min(min_ao, ao)
            max_ao = max(max_ao, ao)
            min_h = min(min_h, h)
            max_h = max(max_h, h)
            max_tilt = max(max_tilt, math.hypot(nx, nz))
        assert min_h < 0.08 and max_h > 0.85, f"Area {area}: expected both crevices and domes ({min_h}, {max_h})"
        assert min_ao < 0.62 and max_ao > 0.90, f"Area {area}: expected crevice AO contrast ({min_ao}, {max_ao})"
        assert max_tilt > 0.20, f"Area {area}: expected curved pebble dome normals ({max_tilt})"
        biome_means[area] = (r_sum / n_px, g_sum / n_px, b_sum / n_px)

    # Verify biome palette differentiation matches design targets.
    assert biome_means[3][0] > biome_means[1][0] and biome_means[3][1] > biome_means[1][1], "Coastlands should be brighter sand/pebbles"
    assert biome_means[4][0] > biome_means[4][2], "Highlands canyon stones should lean warm ochre"
    assert biome_means[5][2] > biome_means[5][0], "Icelands alpine stones should lean cool blue-slate"
    assert biome_means[2][1] > biome_means[2][2], "Mirelands cobbles should lean mossy warm olive"
    print("2-layer pebble domes, crevice AO, normals, and all 5 biome palettes passed")

    # 3. Caustics determinism at t = 0 (CEUS_REMASTER_STILL=1) & animation at t > 0.
    caustic_cs = ctx.compute_shader(
        "#version 430\nlayout(local_size_x=16, local_size_y=16) in;\n"
        + common
        + """
        layout(std430, binding = 0) writeonly buffer Out { float vals[]; };
        uniform float uTime;
        void main() {
            uvec2 g = gl_GlobalInvocationID.xy;
            if (g.x >= 32u || g.y >= 32u) return;
            vec2 p = vec2(g) * 0.17 - vec2(2.4, 1.8);
            vals[g.y * 32u + g.x] = riverCaustics(p, uTime, 5.4);
        }
        """
    )
    c_buf = ctx.buffer(reserve=32 * 32 * 4)
    c_buf.bind_to_storage_buffer(0)

    def eval_caustics(t_val: float) -> list[float]:
        caustic_cs["uTime"].value = t_val
        caustic_cs.run(2, 2)
        ctx.memory_barrier()
        return list(array("f", c_buf.read()))

    c0_a = eval_caustics(0.0)
    c0_b = eval_caustics(0.0)
    c1 = eval_caustics(3.5)
    assert c0_a == c0_b, "riverCaustics at t=0 must be bit-for-bit deterministic"
    assert all(math.isfinite(v) and v >= 0.0 for v in c0_a), "riverCaustics must be finite and non-negative"
    assert max(c0_a) > 0.45 and min(c0_a) < 0.05, f"riverCaustics contrast too low ({min(c0_a)}..{max(c0_a)})"
    max_diff = max(abs(a - b) for a, b in zip(c0_a, c1))
    assert max_diff > 0.25, f"riverCaustics should animate when t > 0 (max_diff={max_diff})"
    print(f"Refracted caustics determinism & animation passed (range {min(c0_a):.3f}..{max(c0_a):.3f}, motion diff {max_diff:.3f})")

    # 4. Kill switch bit 0 (layers=254 vs 255) and shallow water clarity preservation.
    clarity_cs = ctx.compute_shader(
        "#version 430\nlayout(local_size_x=1) in;\n"
        + common
        + """
        layout(std430, binding = 0) writeonly buffer Out { vec4 rgba[]; };
        void main() {
            Water w;
            w.shallow = vec3(0.032, 0.707, 0.543);
            w.deep = vec3(0.004, 0.076, 0.228);
            w.foam = vec3(0.95, 1.0, 0.99);
            w.sun = vec3(1.0, 0.96, 0.88);
            w.ambient = vec3(0.35, 0.45, 0.55);
            w.sunDir = normalize(vec3(0.4, 0.75, 0.5));
            w.halfDepth = 1.05;
            w.shoreAlpha = 0.30;
            w.deepAlpha = 0.98;
            w.foamWidth = 0.09;
            w.shimmer = 1.0;
            w.reflection = 0.89;
            w.flow = vec2(0.0);
            // 0: shallow mid-angle, 1: deep mid-angle, 2: shallow grazing angle
            vec3 midEye = normalize(vec3(0.7, 0.42, 0.58));
            vec3 lowEye = normalize(vec3(0.98, 0.06, 0.19));
            rgba[0] = paintWater(w, vec2(4.0, 3.0), midEye, 0.35, 2.0, 10.0, vec3(0.0), vec3(0.4, 0.55, 0.7), 0.0, 0.01, 1.0, 0.0);
            rgba[1] = paintWater(w, vec2(4.0, 3.0), midEye, 2.00, 8.0, 10.0, vec3(0.0), vec3(0.4, 0.55, 0.7), 0.0, 0.01, 1.0, 0.0);
            rgba[2] = paintWater(w, vec2(4.0, 3.0), lowEye, 0.35, 2.0, 10.0, vec3(0.0), vec3(0.4, 0.55, 0.7), 0.0, 0.01, 1.0, 0.0);
        }
        """
    )

    def run_clarity(layers_mask: int) -> list[tuple[float, float, float, float]]:
        # RemasterFrame = 26 vec4s (416 bytes); look2 is the 26th vec4 (index 25).
        floats = [0.0] * (26 * 4)
        # look2: patch_size=5.6, bed_pattern_size=5.4, debug=0, layers=layers_mask
        floats[25 * 4 + 0] = 5.6
        floats[25 * 4 + 1] = 5.4
        floats[25 * 4 + 2] = 0.0
        floats[25 * 4 + 3] = float(layers_mask)
        ubo = ctx.buffer(struct.pack(f"{len(floats)}f", *floats))
        out = ctx.buffer(reserve=3 * 16)
        ubo.bind_to_uniform_block(1)
        out.bind_to_storage_buffer(0)
        clarity_cs.run(1)
        ctx.memory_barrier()
        vals = array("f", out.read())
        return [tuple(vals[4 * i : 4 * i + 4]) for i in range(3)]

    on_254 = run_clarity(254)
    off_255 = run_clarity(255)
    # Shallow mid-angle is clearer with pebbles on (254) than off (255).
    assert on_254[0][3] < off_255[0][3] - 0.08, f"Expected shallow clarity lift: 254={on_254[0][3]:.3f} vs 255={off_255[0][3]:.3f}"
    # Deep water and grazing reflections are preserved identically.
    assert abs(on_254[1][3] - off_255[1][3]) < 1e-5, f"Deep water opacity must stay unchanged: {on_254[1][3]} vs {off_255[1][3]}"
    assert abs(on_254[2][3] - off_255[2][3]) < 1e-5, f"Grazing reflection opacity must stay unchanged: {on_254[2][3]} vs {off_255[2][3]}"
    print(
        f"Layer kill switch & shallow clarity passed "
        f"(shallow alpha 254={on_254[0][3]:.3f} vs 255={off_255[0][3]:.3f}, "
        f"deep={on_254[1][3]:.3f}, grazing={on_254[2][3]:.3f})"
    )


def main() -> None:
    test_spirv_variants()
    test_gpu_guards_and_pebbles()


if __name__ == "__main__":
    main()
