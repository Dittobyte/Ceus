// Standalone C11 unit test for runtime/nvn/vulkan/vk_post_fix.h.
// Build & run:
//   clang -std=c11 -O2 -Wall -Wextra -Werror -Iruntime/nvn/vulkan tools/test_smaa_feedback.c -o test_smaa_feedback.exe -lm && ./test_smaa_feedback.exe
#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "vk_post_fix.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

// Multiply two column-major 4x4 matrices: out = A * B
static void mat4_mul(const float a[16], const float b[16], float out[16]) {
    float r[16];
    for (int col = 0; col < 4; col++) {
        for (int row = 0; row < 4; row++) {
            r[col * 4 + row] =
                a[0 * 4 + row] * b[col * 4 + 0] +
                a[1 * 4 + row] * b[col * 4 + 1] +
                a[2 * 4 + row] * b[col * 4 + 2] +
                a[3 * 4 + row] * b[col * 4 + 3];
        }
    }
    memcpy(out, r, sizeof r);
}

// Build a column-major P * V matrix matching exec.c's mv_vp / fsr2_mv.frag convention.
static void build_vp(float out[16], const float eye[3], float yaw_deg, float pitch_deg,
                     float fov_y_deg, float aspect, float near_z, bool reversed_z) {
    float yaw = yaw_deg * (float)(M_PI / 180.0);
    float pitch = pitch_deg * (float)(M_PI / 180.0);
    float cy = cosf(yaw), sy = sinf(yaw);
    float cp = cosf(pitch), sp = sinf(pitch);

    // Forward (-Z in view space), Right (+X), Up (+Y)
    float fwd[3] = {sy * cp, sp, -cy * cp};
    float right[3] = {cy, 0.0f, sy};
    float up[3] = {
        right[1] * fwd[2] - right[2] * fwd[1],
        right[2] * fwd[0] - right[0] * fwd[2],
        right[0] * fwd[1] - right[1] * fwd[0],
    };

    // Column-major view matrix V = [R^T | -R^T * eye; 0 0 0 1]
    // Row 0 = right, Row 1 = up, Row 2 = -fwd
    float v[16] = {0};
    v[0] = right[0];  v[4] = right[1];  v[8]  = right[2];  v[12] = -(right[0] * eye[0] + right[1] * eye[1] + right[2] * eye[2]);
    v[1] = up[0];     v[5] = up[1];     v[9]  = up[2];     v[13] = -(up[0] * eye[0] + up[1] * eye[1] + up[2] * eye[2]);
    v[2] = -fwd[0];   v[6] = -fwd[1];   v[10] = -fwd[2];   v[14] = (fwd[0] * eye[0] + fwd[1] * eye[1] + fwd[2] * eye[2]);
    v[3] = 0.0f;      v[7] = 0.0f;      v[11] = 0.0f;      v[15] = 1.0f;

    float f = 1.0f / tanf(fov_y_deg * 0.5f * (float)(M_PI / 180.0));
    float p[16] = {0};
    p[0] = f / aspect;
    p[5] = f;
    if (reversed_z) {
        // Reversed-Z infinite far plane (matches exec.c near_z = m[14])
        p[10] = 0.0f;
        p[11] = -1.0f;
        p[14] = near_z;
    } else {
        // Standard-Z finite far plane
        float far_z = 1000.0f;
        p[10] = far_z / (near_z - far_z);
        p[11] = -1.0f;
        p[14] = (far_z * near_z) / (near_z - far_z);
    }

    mat4_mul(p, v, out);
}

