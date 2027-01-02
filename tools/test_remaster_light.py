"""Compile-check light_*.glsl shaders and verify light.inc sun-shafts math, curves, and zero-off guarantees."""
import json
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]

C_LIGHT_TEST = r"""
#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hle/light_values.h"
#include "remaster/remaster.h"

// Minimal Vulkan / exec.c stubs so we can #include "nvn/vulkan/light.inc" verbatim and syntax + unit test it.
typedef void *VkCommandBuffer;
typedef void *VkImageView;
typedef int VkFormat;
typedef int VkImageAspectFlags;
#define VK_FORMAT_R16G16B16A16_SFLOAT 97
#define VK_IMAGE_ASPECT_COLOR_BIT 1
#define LOG(...) ((void)0)

typedef struct {
    void *image;
    uint32_t width, height;
    bool scalable;
    uint32_t layers;
} TexBackend;

typedef struct {
    TexBackend *backend;
    uint32_t format, width, height;
} NvnTexture;

typedef struct {
    NvnTexture *tex;
    int view;
    bool has_view;
} NvnTexEntry;

typedef struct { int type; } ShaderTex;
typedef struct { int ntex; ShaderTex tex[8]; } ShaderInfo;
typedef struct { ShaderInfo *fi; } Prog;
typedef struct { uint64_t addr; size_t size; } Range;

static struct {
    struct { int ncolor; NvnTexture *color[8]; } rt;
    Range ubuf[2][4];
    float viewport[1][4];
} st;

static uint64_t g_cur_fs_hash;
static const float *post_pc_big;
static uint32_t post_area_w, post_area_h;

static NvnTexEntry *shader_tex_entry(ShaderInfo *si, int i) { (void)si; (void)i; return NULL; }
static bool renderer_format_is_depth(uint32_t f) { (void)f; return false; }
static VkImageView vk_view(NvnTexture *t, void *v, bool h, bool s, int ty) {
    (void)t; (void)v; (void)h; (void)s; (void)ty; return NULL;
}
static void renderer_texture_fraction(NvnTexture *t, float *x, float *y) { (void)t; *x = 1.0f; *y = 1.0f; }
static VkCommandBuffer vk_cmd(void) { return NULL; }
static VkImageView post_view(TexBackend *b) { (void)b; return NULL; }
static TexBackend *post_image_f(int i, uint32_t w, uint32_t h, VkFormat f) {
    (void)i; (void)w; (void)h; (void)f; return NULL;
}
static void post_pass(VkCommandBuffer cb, const char *fs, const VkImageView *srcs, int n,
                      TexBackend *dst, const float pc[8], bool clear) {
    (void)cb; (void)fs; (void)srcs; (void)n; (void)dst; (void)pc; (void)clear;
    (void)post_pc_big; (void)post_area_w; (void)post_area_h;
}
static void gp_mark(VkCommandBuffer cb, const char *name) { (void)cb; (void)name; }
static bool water_copy(TexBackend *d, TexBackend *s, VkImageAspectFlags a) { (void)d; (void)s; (void)a; return false; }

bool rt_resource(const char *a, const char *b, char *out, size_t n) { (void)a; (void)b; (void)out; (void)n; return false; }
bool settings_remaster_water(void) { return false; }
bool settings_remaster_grass(void) { return false; }
bool settings_remaster_grass_universal(void) { return false; }
bool settings_remaster_trees(void) { return false; }
bool settings_remaster_flowers(void) { return false; }
bool settings_remaster_ground(void) { return false; }
int settings_remaster_particles(void) { return 0; }
static int light_reads;  // (times a switch was read)
bool settings_remaster_light(void) { light_reads++; return true; }
bool settings_remaster_sun_shafts(void) { return false; }
int settings_water_vibrance(void) { return 100; }
bool remaster_scene_open(void) { return true; }
void light_values_get(LightValues *out) { memset(out, 0, sizeof *out); }

#include "nvn/vulkan/light.inc"

static void set_env(const char *k, const char *v) {
#ifdef _WIN32
    _putenv_s(k, v ? v : "");
#else
    if (v) setenv(k, v, 1);
    else unsetenv(k);
#endif
}

// Build clip-to-world matrix M matching light_common.glsl world(uv, depth) for a camera at `eye` looking along -Z.
// Camera basis: right = +X, up = +Y, forward = -Z. Perspective with fov_y=60 deg, aspect=16/9, near=0.5, far=5000.
static void make_inv_vp(float m[16], const float eye[3], bool reverse_z, const float part[2]) {
    float aspect = 16.0f / 9.0f;
    float tan_half = tanf(30.0f * 3.14159265f / 180.0f);
    float zn = 0.5f, zf = 5000.0f;
    // View-projection VP maps world (x, y, z, 1) -> clip (nx*w, ny*w, d*w, w) where w = -(z - eye.z).
    // Let (dx, dy, dz) = p - eye, depth_z = -dz.
    // nx = dx / (depth_z * aspect * tan_half)
    // ny = dy / (depth_z * tan_half)
    // standard-Z: d = (zf / (zf - zn)) * (1 - zn / depth_z)
    // reverse-Z:  d = (zn / (zf - zn)) * (zf / depth_z - 1)
    // Invert analytically:
    // depth_z = A / (B + C * d) -> homogeneous: p_w = (nx * aspect * tan_half * A, ny * tan_half * A, -A, B + C * d) + eye * (B + C * d)
    float A, B, C;
    if (!reverse_z) {
        // d = zf/(zf-zn) - (zf*zn/(zf-zn)) / depth_z  =>  depth_z = (zf*zn) / (zf - (zf-zn)*d)
        A = zf * zn;
        B = zf;
        C = -(zf - zn);
    } else {
        // d = (zf*zn/(zf-zn)) / depth_z - zn/(zf-zn)  =>  depth_z = (zf*zn) / (zn + (zf-zn)*d)
        A = zf * zn;
        B = zn;
        C = (zf - zn);
    }
    // Columns m0, m1, m2, m3 for full image (part = 1, 1):
    // m0 (nx)
    m[0] = aspect * tan_half * A; m[1] = 0; m[2] = 0; m[3] = 0;
    // m1 (ny)
    m[4] = 0; m[5] = tan_half * A; m[6] = 0; m[7] = 0;
    // m2 (d)
    m[8] = eye[0] * C; m[9] = eye[1] * C; m[10] = eye[2] * C; m[11] = C;
    // m3 (1)
    m[12] = eye[0] * B; m[13] = eye[1] * B; m[14] = eye[2] * B - A; m[15] = B;

    // Apply the exact same part[] adjustment as light_note()!
    for (int k = 0; k < 2; k++) {
        float by = 1.0f / part[k];
        for (int i = 0; i < 4; i++) {
            m[12 + i] += (k ? 1.0f - by : by - 1.0f) * m[4 * k + i];
            m[4 * k + i] *= by;
        }
    }
}

static void test_projection(void) {
    float eye[3] = {10.0f, 25.0f, -40.0f};
    for (int rev = 0; rev <= 1; rev++) {
        for (int hh = 0; hh <= 1; hh++) {
            float part[2] = {hh ? (2.0f / 3.0f) : 1.0f, hh ? (2.0f / 3.0f) : 1.0f};
            float m[16];
            make_inv_vp(m, eye, rev != 0, part);

            // 1. Sun dead ahead (-Z): should project to center of active region (0.5*part.x, 0.5*part.y).
            float sun_center[3] = {0.0f, 0.0f, -1.0f};
            float uv[2] = {0}, fwd = 0;
            assert(light_project_sun(m, eye, sun_center, part, uv, &fwd));
            assert(fabsf(fwd - 1.0f) < 1e-4f);
            assert(fabsf(uv[0] - 0.5f * part[0]) < 1e-3f);
            assert(fabsf(uv[1] - 0.5f * part[1]) < 1e-3f);

            // 2. Sun upper-right (+X, +Y, -Z): uv.x > center, uv.y < center.
            float sun_ur[3] = {0.3f, 0.25f, -0.92f};
            float l = sqrtf(sun_ur[0]*sun_ur[0] + sun_ur[1]*sun_ur[1] + sun_ur[2]*sun_ur[2]);
            sun_ur[0] /= l; sun_ur[1] /= l; sun_ur[2] /= l;
            assert(light_project_sun(m, eye, sun_ur, part, uv, &fwd));
            assert(fwd > 0.8f);
            assert(uv[0] > 0.5f * part[0] && uv[0] < part[0]);
            assert(uv[1] < 0.5f * part[1] && uv[1] > 0.0f);

            // 3. Sun behind camera (+Z): must return false (no shafts).
            float sun_back[3] = {0.0f, 0.3f, 0.95f};
            assert(!light_project_sun(m, eye, sun_back, part, uv, &fwd));
            assert(fwd <= 0.05f);
        }
    }
}

static void test_time_of_day_envelope(void) {
    LightValues v = {0};

    // Morning (low elevation, moderate dusk warmth): strong
    v.dusk = 0.6f; v.rain = 0.0f;
    float morning = light_shafts_envelope(&v, 1.0f, 0.22f, 0.9f, 1.0f);
    assert(morning > 0.85f && morning <= 1.0f);

    // Dusk (low golden sun): strongest
    v.dusk = 0.95f; v.rain = 0.0f;
    float dusk = light_shafts_envelope(&v, 1.0f, 0.18f, 0.9f, 1.0f);
    assert(dusk > 0.95f && dusk <= 1.0f);

    // Noon (high sun, dusk=0): soft and subtle (~0.28)
    v.dusk = 0.0f; v.rain = 0.0f;
    float noon = light_shafts_envelope(&v, 1.0f, 0.85f, 0.9f, 1.0f);
    assert(noon > 0.20f && noon < 0.35f);
    assert(dusk > noon * 2.5f);
    assert(morning > noon * 2.5f);

    // Night or indoors/caves (day_look == 0): exact zero
    assert(light_shafts_envelope(&v, 0.0f, 0.25f, 0.9f, 1.0f) == 0.0f);

    // Sun at/below horizon (sun_y <= 0.02): exact zero
    assert(light_shafts_envelope(&v, 1.0f, 0.01f, 0.9f, 1.0f) == 0.0f);
    assert(light_shafts_envelope(&v, 1.0f, -0.2f, 0.9f, 1.0f) == 0.0f);

    // Looking away from sun (fwd_dot <= 0.05): exact zero
    assert(light_shafts_envelope(&v, 1.0f, 0.25f, 0.0f, 1.0f) == 0.0f);
    assert(light_shafts_envelope(&v, 1.0f, 0.25f, -0.5f, 1.0f) == 0.0f);

    // Heavy rain attenuates strongly
    v.dusk = 0.8f; v.rain = 1.0f;
    float rainy = light_shafts_envelope(&v, 1.0f, 0.25f, 0.9f, 1.0f);
    assert(rainy > 0.0f && rainy < 0.20f);

    // Off (user_strength == 0): exact zero
    v.rain = 0.0f;
    assert(light_shafts_envelope(&v, 1.0f, 0.25f, 0.9f, 0.0f) == 0.0f);

    // Strength packing into pc[27] preserves integer debug view 0..7 and exact 0 when off
    for (int dbg = 0; dbg <= 7; dbg++) {
        float packed_off = (float)dbg + fminf(0.0f * 0.45f, 0.999f);
        assert((int)floorf(packed_off) == dbg);
        assert(packed_off - floorf(packed_off) == 0.0f);

        float packed_hi = (float)dbg + fminf(2.0f * 0.45f, 0.999f);
        assert((int)floorf(packed_hi) == dbg);
        assert(fabsf(((packed_hi - floorf(packed_hi)) / 0.45f) - 2.0f) < 1e-4f);
    }
}

static void test_env_switches(void) {
    set_env("CEUS_SUN_SHAFTS", NULL);
    set_env("CEUS_SUN_SHAFTS_STRENGTH", NULL);
    assert(!remaster_on("sun_shafts"));
    assert(remaster_sun_shafts_strength() == 0.0f);

    set_env("CEUS_SUN_SHAFTS", "1");
    assert(remaster_on("sun_shafts"));
    assert(fabsf(remaster_sun_shafts_strength() - 1.0f) < 1e-5f);

    set_env("CEUS_SUN_SHAFTS_STRENGTH", "0.75");
    assert(fabsf(remaster_sun_shafts_strength() - 0.75f) < 1e-5f);

    set_env("CEUS_SUN_SHAFTS_STRENGTH", "notanumber");
    assert(fabsf(remaster_sun_shafts_strength() - 1.0f) < 1e-5f);

    set_env("CEUS_SUN_SHAFTS_STRENGTH", "3.5");
    assert(fabsf(remaster_sun_shafts_strength() - 2.0f) < 1e-5f);

    set_env("CEUS_SUN_SHAFTS", "0");
    assert(!remaster_on("sun_shafts"));
    assert(remaster_sun_shafts_strength() == 0.0f);
}

static void test_painterly_sky(void) {
    set_env("CEUS_PAINTERLY_SKY", NULL);
    assert(light_painterly_sky_enabled());

    set_env("CEUS_PAINTERLY_SKY", "0");
    assert(!light_painterly_sky_enabled());

    set_env("CEUS_PAINTERLY_SKY", "1");
    assert(light_painterly_sky_enabled());

    set_env("CEUS_PAINTERLY_SKY", NULL);

    // Verify sign-bit haze packing preserves exact |haze| in [1, 4] and encodes painterly sky cleanly
    const float fog_samples[] = {0.0f, 10.0f, 227.0f, 400.0f, 650.0f, 2000.0f};
    for (size_t i = 0; i < sizeof fog_samples / sizeof *fog_samples; i++) {
        float on = light_pack_haze(fog_samples[i], true);
        float off = light_pack_haze(fog_samples[i], false);
        assert(on >= 1.0f && on <= 4.0f);
        assert(off <= -1.0f && off >= -4.0f);
        assert(fabsf(on + off) < 1e-6f);
    }
    assert(fabsf(light_pack_haze(650.0f, true) - 1.0f) < 1e-6f);
    assert(fabsf(light_pack_haze(650.0f, false) + 1.0f) < 1e-6f);
    assert(fabsf(light_pack_haze(100.0f, true) - 4.0f) < 1e-6f);
    assert(fabsf(light_pack_haze(100.0f, false) + 4.0f) < 1e-6f);
}

// light_note runs for every draw: it may read its switches (the environment, slow on Windows) once a frame, not per draw,
// and must see a change from the next frame on
static void test_switches_read_once_a_frame(void) {
    Prog pr = {0};
    light_reads = 0;
    for (int draw = 0; draw < 2000; draw++) light_note(&pr, 0);
    assert(light_reads == 1);
    for (uint64_t frame = 1; frame <= 10; frame++)
        for (int draw = 0; draw < 2000; draw++) light_note(&pr, frame);
    assert(light_reads == 11);
}

int main(void) {
    (void)light_apply_pending;
    test_projection();
    test_time_of_day_envelope();
    test_env_switches();
    test_painterly_sky();
    test_switches_read_once_a_frame();
    printf("C light.inc sun-shafts, painterly sky, packing, and switch checks passed\n");
    return 0;
}
"""


