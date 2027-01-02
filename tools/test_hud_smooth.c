// Standalone C11 unit test for runtime/hud_smooth.h (world-projected 2D HUD icon smoothing).
#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../runtime/hud_smooth.h"

static void check_near(float a, float b, float eps, const char *label) {
    if (!isfinite(a) || !isfinite(b) || fabsf(a - b) > eps) {
        fprintf(stderr, "FAIL %s: got %.6f expected %.6f (eps %.6f)\n", label, a, b, eps);
        exit(1);
    }
}

// Column-major 4x4 perspective matrix (OpenGL/Vulkan RH -Z forward).
static void make_persp(float P[16], float fovy_rad, float aspect, float zn, float zf) {
    memset(P, 0, 16 * sizeof(float));
    const float f = 1.0f / tanf(fovy_rad * 0.5f);
    P[0] = f / aspect;
    P[5] = f;
    P[10] = -(zf + zn) / (zf - zn);
    P[11] = -1.0f;
    P[14] = -(2.0f * zf * zn) / (zf - zn);
}

// Column-major 4x4 look-at view matrix from yaw around +Y and camera position.
static void make_yaw_view(float V[16], float yaw, const float pos[3]) {
    const float c = cosf(yaw), s = sinf(yaw);
    // Rotation R_y(-yaw) in rows -> columns of V:
    V[0] = c;   V[1] = 0.0f; V[2] = s;    V[3] = 0.0f;
    V[4] = 0.0f; V[5] = 1.0f; V[6] = 0.0f; V[7] = 0.0f;
    V[8] = -s;  V[9] = 0.0f; V[10] = c;   V[11] = 0.0f;
    V[12] = -(V[0] * pos[0] + V[4] * pos[1] + V[8] * pos[2]);
    V[13] = -(V[1] * pos[0] + V[5] * pos[1] + V[9] * pos[2]);
    V[14] = -(V[2] * pos[0] + V[6] * pos[1] + V[10] * pos[2]);
    V[15] = 1.0f;
}

// Reference viewport + projection matching game WorldToScreen -> UI pane coords.
static void ref_world_to_ui(const float V[16], const float P[16], const float w[3],
                            float *out_ui_x, float *out_ui_y) {
    // M = P * V (column-major)
    float PV[16];
    for (int col = 0; col < 4; col++) {
        for (int row = 0; row < 4; row++) {
            float sum = 0.0f;
            for (int k = 0; k < 4; k++) sum += P[k * 4 + row] * V[col * 4 + k];
            PV[col * 4 + row] = sum;
        }
    }
    // VP = diag(960, -540, 1, 1) with col 3 = (960, 540, 0, 1)
    const float cx = PV[0] * w[0] + PV[4] * w[1] + PV[8] * w[2] + PV[12];
    const float cy = PV[1] * w[0] + PV[5] * w[1] + PV[9] * w[2] + PV[13];
    const float cw = PV[3] * w[0] + PV[7] * w[1] + PV[11] * w[2] + PV[15];
    const float sx = (960.0f * cx + 960.0f * cw) / cw;
    const float sy = (-540.0f * cy + 540.0f * cw) / cw;
    *out_ui_x = sx - 960.0f;
    *out_ui_y = 540.0f - sy;
}

static void test_env_parsing(void) {
    assert(hud_smooth_parse_env(NULL) == true);
    assert(hud_smooth_parse_env("") == true);
    assert(hud_smooth_parse_env("1") == true);
    assert(hud_smooth_parse_env("0") == false);
    assert(hud_smooth_parse_env("yes") == true);
}

