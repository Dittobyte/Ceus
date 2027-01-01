// Runtime game-engine performance hooks for Pokémon Legends: Arceus 1.1.1 (auto-installed via GAME_HOOK).
//
// 1. CEUS_PERF_SPIN_YIELD (0|1, default 1):
//    Adds progressive backoff (none -> sched_yield -> 100 us sleep) to boot/loading busy-spin pollers so worker
//    and shader-loader threads get CPU time without starving.
// 2. CEUS_PERF_SHADOW_SKIP (0|1, default 1):
//    On interpolated frames in smooth 45/60 mode, skips redrawing the far shadow cascade (cascade 1) while
//    preserving its previous shadow map and restoring its matching light-view-projection matrix in the constant
//    buffer. Cascade 0 (near) is always redrawn.
// 3. CEUS_GRASS_DENSITY_LOD (0|1|2, default 0):
//    Opt-in distance-based density tiering for grass/small plant patches using the engine's precomputed 4x4
//    dithered instance counts. Off by default so stock visuals are untouched.
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "frame_rate.h"
#include "hook.h"
#include "lab.h"
#include "perf_hooks.h"

// Guest offsets in Arceus 1.1.1 main (MAIN_BASE = 0x7000000000).
#define FN_ARE_SHADERS_LOADED  0x274226cull  // bool are_shaders_loaded(obj): bit 0 of w0
#define FN_LOADING_REQUEUE     0x299de54ull  // void loading_job_requeue(obj)
#define FN_SHADOW_PASS_UPDATE  0x2a09014ull  // void shadow_pass_update(pass, scene_params)
#define FN_GRASS_DRAW_SETUP    0x2b268c8ull  // void terrain_detail_draw_setup(comp)
#define G_VIEW_MANAGER         0x42ef5a8ull  // active views array at +0x60..+0x68 (stride 0x20)
#define G_MAP_JUMP_FLAG        0x42ef5e4ull  // non-zero during map jump / area transition

#define REQUEUE_IDLE_RESET_NS  5000000ull    // 5 ms gap between requeues starts a fresh backoff streak

static _Atomic int g_spin_yield = -1;
static _Atomic int g_shadow_skip = -1;
static _Atomic int g_grass_lod = -1;

static bool spin_yield_enabled(void) {
    int v = atomic_load_explicit(&g_spin_yield, memory_order_relaxed);
    if (v < 0) {
        v = perf_parse_bool_env(getenv("CEUS_PERF_SPIN_YIELD"), true) ? 1 : 0;
        atomic_store_explicit(&g_spin_yield, v, memory_order_relaxed);
    }
    return v != 0;
}

static bool shadow_skip_enabled(void) {
    int v = atomic_load_explicit(&g_shadow_skip, memory_order_relaxed);
    if (v < 0) {
        v = perf_parse_bool_env(getenv("CEUS_PERF_SHADOW_SKIP"), true) ? 1 : 0;
        atomic_store_explicit(&g_shadow_skip, v, memory_order_relaxed);
    }
    return v != 0;
}

static int grass_lod_mode(void) {
    int v = atomic_load_explicit(&g_grass_lod, memory_order_relaxed);
    if (v < 0) {
        v = perf_parse_grass_lod_env(getenv("CEUS_GRASS_DENSITY_LOD"));
        atomic_store_explicit(&g_grass_lod, v, memory_order_relaxed);
    }
    return v;
}

static inline void apply_spin_action(PerfSpinAction act) {
    if (act == PERF_SPIN_YIELD) {
        sched_yield();
    } else if (act == PERF_SPIN_SLEEP) {
        plat_sleep_until_ns(plat_now_ns() + PERF_SPIN_SLEEP_NS);
    }
}

// ---- 1. Boot & loading busy-spin yield hooks
static _Thread_local PerfSpinBackoff tls_shader_backoff;
static _Thread_local PerfSpinBackoff tls_requeue_backoff;
static _Thread_local uint64_t tls_requeue_last_ns;

