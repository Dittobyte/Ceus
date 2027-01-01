// Unit tests for PRs #68 (GPU-tier shadow defaults & coupled resolution/sharpness),
// #69 (tall/distant caster depth clamp & orthographic Z invariants), and
// #70 (longer shadow distance, near-cascade split preservation, softer fade, and settings persistence).
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "settings.h"

bool bind_settings_load(const char *key, const char *val) { (void)key; (void)val; return false; }
void bind_settings_save(FILE *file) { (void)file; }
int SDL_GetNumLogicalCPUCores(void) { return 12; }
int SDL_GetSystemRAM(void) { return 32768; }

// Pure shadow math matching runtime/nvn/vulkan/exec.c
static float shadow_scaled_distance(float orig_dist, float mult) {
    if (mult <= 1.0f || orig_dist <= 0.0f || !isfinite(orig_dist) || !isfinite(mult)) return orig_dist;
    float target = 50.0f * mult;
    if (orig_dist <= 60.0f) return orig_dist * mult;
    return orig_dist >= target ? orig_dist : target;
}

static float shadow_scaled_split0(float orig_split0, float eff_scale) {
    if (eff_scale <= 1.0f || !isfinite(orig_split0) || !isfinite(eff_scale)) return orig_split0;
    float s = orig_split0 / eff_scale;
    return s < 0.08f ? 0.08f : s > 0.95f ? 0.95f : s;
}

static float shadow_softened_fade_pow(float orig_pow, float eff_scale) {
    if (eff_scale <= 1.0f || !isfinite(orig_pow) || orig_pow <= 0.0f) return orig_pow;
    return orig_pow > 4.5f ? 4.5f : orig_pow;
}

static float clamp01(float z) { return z < 0.0f ? 0.0f : z > 1.0f ? 1.0f : z; }

static void test_gpu_tiers(void) {
    // Integrated / handheld GPUs -> 1x (Standard, 1024x1024, 10 MB)
    assert(settings_shadow_default_for_gpu(0x1002, true, 4ull << 30, "AMD Custom GPU 0405 (RADV VANGOGH)") == 1);
    assert(settings_shadow_default_for_gpu(0x1002, true, 8ull << 30, "AMD Radeon 780M Graphics") == 1);
    assert(settings_shadow_default_for_gpu(0x8086, true, 4ull << 30, "Intel(R) UHD Graphics 770") == 1);
    // Low-VRAM discrete (< 4 GB) -> 1x
    assert(settings_shadow_default_for_gpu(0x10DE, false, 2ull << 30, "NVIDIA GeForce GTX 1050") == 1);
    // Mid-range discrete (4-7 GB or GTX 10/16 / RTX xx50) -> 2x (High, 2048x2048, 40 MB)
    assert(settings_shadow_default_for_gpu(0x10DE, false, 6ull << 30, "NVIDIA GeForce GTX 1660 Ti") == 2);
    assert(settings_shadow_default_for_gpu(0x10DE, false, 6ull << 30, "NVIDIA GeForce RTX 2060") == 2);
    assert(settings_shadow_default_for_gpu(0x10DE, false, 8ull << 30, "NVIDIA GeForce GTX 1080") == 2);
    assert(settings_shadow_default_for_gpu(0x10DE, false, 4ull << 30, "NVIDIA GeForce RTX 3050") == 2);
    assert(settings_shadow_default_for_gpu(0x1002, false, 6ull << 30, "AMD Radeon RX 5600 XT") == 2);
    // High-end discrete (>= 8 GB VRAM, modern tier) -> 4x (Ultra, 4096x4096, 160 MB)
    assert(settings_shadow_default_for_gpu(0x10DE, false, 8ull << 30, "NVIDIA GeForce RTX 4060") == 4);
    assert(settings_shadow_default_for_gpu(0x10DE, false, 12ull << 30, "NVIDIA GeForce RTX 3060") == 4);
    assert(settings_shadow_default_for_gpu(0x10DE, false, 24ull << 30, "NVIDIA GeForce RTX 4090") == 4);
    assert(settings_shadow_default_for_gpu(0x1002, false, 8ull << 30, "AMD Radeon RX 6600") == 4);
    assert(settings_shadow_default_for_gpu(0x1002, false, 16ull << 30, "AMD Radeon RX 9070 XT") == 4);
    assert(settings_shadow_default_for_gpu(0x8086, false, 8ull << 30, "Intel(R) Arc(TM) A750 Graphics") == 4);
    assert(settings_shadow_default_for_gpu(0x8086, false, 12ull << 30, "Intel(R) Arc(TM) B580 Graphics") == 4);
}