static void test_static_waypoint_camera_motion(void) {
    float P[16];
    make_persp(P, 1.0f, 16.0f / 9.0f, 0.1f, 1000.0f);

    const float wp[3] = {3.5f, 2.0f, -20.0f};
    HudSmoothTable tab;
    hud_smooth_clear(&tab);
    hud_smooth_record(&tab, 0x1001, 0, 10, wp, 0.0f, 0.0f, false, 0.0f, 0.0f);
    hud_smooth_record(&tab, 0x1001, 0, 11, wp, 0.0f, 0.0f, false, 0.0f, 0.0f);

    // Simulate camera rotating & panning smoothly across Frame T (blend=0.5) and Frame I (exact tick).
    const float yaws[3] = {0.10f, 0.15f, 0.20f};
    const float cam_pos[3][3] = {{0.0f, 1.5f, 0.0f}, {0.5f, 1.5f, -0.25f}, {1.0f, 1.5f, -0.5f}};
    const bool inter[3] = {false, false, true};
    const float blends[3] = {0.5f, 0.5f, 1.0f};

    for (int f = 0; f < 3; f++) {
        float V[16];
        make_yaw_view(V, yaws[f], cam_pos[f]);
        float pos[3];
        hud_smooth_eval_pos(&tab.entries[0], inter[f], blends[f], pos);
        float ui_x = 0.0f, ui_y = 0.0f, ref_x = 0.0f, ref_y = 0.0f;
        assert(hud_smooth_project(V, P, pos, 0.0f, 0.0f, false, 0.0f, 0.0f, &ui_x, &ui_y));
        ref_world_to_ui(V, P, wp, &ref_x, &ref_y);
        check_near(ui_x, ref_x, 1e-3f, "static_wp_ui_x");
        check_near(ui_y, ref_y, 1e-3f, "static_wp_ui_y");
    }
}

static void test_moving_target_and_warp_cut(void) {
    HudSmoothTable tab;
    hud_smooth_clear(&tab);

    const float p0[3] = {10.0f, 2.0f, -15.0f};
    const float p1[3] = {12.0f, 3.0f, -15.0f};  // distance = sqrt(5) ~= 2.236 m <= 4.0 m
    hud_smooth_record(&tab, 0x2001, 0, 1, p0, 0.0f, 0.0f, false, 0.0f, 0.0f);
    hud_smooth_record(&tab, 0x2001, 0, 2, p1, 0.0f, 0.0f, false, 0.0f, 0.0f);
    assert(tab.entries[0].has_prev);

    // 60 FPS Frame T (blend = 0.5)
    float out[3];
    hud_smooth_eval_pos(&tab.entries[0], false, 0.5f, out);
    check_near(out[0], 11.0f, 1e-5f, "60fps_T_x");
    check_near(out[1], 2.5f, 1e-5f, "60fps_T_y");
    check_near(out[2], -15.0f, 1e-5f, "60fps_T_z");

    // 45 FPS Frame T1 (blend = 2/3) and Frame T2 (blend = 1/3)
    hud_smooth_eval_pos(&tab.entries[0], false, 2.0f / 3.0f, out);
    check_near(out[0], 10.0f + 4.0f / 3.0f, 1e-5f, "45fps_T1_x");
    check_near(out[1], 2.0f + 2.0f / 3.0f, 1e-5f, "45fps_T1_y");

    hud_smooth_eval_pos(&tab.entries[0], false, 1.0f / 3.0f, out);
    check_near(out[0], 10.0f + 2.0f / 3.0f, 1e-5f, "45fps_T2_x");
    check_near(out[1], 2.0f + 1.0f / 3.0f, 1e-5f, "45fps_T2_y");

    // Frame I (exact tick)
    hud_smooth_eval_pos(&tab.entries[0], true, 1.0f, out);
    check_near(out[0], p1[0], 1e-5f, "frame_I_x");
    check_near(out[1], p1[1], 1e-5f, "frame_I_y");

    // Warp cut (> 4.0 m in one tick -> snap to cur_world)
    const float p_warp[3] = {20.0f, 3.0f, -15.0f};  // distance = 8.0 m > 4.0 m
    hud_smooth_record(&tab, 0x2001, 0, 3, p_warp, 0.0f, 0.0f, false, 0.0f, 0.0f);
    hud_smooth_eval_pos(&tab.entries[0], false, 0.5f, out);
    check_near(out[0], p_warp[0], 1e-5f, "warp_snap_x");
    check_near(out[1], p_warp[1], 1e-5f, "warp_snap_y");
    check_near(out[2], p_warp[2], 1e-5f, "warp_snap_z");
}

