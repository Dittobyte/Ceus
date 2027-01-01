// Standalone C11 unit tests for runtime/perf_hooks.h policies and env parsing.
// Build & run:
//   clang -std=c11 -O2 -Wall -Wextra -Werror -o test_perf_hooks.exe tools/test_perf_hooks.c -lm && ./test_perf_hooks.exe
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "../runtime/perf_hooks.h"

static int g_failures = 0;

#define CHECK(cond, msg)                                                                   \
    do {                                                                                   \
        if (!(cond)) {                                                                     \
            fprintf(stderr, "FAIL (%s:%d): %s\n", __FILE__, __LINE__, (msg));              \
            g_failures++;                                                                  \
        }                                                                                  \
    } while (0)

static void test_spin_backoff(void) {
    PerfSpinBackoff b = {0};

    // Streaks 1..3: no yield (zero latency for instant hits).
    for (int i = 1; i < PERF_SPIN_YIELD_STREAK; i++) {
        CHECK(perf_spin_backoff_step(&b, false) == PERF_SPIN_NONE, "streak < 4 should not yield");
        CHECK(b.streak == (uint32_t)i, "streak increments");
    }

    // Streaks 4..63: yield.
    for (int i = PERF_SPIN_YIELD_STREAK; i < PERF_SPIN_SLEEP_STREAK; i++) {
        CHECK(perf_spin_backoff_step(&b, false) == PERF_SPIN_YIELD, "4 <= streak < 64 should yield");
    }

    // Streaks >= 64: bounded sleep in normal mode.
    CHECK(perf_spin_backoff_step(&b, false) == PERF_SPIN_SLEEP, "streak >= 64 should sleep");
    CHECK(perf_spin_backoff_step(&b, false) == PERF_SPIN_SLEEP, "streak > 64 continues sleep");

    // In --lab mode, sleep is skipped (falls back to yield).
    CHECK(perf_spin_backoff_step(&b, true) == PERF_SPIN_YIELD, "lab mode skips sleep");

    // Reset on ready brings streak back to 0 and restores zero-latency path.
    perf_spin_backoff_reset(&b);
    CHECK(b.streak == 0, "reset clears streak");
    CHECK(perf_spin_backoff_step(&b, false) == PERF_SPIN_NONE, "first busy after reset does not yield");
}

static void fill_mat(float m[16], float base) {
    for (int i = 0; i < 16; i++) m[i] = base + (float)i * 0.1f;
}

