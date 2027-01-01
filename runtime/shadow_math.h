// Pure-C11 shadow cascade math, split-distance curves, and VRAM calculations.
// Shared by runtime/nvn/vulkan/exec.c and tools/test_shadows.c so production hooks and offline tests
// execute the exact same formulas.
#pragma once
#include <math.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

static inline float shadow_scaled_distance(float orig_dist, float mult) {
    if (mult <= 1.0f || orig_dist <= 0.0f || !isfinite(orig_dist) || !isfinite(mult)) return orig_dist;
    float target = 50.0f * mult;
    if (orig_dist <= 60.0f) return orig_dist * mult;
    return orig_dist >= target ? orig_dist : target;
}

static inline float shadow_scaled_split0(float orig_split0, float eff_scale) {
    if (eff_scale <= 1.0f || !isfinite(orig_split0) || !isfinite(eff_scale)) return orig_split0;
    float s = orig_split0 / eff_scale;
    return s < 0.08f ? 0.08f : s > 0.95f ? 0.95f : s;
}

static inline float shadow_softened_fade_pow(float orig_pow, float eff_scale) {
    if (eff_scale <= 1.0f || !isfinite(orig_pow) || orig_pow <= 0.0f) return orig_pow;
    return orig_pow > 4.5f ? 4.5f : orig_pow;
}

// Practical Split Scheme (PSSM) for 4 sun shadow cascades (lambda = 0.75, near reference = 1.0 m),
// normalized to the effective fade distance (harmonized with shadow_distance in field, villages, caves, battles):
//   50 m  (1x open field) -> ~0.106, ~0.234, ~0.471, 1.0  (5.3 m / 11.7 m / 23.5 m / 50 m)
//   100 m (2x / caves)    -> ~0.088, ~0.201, ~0.425, 1.0  (8.8 m / 20.1 m / 42.5 m / 100 m)
//   150 m (3x extended)   -> ~0.081, ~0.187, ~0.402, 1.0  (12.2 m / 28.1 m / 60.3 m / 150 m)
// Guaranteed strictly increasing in [0.06, 0.92] with >= 0.05 gap so no cascade slice is ever degenerate.
static inline void shadow_four_cascade_splits(float eff_dist, float out_splits[3]) {
    const float near_ref = 1.0f;
    const float lambda = 0.75f;
    float far_ref = (isfinite(eff_dist) && eff_dist >= 10.0f) ? eff_dist : 50.0f;
    if (far_ref > 1000.0f) far_ref = 1000.0f;
    float ratio = far_ref / near_ref;
    for (int i = 0; i < 3; i++) {
        float p = (float)(i + 1) * 0.25f;
        float c_log = near_ref * powf(ratio, p);
        float c_uni = near_ref + (far_ref - near_ref) * p;
        float s = (lambda * c_log + (1.0f - lambda) * c_uni) / far_ref;
        if (!isfinite(s)) s = p;
        out_splits[i] = s;
    }
    if (out_splits[0] < 0.06f) out_splits[0] = 0.06f;
    if (out_splits[0] > 0.70f) out_splits[0] = 0.70f;
    if (out_splits[1] < out_splits[0] + 0.05f) out_splits[1] = out_splits[0] + 0.05f;
    if (out_splits[1] > 0.85f) out_splits[1] = 0.85f;
    if (out_splits[2] < out_splits[1] + 0.05f) out_splits[2] = out_splits[1] + 0.05f;
    if (out_splits[2] > 0.92f) out_splits[2] = 0.92f;
}

// Mirror of the receiver shader's cascade selection (distance / fade_distance compared against splits[0..2],
// clamped to [0, level - 1]).
static inline int shadow_select_cascade(float norm_dist, int level, const float splits[3]) {
    if (level < 1) level = 1;
    if (level > 4) level = 4;
    int idx = 0;
    if (norm_dist > splits[0]) idx++;
    if (norm_dist > splits[1]) idx++;
    if (norm_dist > splits[2]) idx++;
    if (idx > level - 1) idx = level - 1;
    return idx;
}

// Total GPU shadow array VRAM for D32F depth (4 B/texel) + R8UI object-ID (1 B/texel) = 5 B/texel.
//   2 cascades: 1x = 10 MiB, 2x = 40 MiB, 4x = 160 MiB
//   4 cascades: 1x = 20 MiB, 2x = 80 MiB, 4x = 320 MiB
static inline uint64_t shadow_cascade_vram_bytes(int res_scale, int cascades) {
    if (res_scale < 1) res_scale = 1;
    if (res_scale > 4) res_scale = 4;
    int n = (cascades == 4) ? 4 : 2;
    uint64_t dim = 1024ull * (uint64_t)res_scale;
    return dim * dim * (uint64_t)n * 5ull;
}

#ifdef __cplusplus
}
#endif