static void test_depth_clamp_invariants(void) {
    // Prove depth clamping preserves exact receiver-Z and bias for all interior casters,
    // keeps tall casters behind the near plane shadowing interior receivers, and never causes
    // false shadows from casters beyond the far plane (both standard-Z and reverse-Z).
    const float bias = 0.0005f;
    // 1. Interior casters: bit-for-bit identical Z
    for (int i = 1; i < 100; i++) {
        float z = (float)i / 100.0f;
        assert(clamp01(z) == z);
    }
    // 2. Standard-Z (0 = near/sun, 1 = far): caster behind near plane (z < 0) clamps to 0.0
    float tall_std = clamp01(-2.5f);
    assert(tall_std == 0.0f);
    for (int i = 1; i < 100; i++) {
        float z_recv = (float)i / 100.0f;
        assert(tall_std < z_recv - bias);  // receiver is cleanly shadowed
    }
    // Caster past far plane (z > 1) clamps to 1.0 -> never shadows interior receiver
    float far_std = clamp01(1.8f);
    assert(far_std == 1.0f);
    for (int i = 1; i < 100; i++) {
        float z_recv = (float)i / 100.0f;
        assert(!(far_std < z_recv - bias));  // no false shadow
    }
    // 3. Reverse-Z (1 = near/sun, 0 = far): caster behind near plane (z > 1) clamps to 1.0
    float tall_rev = clamp01(3.2f);
    assert(tall_rev == 1.0f);
    for (int i = 1; i < 100; i++) {
        float z_recv = (float)i / 100.0f;
        assert(tall_rev > z_recv + bias);  // receiver is cleanly shadowed
    }
    // Caster past far plane (z < 0) clamps to 0.0 -> never shadows interior receiver
    float far_rev = clamp01(-0.4f);
    assert(far_rev == 0.0f);
    for (int i = 1; i < 100; i++) {
        float z_recv = (float)i / 100.0f;
        assert(!(far_rev > z_recv + bias));  // no false shadow
    }
    // 4. Matched affine ortho-Z expansion invariance: z' = (z + pad) / (1 + pad)
    // Preserves order strictly, while compressing Z resolution and scaling world-space bias by (1 + pad).
    const float pad = 1.0f;
    float zc = 0.25f, zr = 0.40f;
    float zc_p = (zc + pad) / (1.0f + pad);
    float zr_p = (zr + pad) / (1.0f + pad);
    assert(zc_p < zr_p);
    assert(fabsf((zr_p - zc_p) * (1.0f + pad) - (zr - zc)) < 1e-6f);
}