def find_compiler() -> list[str]:
    cc = os.environ.get("CC")
    if cc:
        return [t.strip('"') for t in shlex.split(cc, posix=os.name != "nt")]
    for candidate in ("C:/msys64/ucrt64/bin/clang.exe", "clang", "gcc"):
        if Path(candidate).is_file() or shutil.which(candidate):
            return [candidate]
    raise RuntimeError("No C compiler found; set CC")


def find_glsl_compiler() -> tuple[str, str]:
    env_val = os.environ.get("GLSLANG")
    if env_val and Path(env_val).is_file():
        return ("glslang", env_val)
    sdk_default = Path(r"C:\VulkanSDK\1.4.363.0\Bin\glslangValidator.exe")
    if sdk_default.is_file():
        return ("glslang", str(sdk_default))
    for tool, kind in (("glslangValidator", "glslang"), ("glslc", "glslc")):
        found = shutil.which(tool)
        if found:
            return (kind, found)
    raise RuntimeError("Neither glslangValidator nor glslc found")


def compile_light_shaders() -> None:
    kind, compiler = find_glsl_compiler()
    shaders_dir = ROOT / "runtime/remaster/shaders"
    common = (shaders_dir / "light_common.glsl").read_text(encoding="utf8")
    light_files = sorted(p for p in shaders_dir.glob("light_*.frag.glsl"))
    assert light_files, "No light_*.frag.glsl shaders found"

    with tempfile.TemporaryDirectory() as temp:
        folder = Path(temp)
        for path in light_files:
            text = path.read_text(encoding="utf8")
            assert '#include "light_common.glsl"' in text, f"{path.name} missing light_common.glsl include"
            src = text.replace('#include "light_common.glsl"', common)
            src_path = folder / f"{path.stem}.frag"
            spv_path = folder / f"{path.stem}.spv"
            src_path.write_text(src, encoding="utf8")
            if kind == "glslang":
                cmd = [compiler, "-V", "--target-env", "vulkan1.3", "-S", "frag", "-o", str(spv_path), str(src_path)]
            else:
                cmd = [compiler, "--target-env=vulkan1.3", "-fshader-stage=frag", "-o", str(spv_path), str(src_path)]
            res = subprocess.run(cmd, capture_output=True, text=True, timeout=30)
            assert res.returncode == 0, f"{path.name} failed:\n{res.stdout}\n{res.stderr}"

            # Still-mode, painterly sky, & stability checks on light_look.frag.glsl
            if path.name == "light_look.frag.glsl":
                assert "ign(gl_FragCoord.xy)" in text, "Expected static screen-space IGN jitter"
                assert "if (view == 7)" in text, "Expected CEUS_LIGHT_DEBUG=7 sun-shafts mask view"
                assert "shaftsStrength > 0." in text, "Expected exact-zero branch when sun shafts are off"
                assert "hazeScale = abs(pc.range.z)" in text, "Expected absolute haze scale recovery"
                assert "cloudMask" in text and "stormTint" in text, "Expected cumulus relief & storm cloud shading"
                assert "midBand" in text and "farBand" in text, "Expected multi-band 200-1800m aerial perspective"
                assert "u_time" not in text and "frameIndex" not in text, "Sky/shafts must stay frame-consistent / still-mode deterministic"

    for lf_path in (ROOT / "runtime/remaster/shaders/light_look.frag.glsl", ROOT / "runtime/nvn/vulkan/light.inc"):
        assert b"\r\n" not in lf_path.read_bytes(), f"CRLF detected in {lf_path}"

    print(f"All {len(light_files)} light_*.frag.glsl shaders compiled cleanly to SPIR-V ({kind})")