GAME_HOOK(perf_hook_shaders_loaded, MAIN_BASE + FN_ARE_SHADERS_LOADED) {
    if (!spin_yield_enabled()) {
        __attribute__((musttail)) return perf_hook_shaders_loaded_original(c);
    }
    perf_hook_shaders_loaded_original(c);
    if ((c->x[0] & 1u) != 0) {
        perf_spin_backoff_reset(&tls_shader_backoff);
    } else {
        PerfSpinAction act = perf_spin_backoff_step(&tls_shader_backoff, g_lab_clock != NULL);
        apply_spin_action(act);
    }
}

GAME_HOOK(perf_hook_loading_requeue, MAIN_BASE + FN_LOADING_REQUEUE) {
    if (!spin_yield_enabled()) {
        __attribute__((musttail)) return perf_hook_loading_requeue_original(c);
    }
    perf_hook_loading_requeue_original(c);
    const bool lab_mode = g_lab_clock != NULL;
    if (!lab_mode) {
        uint64_t now = plat_now_ns();
        if (tls_requeue_last_ns && now > tls_requeue_last_ns + REQUEUE_IDLE_RESET_NS) {
            perf_spin_backoff_reset(&tls_requeue_backoff);
        }
        tls_requeue_last_ns = now;
    }
    PerfSpinAction act = perf_spin_backoff_step(&tls_requeue_backoff, lab_mode);
    apply_spin_action(act);
}

// ---- 2. Interpolated-frame far shadow cascade skip
static pthread_mutex_t g_shadow_lock = PTHREAD_MUTEX_INITIALIZER;
static PerfShadowSkipState g_shadow_state;
static uint64_t g_shadow_last_pass;

GAME_HOOK(perf_hook_shadow_update, MAIN_BASE + FN_SHADOW_PASS_UPDATE) {
    if (!shadow_skip_enabled() || !frame_rate_is_smooth()) {
        __attribute__((musttail)) return perf_hook_shadow_update_original(c);
    }
    uint64_t pass = c->x[0];
    perf_hook_shadow_update_original(c);

    if (!pass) return;
    int32_t cascade_count = (int32_t)LD32(pass + 0x3f8);
    if (cascade_count < 2 || cascade_count > 4) return;
    uint64_t views = LD64(pass + 0x3b0);
    uint64_t cb = LD64(pass + 0x3a8);
    if (!views || !cb) return;
    int far_idx = cascade_count - 1;
    uint64_t view_far = LD64(views + (uint64_t)far_idx * 8u);
    if (!view_far) return;

    if (LD8(MAIN_BASE + G_MAP_JUMP_FLAG) || !LD8(view_far + 0x240)) {
        pthread_mutex_lock(&g_shadow_lock);
        perf_shadow_skip_reset(&g_shadow_state);
        g_shadow_last_pass = pass;
        pthread_mutex_unlock(&g_shadow_lock);
        return;
    }

    uint64_t mat_off = 0xa4u + (uint64_t)far_idx * 0x40u;
    float cur_mat[16];
    memcpy(cur_mat, (const void *)(uintptr_t)(cb + mat_off), sizeof cur_mat);

    float restored_mat[16];
    bool do_skip = false;
    pthread_mutex_lock(&g_shadow_lock);
    if (pass != g_shadow_last_pass) {
        perf_shadow_skip_reset(&g_shadow_state);
        g_shadow_last_pass = pass;
    }
    if (perf_shadow_skip_decide(&g_shadow_state, true, frame_rate_is_inter_frame(), far_idx, cur_mat)) {
        memcpy(restored_mat, g_shadow_state.saved_mat, sizeof restored_mat);
        do_skip = true;
    }
    pthread_mutex_unlock(&g_shadow_lock);

    if (do_skip) {
        // Clear the farthest cascade's enabled flag so RenderWorker skips clearing and drawing its layer,
        // and restore its constant-buffer matrix so shadow sampling matches the preserved map.
        ST8(view_far + 0x240, 0);
        memcpy((void *)(uintptr_t)(cb + mat_off), restored_mat, sizeof restored_mat);
    }
}