// The capture reticle is one pane for every target. Switching between two Pokemon 2 m apart is no movement.
static void test_subject_change(void) {
    HudSmoothTable tab;
    hud_smooth_clear(&tab);
    const float a0[3] = {10.0f, 1.0f, -15.0f}, a1[3] = {10.2f, 1.0f, -15.0f};
    const float b0[3] = {12.0f, 1.0f, -15.0f}, b1[3] = {12.2f, 1.0f, -15.0f};
    float out[3];
    hud_smooth_record(&tab, 0x2801, 7, 1, a0, 0.0f, 0.0f, false, 0.0f, 0.0f);
    hud_smooth_eval_pos(&tab.entries[0], false, 0.5f, out);
    check_near(out[0], a0[0], 1e-5f, "subject_appears_in_place");
    hud_smooth_record(&tab, 0x2801, 7, 2, a1, 0.0f, 0.0f, false, 0.0f, 0.0f);
    hud_smooth_eval_pos(&tab.entries[0], false, 0.5f, out);
    check_near(out[0], 10.1f, 1e-5f, "subject_same_blends");
    hud_smooth_record(&tab, 0x2801, 9, 3, b0, 0.0f, 0.0f, false, 0.0f, 0.0f);
    hud_smooth_eval_pos(&tab.entries[0], false, 0.5f, out);
    check_near(out[0], b0[0], 1e-5f, "subject_change_snaps");
    hud_smooth_record(&tab, 0x2801, 9, 4, b1, 0.0f, 0.0f, false, 0.0f, 0.0f);
    hud_smooth_eval_pos(&tab.entries[0], false, 0.5f, out);
    check_near(out[0], 12.1f, 1e-5f, "subject_blends_again");
    hud_smooth_record(&tab, 0x2801, 7, 4, a1, 0.0f, 0.0f, false, 0.0f, 0.0f);  // (the same tick, another subject)
    hud_smooth_eval_pos(&tab.entries[0], false, 0.5f, out);
    check_near(out[0], a1[0], 1e-5f, "subject_change_in_tick");
    assert(tab.count == 1);
}

static void test_clamp_and_offset(void) {
    float P[16], V[16];
    const float cam[3] = {0.0f, 0.0f, 0.0f};
    make_persp(P, 1.0f, 16.0f / 9.0f, 0.1f, 1000.0f);
    make_yaw_view(V, 0.0f, cam);

    const float w[3] = {0.0f, 5.0f, -10.0f};
    float raw_x = 0.0f, raw_y = 0.0f;
    assert(hud_smooth_project(V, P, w, 0.0f, 0.0f, false, 0.0f, 0.0f, &raw_x, &raw_y));
    assert(raw_y > 300.0f);

    // Screen offset
    float ox = 0.0f, oy = 0.0f;
    assert(hud_smooth_project(V, P, w, 25.0f, -40.0f, false, 0.0f, 0.0f, &ox, &oy));
    check_near(ox, raw_x + 25.0f, 1e-4f, "offset_x");
    check_near(oy, raw_y - 40.0f, 1e-4f, "offset_y");

    // Y clamp upper bound
    float cx = 0.0f, cy = 0.0f;
    assert(hud_smooth_project(V, P, w, 0.0f, 0.0f, true, -200.0f, 200.0f, &cx, &cy));
    check_near(cy, 200.0f, 1e-5f, "clamp_max_y");

    // Y clamp lower bound
    const float w_low[3] = {0.0f, -5.0f, -10.0f};
    assert(hud_smooth_project(V, P, w_low, 0.0f, 0.0f, true, -200.0f, 200.0f, &cx, &cy));
    check_near(cy, -200.0f, 1e-5f, "clamp_min_y");
}