static void test_smaa_pre_hud(void) {
    // Env parsing
    assert(smaa_pre_hud_parse_env(NULL) == 1);
    assert(smaa_pre_hud_parse_env("") == 1);
    assert(smaa_pre_hud_parse_env("1") == 1);
    assert(smaa_pre_hud_parse_env("2") == 1);
    assert(smaa_pre_hud_parse_env("0") == 0);

    // 1. Standard 3D frame: opaque presented draw runs pre-HUD SMAA once; post-HUD skips.
    uint64_t frame = 10, mv_frame0 = 10, last_pre = UINT64_MAX;
    assert(smaa_can_run_pre_hud(true, false, true, true, true, true, true, frame, mv_frame0, last_pre));
    last_pre = frame;
    // Repeated opaque draw in the same frame does not re-run pre-HUD SMAA.
    assert(!smaa_can_run_pre_hud(true, false, true, true, true, true, true, frame, mv_frame0, last_pre));
    // Blended HUD draw never triggers pre-HUD SMAA.
    assert(!smaa_can_run_pre_hud(true, false, true, false, true, true, true, frame, mv_frame0, UINT64_MAX));
    // Non-presented or invalid target never triggers pre-HUD SMAA.
    assert(!smaa_can_run_pre_hud(true, false, true, true, false, true, true, frame, mv_frame0, UINT64_MAX));
    assert(!smaa_can_run_pre_hud(true, false, true, true, true, false, true, frame, mv_frame0, UINT64_MAX));
    // Post-HUD SMAA skips because pre-HUD already ran on this frame.
    assert(!smaa_should_run_post_hud(true, false, true, frame, mv_frame0, last_pre));

    // Next 3D frame runs pre-HUD again.
    assert(smaa_can_run_pre_hud(true, false, true, true, true, true, true, frame + 1, frame + 1, last_pre));

    // 2. Pure 2D menu / title frame (mv_frame0 != frame): neither pre-HUD nor post-HUD runs.
    assert(!smaa_can_run_pre_hud(true, false, true, true, true, true, true, 20, 10, 10));
    assert(!smaa_should_run_post_hud(true, false, true, 20, 10, 10));

    // 3. 3D frame with unsupported format: pre-HUD skips, post-HUD falls back and runs.
    assert(!smaa_can_run_pre_hud(true, false, true, true, true, true, false, 30, 30, 10));
    assert(smaa_should_run_post_hud(true, false, true, 30, 30, 10));

    // 4. Legacy mode (CEUS_SMAA_PRE_HUD=0): pre-HUD never runs, post-HUD runs on 3D and 2D frames.
    assert(!smaa_can_run_pre_hud(true, false, false, true, true, true, true, 40, 40, UINT64_MAX));
    assert(smaa_should_run_post_hud(true, false, false, 40, 40, UINT64_MAX));
    assert(smaa_should_run_post_hud(true, false, false, 41, 40, UINT64_MAX));

    // 5. TAA active or SMAA off disables both pre-HUD and post-HUD SMAA.
    assert(!smaa_can_run_pre_hud(true, true, true, true, true, true, true, 50, 50, UINT64_MAX));
    assert(!smaa_should_run_post_hud(true, true, true, 50, 50, UINT64_MAX));
    assert(!smaa_should_run_post_hud(true, true, false, 50, 50, UINT64_MAX));
    assert(!smaa_can_run_pre_hud(false, false, true, true, true, true, true, 50, 50, UINT64_MAX));
    assert(!smaa_should_run_post_hud(false, false, false, 50, 50, UINT64_MAX));

    printf("[PASS] pre-HUD SMAA decision logic\n");
}

static void test_feedback_snap_state(void) {
    const uint32_t w = 1920, h = 1080, fmt = 130;

    // 1. Initial invalid state blocks reuse even for self_write.
    uint8_t st = VK_SNAP_INVALID;
    assert(!vk_snap_can_reuse(st, false, w, h, fmt, w, h, fmt));
    assert(!vk_snap_can_reuse(st, true, w, h, fmt, w, h, fmt));
    // Self-write on INVALID must never upgrade it to SELF_DIRTY.
    st = vk_snap_on_self_write(st);
    assert(st == VK_SNAP_INVALID);
    assert(!vk_snap_can_reuse(st, true, w, h, fmt, w, h, fmt));

    // 2. Fresh snapshot transitions to VALID: reusable for both read-only and self_write.
    st = VK_SNAP_VALID;
    assert(vk_snap_can_reuse(st, false, w, h, fmt, w, h, fmt));
    assert(vk_snap_can_reuse(st, true, w, h, fmt, w, h, fmt));

    // 3. Self-write within feedback batch downgrades VALID -> SELF_DIRTY.
    st = vk_snap_on_self_write(st);
    assert(st == VK_SNAP_SELF_DIRTY);
    assert(vk_snap_can_reuse(st, true, w, h, fmt, w, h, fmt));
    assert(!vk_snap_can_reuse(st, false, w, h, fmt, w, h, fmt));
    // Repeated self-write keeps SELF_DIRTY.
    st = vk_snap_on_self_write(st);
    assert(st == VK_SNAP_SELF_DIRTY);

    // 4. Hard invalidation (clear or non-feedback opaque depth write) resets to INVALID,
    // blocking subsequent self_write reuse across passes/frames.
    st = vk_snap_on_invalidate(st);
    assert(st == VK_SNAP_INVALID);
    assert(!vk_snap_can_reuse(st, true, w, h, fmt, w, h, fmt));
    assert(!vk_snap_can_reuse(st, false, w, h, fmt, w, h, fmt));

    // Hard invalidation from VALID also resets to INVALID.
    assert(vk_snap_on_invalidate(VK_SNAP_VALID) == VK_SNAP_INVALID);

    // 5. Dimension or format mismatch blocks reuse even in VALID and SELF_DIRTY.
    assert(!vk_snap_can_reuse(VK_SNAP_VALID, false, 1280, h, fmt, w, h, fmt));
    assert(!vk_snap_can_reuse(VK_SNAP_VALID, false, w, 720, fmt, w, h, fmt));
    assert(!vk_snap_can_reuse(VK_SNAP_VALID, false, w, h, fmt + 1, w, h, fmt));
    assert(!vk_snap_can_reuse(VK_SNAP_SELF_DIRTY, true, 1280, h, fmt, w, h, fmt));
    assert(!vk_snap_can_reuse(VK_SNAP_SELF_DIRTY, true, w, 720, fmt, w, h, fmt));
    assert(!vk_snap_can_reuse(VK_SNAP_SELF_DIRTY, true, w, h, fmt + 1, w, h, fmt));

    printf("[PASS] 3-state feedback snapshot state machine\n");
}