// ---- 3. Opt-in distance grass/plant density LOD
static bool read_active_camera_pos(float out_pos[3]) {
    uint64_t vm = LD64(MAIN_BASE + G_VIEW_MANAGER);
    if (!vm) return false;
    uint64_t beg = LD64(vm + 0x60);
    uint64_t end = LD64(vm + 0x68);
    if (!beg || end <= beg || end - beg > 0x4000) return false;
    for (uint64_t p = beg; p < end; p += 0x20) {
        uint64_t view = LD64(p);
        if (!view) continue;
        if (LD32(view + 0x10) != 0) continue;  // perspective 3D camera only
        float pos[3];
        memcpy(pos, (const void *)(uintptr_t)(view + 0x40), sizeof pos);
        if (isfinite(pos[0]) && isfinite(pos[1]) && isfinite(pos[2])) {
            out_pos[0] = pos[0];
            out_pos[1] = pos[1];
            out_pos[2] = pos[2];
            return true;
        }
    }
    return false;
}

GAME_HOOK(perf_hook_grass_draw_setup, MAIN_BASE + FN_GRASS_DRAW_SETUP) {
    const int mode = grass_lod_mode();
    if (mode <= 0) {
        __attribute__((musttail)) return perf_hook_grass_draw_setup_original(c);
    }
    uint64_t comp = c->x[0];
    perf_hook_grass_draw_setup_original(c);

    if (!comp || LD32(comp + 0x1f8) != 4) return;
    uint64_t holder = LD64(comp + 0x200);
    if (!holder) return;
    uint64_t patch = LD64(holder + 0x58);
    uint64_t mesh_obj = LD64(holder + 0x60);
    if (!patch || !mesh_obj) return;

    float cam[3];
    if (!read_active_camera_pos(cam)) return;

    float bmin[4], bmax[4];
    memcpy(bmin, (const void *)(uintptr_t)(patch + 0x8d0), sizeof bmin);
    memcpy(bmax, (const void *)(uintptr_t)(patch + 0x8e0), sizeof bmax);
    if (!isfinite(bmin[0]) || !isfinite(bmin[2]) || !isfinite(bmax[0]) || !isfinite(bmax[2])) return;

    float cx = 0.5f * (bmin[0] + bmax[0]);
    float cz = 0.5f * (bmin[2] + bmax[2]);
    float dx = cx - cam[0];
    float dz = cz - cam[2];
    float dist_m = sqrtf(dx * dx + dz * dz);

    int tier = perf_grass_tier(mode, dist_m);
    if (tier >= PERF_GRASS_TIER_FULL) return;

    // Read precomputed dithered count without mutating the patch struct (race-free).
    uint32_t full_cnt = LD32(patch + 0x878);
    uint32_t tier_cnt = LD32(patch + 0x868 + (uint64_t)tier * 4u);
    if (tier_cnt > full_cnt) tier_cnt = full_cnt;
    if (tier_cnt == full_cnt) return;

    uint64_t sub_list = LD64(mesh_obj + 0x90);
    if (!sub_list) return;
    uint64_t grp_beg = LD64(sub_list + 0x58);
    uint64_t grp_end = LD64(sub_list + 0x60);
    if (!grp_beg || grp_end <= grp_beg || grp_end - grp_beg > 0x10000) return;
    for (uint64_t g = grp_beg; g < grp_end; g += 8) {
        uint64_t grp = LD64(g);
        if (!grp) continue;
        uint64_t it_beg = LD64(grp + 0x78);
        uint64_t it_end = LD64(grp + 0x80);
        if (!it_beg || it_end <= it_beg || it_end - it_beg > 0x10000) continue;
        for (uint64_t it = it_beg; it < it_end; it += 8) {
            uint64_t draw_item = LD64(it);
            if (draw_item) ST32(draw_item + 0x124, tier_cnt);
        }
    }
}