static void test_behind_camera_and_zero_w(void) {
    float P[16], V[16];
    const float cam[3] = {0.0f, 0.0f, 0.0f};
    make_persp(P, 1.0f, 16.0f / 9.0f, 0.1f, 1000.0f);
    make_yaw_view(V, 0.0f, cam);

    float ui_x = 123.0f, ui_y = 456.0f;
    const float behind[3] = {1.0f, 1.0f, 10.0f};   // +Z is behind camera -> cw < 0
    assert(!hud_smooth_project(V, P, behind, 0.0f, 0.0f, false, 0.0f, 0.0f, &ui_x, &ui_y));
    assert(ui_x == 123.0f && ui_y == 456.0f);

    const float on_plane[3] = {1.0f, 1.0f, 0.0f};  // z == 0 -> cw == 0
    assert(!hud_smooth_project(V, P, on_plane, 0.0f, 0.0f, false, 0.0f, 0.0f, &ui_x, &ui_y));
    assert(ui_x == 123.0f && ui_y == 456.0f);
}

static void test_evict_clear_stale_and_lru(void) {
    HudSmoothTable tab;
    hud_smooth_clear(&tab);
    assert(tab.count == 0);

    // Stale tick gap (last_tick + 1 != tick) -> must NOT blend
    const float a[3] = {0.0f, 0.0f, -10.0f};
    const float b[3] = {1.0f, 0.0f, -10.0f};
    hud_smooth_record(&tab, 0x3001, 0, 5, a, 0.0f, 0.0f, false, 0.0f, 0.0f);
    hud_smooth_record(&tab, 0x3001, 0, 8, b, 0.0f, 0.0f, false, 0.0f, 0.0f);  // gap of 3 ticks
    assert(!tab.entries[0].has_prev);
    float out[3];
    hud_smooth_eval_pos(&tab.entries[0], false, 0.5f, out);
    check_near(out[0], b[0], 1e-5f, "stale_no_blend");

    // Evict specific pane
    assert(hud_smooth_evict(&tab, 0x3001));
    assert(tab.count == 0);
    assert(!hud_smooth_evict(&tab, 0x3001));

    // Fill all 128 slots with ticks 100..227; pane 0x10000 has oldest tick (100)
    for (int i = 0; i < HUD_SMOOTH_MAX; i++) {
        float w[3] = {(float)i, 0.0f, -10.0f};
        hud_smooth_record(&tab, 0x10000ull + (uint64_t)i, 0, 100ull + (uint64_t)i,
                          w, 0.0f, 0.0f, false, 0.0f, 0.0f);
    }
    assert(tab.count == HUD_SMOOTH_MAX);

    // Insert 129th pane -> must evict oldest (0x10000, tick 100)
    hud_smooth_record(&tab, 0x20000ull, 0, 300, b, 0.0f, 0.0f, false, 0.0f, 0.0f);
    assert(tab.count == HUD_SMOOTH_MAX);
    bool found_old = false, found_new = false;
    for (int i = 0; i < HUD_SMOOTH_MAX; i++) {
        if (tab.entries[i].pane == 0x10000ull) found_old = true;
        if (tab.entries[i].pane == 0x20000ull) found_new = true;
    }
    assert(!found_old && found_new);

    // Clear resets everything
    hud_smooth_clear(&tab);
    assert(tab.count == 0);
    for (int i = 0; i < HUD_SMOOTH_MAX; i++) assert(tab.entries[i].pane == 0);
}

int main(void) {
    test_env_parsing();
    test_static_waypoint_camera_motion();
    test_moving_target_and_warp_cut();
    test_subject_change();
    test_clamp_and_offset();
    test_behind_camera_and_zero_w();
    test_evict_clear_stale_and_lru();
    printf("test_hud_smooth: all tests passed\n");
    return 0;
}