def run_c_light_checks() -> None:
    areas = (ROOT / "runtime/remaster/areas.ini").read_text(encoding="utf8")
    with tempfile.TemporaryDirectory() as temp:
        folder = Path(temp)
        exe = folder / ("light_test.exe" if os.name == "nt" else "light_test")
        data_c = folder / "areas.c"
        data_c.write_text("const char remaster_areas[] = " + json.dumps(areas) + ";\n", encoding="utf8")
        test_c = folder / "test_light.c"
        test_c.write_text(C_LIGHT_TEST, encoding="utf8")
        cmd = find_compiler() + [
            "-std=gnu11",
            "-Wall",
            "-Wextra",
            "-Wno-unused-function",
            "-Iruntime",
            "runtime/remaster/remaster_config.c",
            str(data_c),
            str(test_c),
            "-o",
            str(exe),
            "-lm",
        ]
        subprocess.run(cmd, cwd=ROOT, check=True)
        env = {k: v for k, v in os.environ.items() if not k.startswith("CEUS_")}
        if os.name == "nt" and Path(r"C:\msys64\ucrt64\bin").is_dir():
            env["PATH"] = env.get("PATH", "") + r";C:\msys64\ucrt64\bin"
        run = subprocess.run([str(exe)], cwd=folder, env=env, capture_output=True, text=True, timeout=15)
        assert run.returncode == 0, f"C light test failed ({run.returncode}): {run.stderr}"
        print(run.stdout.strip())


def main() -> None:
    compile_light_shaders()
    run_c_light_checks()


if __name__ == "__main__":
    main()