static void test_shadow_skip(void) {
    PerfShadowSkipState st;
    perf_shadow_skip_reset(&st);

    float m0[16], m_small[16], m_jump[16], m_nan[16];
    fill_mat(m0, 1.0f);
    fill_mat(m_small, 1.01f);  // delta 0.01 <= 0.05
    fill_mat(m_jump, 1.25f);   // delta 0.25 > 0.05
    fill_mat(m_nan, 1.0f);
    m_nan[7] = NAN;

    // Cascade 0 is NEVER skipped, even after warmup on inter-frames.
    for (int i = 0; i < 20; i++) {
        CHECK(!perf_shadow_skip_decide(&st, true, true, 0, m0), "cascade 0 must never skip");
    }
    CHECK(st.frame_count == 0, "cascade 0 calls do not advance cascade 1 warmup counter");

    // First 8 frames (warmup): never skip cascade 1.
    for (int i = 0; i < PERF_SHADOW_WARMUP_FRAMES; i++) {
        CHECK(!perf_shadow_skip_decide(&st, true, true, 1, m0), "warmup frames must not skip");
    }

    // Non-inter frame after warmup: never skip.
    CHECK(!perf_shadow_skip_decide(&st, true, false, 1, m0), "non-inter frame must not skip");

    // Disabled switch: never skip.
    CHECK(!perf_shadow_skip_decide(&st, false, true, 1, m0), "disabled skip must not skip");

    // Steady inter-frame after warmup: skips cleanly and preserves saved matrix!
    CHECK(perf_shadow_skip_decide(&st, true, true, 1, m_small), "steady inter-frame should skip");
    CHECK(fabsf(st.saved_mat[0] - m0[0]) < 1e-6f, "saved_mat preserved across skip");

    // Two consecutive inter-frames: NEVER skip two in a row.
    CHECK(!perf_shadow_skip_decide(&st, true, true, 1, m_small), "never skip two frames in a row");
    CHECK(fabsf(st.saved_mat[0] - m_small[0]) < 1e-6f, "saved_mat updated on non-skipped frame");

    // Matrix jump (camera cut / sun step): must NOT skip.
    CHECK(!perf_shadow_skip_decide(&st, true, true, 1, m_jump), "matrix jump must not skip");
    CHECK(fabsf(st.saved_mat[0] - m_jump[0]) < 1e-6f, "saved_mat updated after jump");

    // Next steady inter-frame after jump: skips cleanly again.
    CHECK(perf_shadow_skip_decide(&st, true, true, 1, m_jump), "steady frame after jump can skip");

    // NaN matrix: must NOT skip and must not overwrite saved_mat with NaN.
    CHECK(!perf_shadow_skip_decide(&st, true, true, 1, m_nan), "NaN matrix must not skip");
    CHECK(isfinite(st.saved_mat[7]), "NaN matrix must not corrupt saved_mat");

    // 4-cascade mode: farthest cascade (index 3) follows the exact same warmup/skip policy.
    PerfShadowSkipState st4;
    perf_shadow_skip_reset(&st4);
    for (int i = 0; i < PERF_SHADOW_WARMUP_FRAMES; i++) {
        CHECK(!perf_shadow_skip_decide(&st4, true, true, 3, m0), "4-cascade warmup must not skip cascade 3");
    }
    CHECK(perf_shadow_skip_decide(&st4, true, true, 3, m_small), "4-cascade steady inter-frame skips cascade 3");
    CHECK(!perf_shadow_skip_decide(&st4, true, true, 3, m_small), "4-cascade never skips cascade 3 twice in a row");
}

