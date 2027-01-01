#ifndef CEUS_VK_POST_FIX_H
#define CEUS_VK_POST_FIX_H

// Pure-C11 helpers for Vulkan post-processing, feedback snapshot validity, and
// FSR 2 / FSR 3 camera-cut detection. Kept free of Vulkan headers so standalone
// unit tests can exercise the exact production logic.

#include <math.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

// ---- Fix 1: Pre-HUD SMAA (CEUS_SMAA_PRE_HUD=1 default, 0 = legacy post-HUD)

static inline int smaa_pre_hud_parse_env(const char *env) {
    if (!env || !*env) return 1;
    return atoi(env) != 0 ? 1 : 0;
}

static inline bool smaa_pre_hud_enabled(void) {
    static _Atomic int cached = -1;
    int v = atomic_load_explicit(&cached, memory_order_relaxed);
    if (v < 0) {
        v = smaa_pre_hud_parse_env(getenv("CEUS_SMAA_PRE_HUD"));
        atomic_store_explicit(&cached, v, memory_order_relaxed);
    }
    return v != 0;
}

static inline bool smaa_can_run_pre_hud(bool smaa_selected, bool taa_active, bool pre_hud_on,
                                        bool opaque_draw, bool presented, bool valid_target,
                                        bool format_supported, uint64_t frame,
                                        uint64_t mv_frame0, uint64_t last_pre_hud_frame) {
    if (!smaa_selected || taa_active || !pre_hud_on) return false;
    if (!opaque_draw || !presented || !valid_target || !format_supported) return false;
    if (mv_frame0 != frame) return false;
    if (last_pre_hud_frame == frame) return false;
    return true;
}

static inline bool smaa_should_run_post_hud(bool smaa_selected, bool taa_active, bool pre_hud_on,
                                            uint64_t frame, uint64_t mv_frame0,
                                            uint64_t last_pre_hud_frame) {
    if (!smaa_selected || taa_active) return false;
    if (!pre_hud_on) return true;
    if (last_pre_hud_frame == frame) return false;
    if (mv_frame0 != frame) return false;
    return true;
}

// ---- Fix 2: 3-state feedback snapshot invalidation

enum {
    VK_SNAP_INVALID = 0,
    VK_SNAP_VALID = 1,
    VK_SNAP_SELF_DIRTY = 2,
};

static inline bool vk_snap_can_reuse(uint8_t state, bool self_write,
                                     uint32_t copy_w, uint32_t copy_h, uint32_t copy_fmt,
                                     uint32_t src_w, uint32_t src_h, uint32_t src_fmt) {
    if (copy_w != src_w || copy_h != src_h || copy_fmt != src_fmt) return false;
    if (state == VK_SNAP_VALID) return true;
    if (state == VK_SNAP_SELF_DIRTY && self_write) return true;
    return false;
}

static inline uint8_t vk_snap_on_invalidate(uint8_t state) {
    (void)state;
    return VK_SNAP_INVALID;
}

static inline uint8_t vk_snap_on_self_write(uint8_t state) {
    return state == VK_SNAP_VALID ? VK_SNAP_SELF_DIRTY : state;
}

// ---- Fix 3: FSR 2 / FSR 3 camera-cut detection (column-major VP matrices matching mv_vp / fsr2_mv.frag)

static inline bool vk_post_inv4(const float m[16], float o[16]) {
    float a[16];
    a[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    a[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    a[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    a[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    a[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    a[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    a[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    a[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    a[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    a[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    a[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    a[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    a[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    a[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    a[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    a[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
    float det = m[0] * a[0] + m[1] * a[4] + m[2] * a[8] + m[3] * a[12];
    if (!isfinite(det) || fabsf(det) < 1e-12f) return false;
    float r = 1.0f / det;
    for (int i = 0; i < 16; i++) {
        o[i] = a[i] * r;
        if (!isfinite(o[i])) return false;
    }
    return true;
}

static inline bool vk_fsr2_cut_detected(const float cur_vp[16], const float prev_vp[16]) {
    if (!cur_vp || !prev_vp) return true;
    for (int i = 0; i < 16; i++) {
        if (!isfinite(cur_vp[i]) || !isfinite(prev_vp[i])) return true;
    }
    // 1. View axis rotation cut (> ~18 deg): w row of column-major P*V is (m[3], m[7], m[11]).
    float la = sqrtf(cur_vp[3] * cur_vp[3] + cur_vp[7] * cur_vp[7] + cur_vp[11] * cur_vp[11]);
    float lb = sqrtf(prev_vp[3] * prev_vp[3] + prev_vp[7] * prev_vp[7] + prev_vp[11] * prev_vp[11]);
    if (la <= 1e-6f || lb <= 1e-6f) return true;
    float dot = (cur_vp[3] * prev_vp[3] + cur_vp[7] * prev_vp[7] + cur_vp[11] * prev_vp[11]) / (la * lb);
    if (dot < 0.95f) return true;

    // 2. FOV / zoom cut (> 5% relative change): y row length is |p11|.
    float p11_cur = sqrtf(cur_vp[1] * cur_vp[1] + cur_vp[5] * cur_vp[5] + cur_vp[9] * cur_vp[9]);
    float p11_prev = sqrtf(prev_vp[1] * prev_vp[1] + prev_vp[5] * prev_vp[5] + prev_vp[9] * prev_vp[9]);
    if (p11_cur <= 1e-6f || p11_prev <= 1e-6f) return true;
    if (fabsf(p11_cur - p11_prev) / p11_prev > 0.05f) return true;

    // 3. Camera eye teleport (> 3.0 world units): in clip space, P*(0,0,0,1)^T = (0,0,p23,0)^T,
    // so inv(P*V)*(0,0,1,0)^T = (eye_x, eye_y, eye_z, 1) / p23 -> column 2 of inv = inv[8..11].
    float ic[16], ip[16];
    if (!vk_post_inv4(cur_vp, ic) || !vk_post_inv4(prev_vp, ip)) return true;
    if (fabsf(ic[11]) <= 1e-7f || fabsf(ip[11]) <= 1e-7f) return true;
    float cx = ic[8] / ic[11], cy = ic[9] / ic[11], cz = ic[10] / ic[11];
    float px = ip[8] / ip[11], py = ip[9] / ip[11], pz = ip[10] / ip[11];
    if (!isfinite(cx) || !isfinite(cy) || !isfinite(cz) ||
        !isfinite(px) || !isfinite(py) || !isfinite(pz))
        return true;
    float dx = cx - px, dy = cy - py, dz = cz - pz;
    if (dx * dx + dy * dy + dz * dz > 9.0f) return true;

    return false;
}

#endif
