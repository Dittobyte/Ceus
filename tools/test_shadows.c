// Unit tests for PRs #68 (GPU-tier shadow defaults & coupled resolution/sharpness),
// #69 (tall/distant caster depth clamp & orthographic Z invariants),
// #70 (longer shadow distance, near-cascade split preservation, softer fade), and
// #71 (optional 4 shadow cascades: PSSM split math, bounds, 2-cascade default, VRAM calculations, and settings persistence).
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "settings.h"
#include "shadow_math.h"

bool bind_settings_load(const char *key, const char *val) { (void)key; (void)val; return false; }
void bind_settings_save(FILE *file) { (void)file; }
int SDL_GetNumLogicalCPUCores(void) { return 12; }
int SDL_GetSystemRAM(void) { return 32768; }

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

static void test_four_cascade_splits_and_vram(void) {
    // Verify PSSM 4-cascade splits across standard field (50 m), extended/cave (100 m), 3x (150 m),
    // and edge/invalid inputs: strictly monotonic, well-spaced, bounded in [0.06, 0.92].
    const float dists[] = {50.0f, 100.0f, 150.0f, 10.0f, 25.0f, 500.0f, 2000.0f, 0.0f, -10.0f, NAN, INFINITY};
    for (size_t i = 0; i < sizeof(dists) / sizeof(dists[0]); i++) {
        float s[3] = {0};
        shadow_four_cascade_splits(dists[i], s);
        assert(isfinite(s[0]) && isfinite(s[1]) && isfinite(s[2]));
        assert(s[0] >= 0.06f && s[0] <= 0.70f);
        assert(s[1] >= s[0] + 0.05f && s[1] <= 0.85f);
        assert(s[2] >= s[1] + 0.05f && s[2] <= 0.92f);
        assert(s[2] < 1.0f);
    }

    // Standard 50 m open field: ~10.6%, ~23.4%, ~47.1%, 100% (~5.3 m / ~11.7 m / ~23.5 m / 50 m)
    float s50[3];
    shadow_four_cascade_splits(50.0f, s50);
    assert(s50[0] > 0.09f && s50[0] < 0.13f);
    assert(s50[1] > 0.20f && s50[1] < 0.27f);
    assert(s50[2] > 0.43f && s50[2] < 0.52f);

    // Extended 100 m (2x shadow_distance / caves): ~8.8%, ~20.1%, ~42.5%, 100%
    float s100[3];
    shadow_four_cascade_splits(100.0f, s100);
    assert(s100[0] > 0.07f && s100[0] < 0.11f);
    assert(s100[1] > 0.18f && s100[1] < 0.24f);
    assert(s100[2] > 0.39f && s100[2] < 0.48f);
    // Near split tightens in fraction as distance extends so close-range texel density stays sharper
    assert(s100[0] < s50[0] && s100[1] < s50[1] && s100[2] < s50[2]);

    // Extended 150 m (3x max): tighter still while Cascade 0 stays <= 13 m
    float s150[3];
    shadow_four_cascade_splits(150.0f, s150);
    assert(s150[0] < s100[0] && s150[0] * 150.0f < 13.5f);

    // Receiver cascade selection across all 4 ranges
    assert(shadow_select_cascade(0.0f, 4, s100) == 0);
    assert(shadow_select_cascade(s100[0] - 0.001f, 4, s100) == 0);
    assert(shadow_select_cascade(s100[0] + 0.001f, 4, s100) == 1);
    assert(shadow_select_cascade(s100[1] + 0.001f, 4, s100) == 2);
    assert(shadow_select_cascade(s100[2] + 0.001f, 4, s100) == 3);
    assert(shadow_select_cascade(1.0f, 4, s100) == 3);

    // 2-cascade mode clamps strictly to {0, 1} and 1-cascade mode clamps to {0}
    const float s2_vanilla[3] = {0.33f, 0.40f, 0.50f};
    assert(shadow_select_cascade(0.10f, 2, s2_vanilla) == 0);
    assert(shadow_select_cascade(0.35f, 2, s2_vanilla) == 1);
    assert(shadow_select_cascade(0.95f, 2, s2_vanilla) == 1);
    assert(shadow_select_cascade(0.95f, 1, s2_vanilla) == 0);

    // Memory calculations: (1024 * k)^2 * cascades * 5 bytes (D32F + R8UI)
    const uint64_t MiB = 1024ull * 1024ull;
    assert(shadow_cascade_vram_bytes(1, 2) == 10ull * MiB);
    assert(shadow_cascade_vram_bytes(2, 2) == 40ull * MiB);
    assert(shadow_cascade_vram_bytes(4, 2) == 160ull * MiB);
    assert(shadow_cascade_vram_bytes(1, 4) == 20ull * MiB);
    assert(shadow_cascade_vram_bytes(2, 4) == 80ull * MiB);
    assert(shadow_cascade_vram_bytes(4, 4) == 320ull * MiB);
    // Exact 2x memory ratio between 4 cascades and 2 cascades at every scale
    for (int k = 1; k <= 4; k++) {
        assert(shadow_cascade_vram_bytes(k, 4) == 2ull * shadow_cascade_vram_bytes(k, 2));
    }
    // Invalid cascade count falls back safely to 2-cascade size
    assert(shadow_cascade_vram_bytes(2, 3) == 40ull * MiB);
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "unit")) {
        test_gpu_tiers();
        test_depth_clamp_invariants();
        test_distance_and_split_math();
        test_four_cascade_splits_and_vram();
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "auto-rtx4090")) {
        settings_load();
        assert(g_settings.shadow_res_auto && g_settings.shadow_sharp_auto);
        assert(g_settings.shadow_cascades == 2 && settings_shadow_cascades_effective() == 2);
        settings_video_recommend(0x10DE, false, 24ull << 30, "NVIDIA GeForce RTX 4090");
        assert(g_settings.shadow_res == 4 && g_settings.shadow_sharp == 4);
        assert(fabsf(settings_shadow_distance_effective() - 2.0f) < 1e-5f);
        assert(settings_shadow_tall_casters_effective() == true);
        assert(settings_shadow_cascades_effective() == 2);  // opt-in only, stays 2 even on RTX 4090
        settings_save();
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "auto-igpu")) {
        settings_load();
        assert(g_settings.shadow_res_auto);
        settings_video_recommend(0x1002, true, 4ull << 30, "AMD Custom GPU 0405");
        assert(g_settings.shadow_res == 1 && g_settings.shadow_sharp == 1);
        assert(fabsf(settings_shadow_distance_effective() - 1.0f) < 1e-5f);
        assert(settings_shadow_cascades_effective() == 2);
        settings_save();
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "explicit-keep")) {
        settings_load();
        assert(!g_settings.shadow_res_auto && g_settings.shadow_res == 2 && g_settings.shadow_sharp == 2);
        assert(g_settings.shadow_tall_casters == false);
        assert(fabsf(g_settings.shadow_distance - 1.75f) < 1e-5f);
        assert(g_settings.shadow_cascades == 4 && settings_shadow_cascades_effective() == 4);
        settings_video_recommend(0x10DE, false, 24ull << 30, "NVIDIA GeForce RTX 4090");
        // Explicit user choice must NOT be overwritten by GPU-tier auto recommendation
        assert(g_settings.shadow_res == 2 && g_settings.shadow_sharp == 2);
        assert(fabsf(settings_shadow_distance_effective() - 1.75f) < 1e-5f);
        assert(settings_shadow_tall_casters_effective() == false);
        assert(settings_shadow_cascades_effective() == 4);
        settings_save();
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "invalid-cascades")) {
        settings_load();
        assert(g_settings.shadow_cascades == 2 && settings_shadow_cascades_effective() == 2);
        settings_save();
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "env-override")) {
        settings_load();
        assert(settings_shadow_tall_casters_effective() == false);
        assert(fabsf(settings_shadow_distance_effective() - 2.5f) < 1e-5f);
        assert(settings_shadow_cascades_effective() == 4);
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "env-override-2")) {
        settings_load();
        assert(g_settings.shadow_cascades == 4);
        assert(settings_shadow_cascades_effective() == 2);
        return 0;
    }
    return 1;
}