static void test_grass_tier(void) {
    // Mode 0 (off): always full 16/16 across 0..500 m.
    const float dists[] = {0.0f, 5.0f, 12.0f, 20.0f, 30.0f, 40.0f, 100.0f, 500.0f};
    for (size_t i = 0; i < sizeof(dists) / sizeof(dists[0]); i++) {
        CHECK(perf_grass_tier(0, dists[i]) == PERF_GRASS_TIER_FULL, "mode 0 always full");
    }

    // Mode 1 (balanced): 16/16 (<14), 8/16 (<24), 4/16 (<34), 2/16 (>=34).
    CHECK(perf_grass_tier(1, 0.0f) == PERF_GRASS_TIER_FULL, "mode 1 near 0m");
    CHECK(perf_grass_tier(1, 13.9f) == PERF_GRASS_TIER_FULL, "mode 1 near 13.9m");
    CHECK(perf_grass_tier(1, 14.0f) == PERF_GRASS_TIER_8_16, "mode 1 mid 14m");
    CHECK(perf_grass_tier(1, 23.9f) == PERF_GRASS_TIER_8_16, "mode 1 mid 23.9m");
    CHECK(perf_grass_tier(1, 24.0f) == PERF_GRASS_TIER_4_16, "mode 1 far 24m");
    CHECK(perf_grass_tier(1, 33.9f) == PERF_GRASS_TIER_4_16, "mode 1 far 33.9m");
    CHECK(perf_grass_tier(1, 34.0f) == PERF_GRASS_TIER_2_16, "mode 1 very far 34m");
    CHECK(perf_grass_tier(1, 500.0f) == PERF_GRASS_TIER_2_16, "mode 1 very far 500m");

    // Mode 2 (aggressive): 16/16 (<10), 8/16 (<18), 4/16 (<26), 2/16 (<36), 1/16 (>=36).
    CHECK(perf_grass_tier(2, 0.0f) == PERF_GRASS_TIER_FULL, "mode 2 very near 0m");
    CHECK(perf_grass_tier(2, 9.9f) == PERF_GRASS_TIER_FULL, "mode 2 very near 9.9m");
    CHECK(perf_grass_tier(2, 10.0f) == PERF_GRASS_TIER_8_16, "mode 2 near-mid 10m");
    CHECK(perf_grass_tier(2, 17.9f) == PERF_GRASS_TIER_8_16, "mode 2 near-mid 17.9m");
    CHECK(perf_grass_tier(2, 18.0f) == PERF_GRASS_TIER_4_16, "mode 2 mid 18m");
    CHECK(perf_grass_tier(2, 25.9f) == PERF_GRASS_TIER_4_16, "mode 2 mid 25.9m");
    CHECK(perf_grass_tier(2, 26.0f) == PERF_GRASS_TIER_2_16, "mode 2 far 26m");
    CHECK(perf_grass_tier(2, 35.9f) == PERF_GRASS_TIER_2_16, "mode 2 far 35.9m");
    CHECK(perf_grass_tier(2, 36.0f) == PERF_GRASS_TIER_1_16, "mode 2 very far 36m");
    CHECK(perf_grass_tier(2, 500.0f) == PERF_GRASS_TIER_1_16, "mode 2 very far 500m");

    // NaN / negative / infinity safety.
    CHECK(perf_grass_tier(1, NAN) == PERF_GRASS_TIER_FULL, "mode 1 NaN -> full");
    CHECK(perf_grass_tier(2, NAN) == PERF_GRASS_TIER_FULL, "mode 2 NaN -> full");
    CHECK(perf_grass_tier(1, -5.0f) == PERF_GRASS_TIER_FULL, "mode 1 negative -> full");
    CHECK(perf_grass_tier(2, -0.01f) == PERF_GRASS_TIER_FULL, "mode 2 negative -> full");
    CHECK(perf_grass_tier(2, INFINITY) == PERF_GRASS_TIER_FULL, "mode 2 +inf -> full");
}

static void test_env_parsing(void) {
    // Boolean switches (CEUS_PERF_SPIN_YIELD, CEUS_PERF_SHADOW_SKIP).
    CHECK(perf_parse_bool_env(NULL, true) == true, "NULL uses default true");
    CHECK(perf_parse_bool_env("", true) == true, "empty uses default true");
    CHECK(perf_parse_bool_env("0", true) == false, "'0' disables");
    CHECK(perf_parse_bool_env("1", false) == true, "'1' enables");
    CHECK(perf_parse_bool_env("invalid", true) == true, "invalid falls back to default true");
    CHECK(perf_parse_bool_env("invalid", false) == false, "invalid falls back to default false");

    // Grass LOD switch (CEUS_GRASS_DENSITY_LOD).
    CHECK(perf_parse_grass_lod_env(NULL) == 0, "NULL -> 0");
    CHECK(perf_parse_grass_lod_env("") == 0, "empty -> 0");
    CHECK(perf_parse_grass_lod_env("0") == 0, "'0' -> 0");
    CHECK(perf_parse_grass_lod_env("1") == 1, "'1' -> 1");
    CHECK(perf_parse_grass_lod_env("2") == 2, "'2' -> 2");
    CHECK(perf_parse_grass_lod_env("3") == 0, "out-of-range -> 0");
    CHECK(perf_parse_grass_lod_env("-1") == 0, "negative -> 0");
    CHECK(perf_parse_grass_lod_env("abc") == 0, "garbage -> 0");
}

int main(void) {
    test_spin_backoff();
    test_shadow_skip();
    test_grass_tier();
    test_env_parsing();
    if (g_failures == 0) {
        printf("PASS: all perf_hooks unit tests passed\n");
        return 0;
    }
    fprintf(stderr, "FAIL: %d check(s) failed\n", g_failures);
    return 1;
}