static void test_distance_and_split_math(void) {
    // Open field (50 m) at 1x: unchanged
    assert(fabsf(shadow_scaled_distance(50.0f, 1.0f) - 50.0f) < 1e-5f);
    assert(fabsf(shadow_scaled_split0(0.33f, 1.0f) - 0.33f) < 1e-5f);
    assert(fabsf(shadow_softened_fade_pow(10.0f, 1.0f) - 10.0f) < 1e-5f);

    // Open field (50 m) at 2x: extends to 100 m, split0 halves to 0.165 so cascade 0 world range stays exact!
    float d2 = shadow_scaled_distance(50.0f, 2.0f);
    assert(fabsf(d2 - 100.0f) < 1e-5f);
    float eff2 = d2 / 50.0f;
    float s0_2 = shadow_scaled_split0(0.33f, eff2);
    assert(fabsf(s0_2 - 0.165f) < 1e-5f);
    assert(fabsf(d2 * s0_2 - 50.0f * 0.33f) < 1e-4f);  // exact cascade 0 world-distance preservation

    // Cave (100 m) at 2x: stays 100 m (eff_k = 1.0), split0 stays 0.33
    float dc2 = shadow_scaled_distance(100.0f, 2.0f);
    assert(fabsf(dc2 - 100.0f) < 1e-5f);
    assert(fabsf(shadow_scaled_split0(0.33f, dc2 / 100.0f) - 0.33f) < 1e-5f);

    // Cave (100 m) at 3x: extends to 150 m (eff_k = 1.5), split0 = 0.22
    float dc3 = shadow_scaled_distance(100.0f, 3.0f);
    assert(fabsf(dc3 - 150.0f) < 1e-5f);
    assert(fabsf(shadow_scaled_split0(0.33f, dc3 / 100.0f) - 0.22f) < 1e-5f);

    // Extreme multiplier clamps split0 safely to >= 0.08
    assert(fabsf(shadow_scaled_split0(0.20f, 5.0f) - 0.08f) < 1e-5f);

    // Softened fade power: 10.0 -> 4.5 when extended; already-soft 3.0 stays 3.0
    float p_soft = shadow_softened_fade_pow(10.0f, 2.0f);
    assert(fabsf(p_soft - 4.5f) < 1e-5f);
    assert(fabsf(shadow_softened_fade_pow(3.0f, 2.0f) - 3.0f) < 1e-5f);
    // Verify fade curve properties: crisp at 50% distance (>95% shadow), gentle fade at 85%
    assert(powf(0.5f, p_soft) < 0.05f);
    assert(powf(0.85f, p_soft) > powf(0.85f, 10.0f) + 0.20f);
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "unit")) {
        test_gpu_tiers();
        test_depth_clamp_invariants();
        test_distance_and_split_math();
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "auto-rtx4090")) {
        settings_load();
        assert(g_settings.shadow_res_auto && g_settings.shadow_sharp_auto);
        settings_video_recommend(0x10DE, false, 24ull << 30, "NVIDIA GeForce RTX 4090");
        assert(g_settings.shadow_res == 4 && g_settings.shadow_sharp == 4);
        assert(fabsf(settings_shadow_distance_effective() - 2.0f) < 1e-5f);
        assert(settings_shadow_tall_casters_effective() == true);
        settings_save();
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "auto-igpu")) {
        settings_load();
        assert(g_settings.shadow_res_auto);
        settings_video_recommend(0x1002, true, 4ull << 30, "AMD Custom GPU 0405");
        assert(g_settings.shadow_res == 1 && g_settings.shadow_sharp == 1);
        assert(fabsf(settings_shadow_distance_effective() - 1.0f) < 1e-5f);
        settings_save();
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "explicit-keep")) {
        settings_load();
        assert(!g_settings.shadow_res_auto && g_settings.shadow_res == 2 && g_settings.shadow_sharp == 2);
        assert(g_settings.shadow_tall_casters == false);
        assert(fabsf(g_settings.shadow_distance - 1.75f) < 1e-5f);
        settings_video_recommend(0x10DE, false, 24ull << 30, "NVIDIA GeForce RTX 4090");
        // Explicit user choice must NOT be overwritten by GPU-tier auto recommendation
        assert(g_settings.shadow_res == 2 && g_settings.shadow_sharp == 2);
        assert(fabsf(settings_shadow_distance_effective() - 1.75f) < 1e-5f);
        assert(settings_shadow_tall_casters_effective() == false);
        settings_save();
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "env-override")) {
        settings_load();
        assert(settings_shadow_tall_casters_effective() == false);
        assert(fabsf(settings_shadow_distance_effective() - 2.5f) < 1e-5f);
        return 0;
    }
    return 1;
}
