// Pure-C11 policy and state-machine helpers for runtime performance hooks (runtime/perf_hooks.c).
// Kept self-contained so tools/test_perf_hooks.c can test every policy without linking the full runtime.
#pragma once
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

// ---- 1. Boot & loading busy-spin backoff (CEUS_PERF_SPIN_YIELD)
enum {
    PERF_SPIN_YIELD_STREAK = 4,
    PERF_SPIN_SLEEP_STREAK = 64,
};

#define PERF_SPIN_SLEEP_NS 100000ull  // 100 us bounded sleep once a poller has spun 64+ times

typedef enum {
    PERF_SPIN_NONE = 0,
    PERF_SPIN_YIELD = 1,
    PERF_SPIN_SLEEP = 2,
} PerfSpinAction;

typedef struct {
    uint32_t streak;
} PerfSpinBackoff;

static inline void perf_spin_backoff_reset(PerfSpinBackoff *b) {
    if (b) b->streak = 0;
}

// Called when a poll reports "still busy / requeued".
// In deterministic --lab mode (lab_mode == true), bounded wall-clock sleep is skipped (falls back to yield).
static inline PerfSpinAction perf_spin_backoff_step(PerfSpinBackoff *b, bool lab_mode) {
    if (!b) return PERF_SPIN_NONE;
    if (b->streak < UINT32_MAX) b->streak++;
    if (b->streak < PERF_SPIN_YIELD_STREAK) return PERF_SPIN_NONE;
    if (b->streak < PERF_SPIN_SLEEP_STREAK) return PERF_SPIN_YIELD;
    return lab_mode ? PERF_SPIN_YIELD : PERF_SPIN_SLEEP;
}

// ---- 2. Interpolated-frame far shadow cascade skip (CEUS_PERF_SHADOW_SKIP)
enum {
    PERF_SHADOW_WARMUP_FRAMES = 8,
};

#define PERF_SHADOW_MAT_MAX_DELTA 0.05f  // max per-element abs diff before treating camera/sun as jumped

typedef struct {
    uint64_t frame_count;
    bool prev_skipped;
    bool has_saved_mat;
    float saved_mat[16];
} PerfShadowSkipState;

static inline void perf_shadow_skip_reset(PerfShadowSkipState *st) {
    if (st) memset(st, 0, sizeof *st);
}

static inline bool perf_shadow_mat_finite(const float mat[16]) {
    if (!mat) return false;
    for (int i = 0; i < 16; i++) {
        if (!isfinite(mat[i])) return false;
    }
    return true;
}

// Decides whether a far cascade (`cascade_idx >= 1`) can safely reuse the previous tick's shadow map and matrix.
// Always returns false for cascade 0 (near cascade) and for non-interpolated frames.
// When returning false with a finite `cur_mat`, snapshots `cur_mat` into `st->saved_mat`.
// When returning true, leaves `st->saved_mat` intact so the caller can restore it into the constant buffer.
static inline bool perf_shadow_skip_decide(PerfShadowSkipState *st, bool skip_enabled, bool is_inter_frame,
                                           int cascade_idx, const float cur_mat[16]) {
    if (!st || cascade_idx < 1) return false;
    st->frame_count++;
    const bool finite = perf_shadow_mat_finite(cur_mat);
    bool can_skip = skip_enabled && is_inter_frame && finite &&
                    st->frame_count > (uint64_t)PERF_SHADOW_WARMUP_FRAMES &&
                    !st->prev_skipped && st->has_saved_mat;
    if (can_skip) {
        for (int i = 0; i < 16; i++) {
            if (fabsf(cur_mat[i] - st->saved_mat[i]) > PERF_SHADOW_MAT_MAX_DELTA) {
                can_skip = false;
                break;
            }
        }
    }
    if (can_skip) {
        st->prev_skipped = true;
        return true;
    }
    st->prev_skipped = false;
    if (finite) {
        memcpy(st->saved_mat, cur_mat, sizeof st->saved_mat);
        st->has_saved_mat = true;
    }
    return false;
}

// ---- 3. Opt-in distance grass/plant density LOD (CEUS_GRASS_DENSITY_LOD)
// Precomputed 4x4 dithered instance count tiers:
//   0 = 1/16, 1 = 2/16, 2 = 4/16, 3 = 8/16, 4 = 16/16 (full).
enum {
    PERF_GRASS_TIER_1_16 = 0,
    PERF_GRASS_TIER_2_16 = 1,
    PERF_GRASS_TIER_4_16 = 2,
    PERF_GRASS_TIER_8_16 = 3,
    PERF_GRASS_TIER_FULL = 4,
};

// Selects a dithered density tier for a grass patch at distance `dist_m` (metres) from the camera.
// mode 0: off (always full 16/16).
// mode 1: balanced (16/16 <14m, 8/16 <24m, 4/16 <34m, 2/16 >=34m).
// mode 2: aggressive (16/16 <10m, 8/16 <18m, 4/16 <26m, 2/16 <36m, 1/16 >=36m).
// NaN or negative distances safely fall back to full density.
static inline int perf_grass_tier(int mode, float dist_m) {
    if (mode <= 0 || !isfinite(dist_m) || dist_m < 0.0f) return PERF_GRASS_TIER_FULL;
    if (mode == 1) {
        if (dist_m < 14.0f) return PERF_GRASS_TIER_FULL;
        if (dist_m < 24.0f) return PERF_GRASS_TIER_8_16;
        if (dist_m < 34.0f) return PERF_GRASS_TIER_4_16;
        return PERF_GRASS_TIER_2_16;
    }
    if (mode >= 2) {
        if (dist_m < 10.0f) return PERF_GRASS_TIER_FULL;
        if (dist_m < 18.0f) return PERF_GRASS_TIER_8_16;
        if (dist_m < 26.0f) return PERF_GRASS_TIER_4_16;
        if (dist_m < 36.0f) return PERF_GRASS_TIER_2_16;
        return PERF_GRASS_TIER_1_16;
    }
    return PERF_GRASS_TIER_FULL;
}

// ---- Environment variable parsing helpers
static inline bool perf_parse_bool_env(const char *val, bool default_val) {
    if (!val || !*val) return default_val;
    if (strcmp(val, "0") == 0) return false;
    if (strcmp(val, "1") == 0) return true;
    return default_val;
}

static inline int perf_parse_grass_lod_env(const char *val) {
    if (!val || !*val) return 0;
    if (strcmp(val, "1") == 0) return 1;
    if (strcmp(val, "2") == 0) return 2;
    return 0;
}

#ifdef __cplusplus
}
#endif