static void test_fsr2_cut_detection(void) {
    float vp0[16], vp1[16], inv[16];
    const float eye0[3] = {12.5f, 3.25f, -40.0f};
    build_vp(vp0, eye0, 35.0f, -8.0f, 60.0f, 16.0f / 9.0f, 0.1f, true);

    // Verify exact camera eye recovery via vk_post_inv4 (reversed-Z).
    assert(vk_post_inv4(vp0, inv));
    assert(fabsf(inv[11]) > 1e-6f);
    assert(fabsf(inv[8] / inv[11] - eye0[0]) < 1e-3f);
    assert(fabsf(inv[9] / inv[11] - eye0[1]) < 1e-3f);
    assert(fabsf(inv[10] / inv[11] - eye0[2]) < 1e-3f);

    // 1. Small smooth pan & walk: no cut.
    const float eye_walk[3] = {12.9f, 3.3f, -39.6f};
    build_vp(vp1, eye_walk, 37.0f, -7.5f, 60.0f, 16.0f / 9.0f, 0.1f, true);
    assert(!vk_fsr2_cut_detected(vp1, vp0));

    // 2. 25 deg rotation cut (same eye & FOV): cut detected.
    build_vp(vp1, eye0, 60.0f, -8.0f, 60.0f, 16.0f / 9.0f, 0.1f, true);
    assert(vk_fsr2_cut_detected(vp1, vp0));

    // 3. 5 m camera teleport with identical facing direction & FOV: cut detected.
    const float eye_tp[3] = {17.5f, 3.25f, -40.0f};
    build_vp(vp1, eye_tp, 35.0f, -8.0f, 60.0f, 16.0f / 9.0f, 0.1f, true);
    assert(vk_fsr2_cut_detected(vp1, vp0));

    // 4. 2.5 m fast move with identical facing direction & FOV: no cut.
    const float eye_fast[3] = {15.0f, 3.25f, -40.0f};
    build_vp(vp1, eye_fast, 35.0f, -8.0f, 60.0f, 16.0f / 9.0f, 0.1f, true);
    assert(!vk_fsr2_cut_detected(vp1, vp0));

    // 5. FOV / zoom cut (60 deg -> 50 deg, >5% p11 change): cut detected.
    build_vp(vp1, eye0, 35.0f, -8.0f, 50.0f, 16.0f / 9.0f, 0.1f, true);
    assert(vk_fsr2_cut_detected(vp1, vp0));

    // 6. Standard-Z finite far plane also detects teleport accurately.
    float sz0[16], sz1[16];
    build_vp(sz0, eye0, 10.0f, 5.0f, 55.0f, 16.0f / 9.0f, 0.2f, false);
    build_vp(sz1, eye_walk, 11.0f, 5.5f, 55.0f, 16.0f / 9.0f, 0.2f, false);
    assert(!vk_fsr2_cut_detected(sz1, sz0));
    build_vp(sz1, eye_tp, 10.0f, 5.0f, 55.0f, 16.0f / 9.0f, 0.2f, false);
    assert(vk_fsr2_cut_detected(sz1, sz0));

    // 7. Degenerate / zero / NaN matrices safely return true (reset).
    float zero[16] = {0};
    assert(vk_fsr2_cut_detected(vp0, zero));
    assert(vk_fsr2_cut_detected(zero, vp0));
    assert(vk_fsr2_cut_detected(zero, zero));
    float nan_m[16];
    memcpy(nan_m, vp0, sizeof nan_m);
    nan_m[5] = NAN;
    assert(vk_fsr2_cut_detected(nan_m, vp0));
    assert(vk_fsr2_cut_detected(NULL, vp0));

    printf("[PASS] FSR 2 / FSR 3 camera-cut detection\n");
}

int main(void) {
    test_smaa_pre_hud();
    test_feedback_snap_state();
    test_fsr2_cut_detection();
    printf("All smaa/feedback/fsr2 tests passed.\n");
    return 0;
}
