// Frame rate controller for the 45 and 60 modes (CEUS_SMOOTH60=45/1) and step-2 diagnostics (CEUS_SMOOTH60_LOG=1).
//
// The world always runs 30 ticks a second. The game loop runs once per picture: frame T is a world tick (all clock slots
// unchanged), frame I an extra picture (clock slot 1 delta zeroed at main+0x296adc8 so world jobs/components pause while
// slot 0 still draws). 60 mode draws T I, 45 mode T T I. Every picture is blended to its own time between two ticks.
// When the PC falls behind, frame I is dropped rather than frame T, and T is never started ahead of its slot.
// Without CEUS_SMOOTH60=1 (and CEUS_SMOOTH60_LOG=1), no hooks are installed and behavior matches 30 mode identically.
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "frame_rate.h"
#include "hle.h"
#include "hud_smooth.h"
#include "nvn/output_scale.h"
#include "nvn/pace.h"
#include "settings.h"
#ifndef FRAME_RATE_TEST
#include "gamelib.h"
#include "hook.h"
#endif

#define VSYNC_NS         16666667ull
#define STEP_60TH        (FRAME_UNITS_PER_SECOND / 60)
#define TICK_NS          CEUS_FRAME_NS  // 33,333,334 ns (30 Hz world tick)
#define BUILD_111        "-AEE8F150DDA1B5A8"

// Guest offsets in Arceus 1.1.1 main (MAIN_BASE = 0x7000000000).
#define FN_JOB_GRAPH     0x296adc8ull  // JobScheduler_run_frame(sched, ctx = &{clock, 0})
#define FN_SEQ_JOB       0x0c8ee14ull  // GameManager sequencer (pads, UI, processes)
#define FN_PHYS_STEP     0x2af25b4ull  // PhysicsWorld_step(world, float dt in s0)
#define FN_RENDER_JOB    0x29d9130ull  // render job
#define FN_UI2D_STEP     0x2b433bcull  // 2D layout animation step
#define FN_VFX_STEP      0x2b8fe98ull  // particle/effect step
#define FN_COMP_UPD      0x294ddd4ull  // ComponentList_update(list, ctx)
#define FN_COMP_LATE     0x294e5f4ull  // ComponentList_late_update(list, ctx)
#define FN_COMP_GET_SLOT 0x077f6fcull  // default Component2::get_slot -> [x0 + 0x1a0]
// Step 3 render-pass & UI hooks:
#define FN_MAIN_SCENE    0x29fa554ull  // main_scene_update (WaterCurrentTime += 1/30)
#define FN_SKY_CONSTS    0x29bfdacull  // sky pass constants (stars +5dc/+614, clouds +64c/+650)
#define FN_LIGHT_CONSTS  0x29bd304ull  // global light constants (exposure TMChangeSpeed +7c4)
#define FN_POST_UPDATE   0x29b2420ull  // post effects (flash dimming globals 4181020..4181028)
#define FN_NOISE_UPDATE  0x29d5d68ull  // screen noise delay (+f0) and return speed (+f8)
#define FN_DYNRES_STEP   0x0cc35a4ull  // game dynamic resolution budget (renderer+0x158 vs 33.33 ms)
#define FN_STATUS_CHART  0x13c0f40ull  // status screen chart draw_commit (runs in slot 1)
#define FN_STATUS_DTOR   0x13c77e8ull  // ~ui_view_status_top_00 (clears cached chart pointer)
#define VT_STATUS_TOP    0x4115258ull  // ui_view_status_top_00::vtable
// Step 4 camera smoothing hooks:
#define FN_GFX_CAM_LATE  0x2994a44ull  // GraphicsCamera::LateUpdate (slot 0, pushes 0xd0 view)
#define FN_GFX_CAM_PUSH  0x2994ad8ull  // GraphicsCamera::LateUpdate secondary thunk (+0x48)
#define FN_FLD_CAM_UPD   0x193afbcull  // FieldCameraComponent::Update (slot 3, pushes 0xd0 view)
#define FN_FLD_CAM_PUSH  0x194bfc0ull  // FieldCameraComponentBase_update_and_push
#define FN_FLD_CAM_GFX   0x194b9b4ull  // FieldCameraComponentBase_get_gfx_camera
#define FN_CAM_TURN      0x193d16cull  // FieldCameraComponent: the right stick turns the camera, once a tick
#define FN_CAM_PLACE     0x193e7c0ull  // FieldCameraComponent: pivot, height and distance for a yaw (s0) and its tilt
// Step 5 object & skeleton/bone smoothing hooks:
#define FN_MESH_SET_MAT  0x2a3781cull  // mesh_set_world_matrix(mesh, mat4x4*) -> scale+f0, quat+100, pos+110
#define FN_SKEL_UPDATE   0x2a6ba60ull  // skeleton_update_and_upload(skeleton) -> bones at [skel+0x2a8]
#define FN_SKEL_DTOR     0x29ab84cull  // ~SkeletonComponent (evicts cached skeleton before destruction)
// Step 5c VFX camera & emitter smoothing hooks:
#define FN_VFX_VIEW_INIT 0x2b94d28ull  // VFX view table setup (creates 2b975ac jobs in slot 1 by oversight)
#define FN_VFX_VIEW_UPD  0x2b975acull  // VFX ViewParam copy from g_view_manager (must run in slot 0)
#define FN_VFX_COMP_LATE 0x2b924acull  // EffectComponent::LateUpdate (slot 0, calls 2b91034 + 1667f0)
#define FN_VFX_COMP_XFM  0x2b91034ull  // EffectComponent world/bone transform builder
#define FN_VFX_CALC      0x01837d0ull  // nn::vfx group step(system, group, float 60ths in s0), only called by FN_VFX_STEP
#define FN_VFX_SET_MAT   0x01667f0ull  // nn::vfx::EmitterSet::SetMatrix(emitter_set, mat4x4*)
#define FN_SKEL_GET_BONE 0x2a6962cull  // Skeleton::GetBoneMatrix(skel, bone_idx) -> ptr into [skel+0x2a8]
// Step 5d world-projected 2D HUD icon smoothing hooks:
#define FN_WORLD_TO_SCREEN 0x1732ce8ull  // WorldToScreen(vec3* wpos) -> v0={sx, sy, sz, 0}
#define FN_QICON_UPD       0x13614b4ull  // QIconView icon update (waypoints, requests, pins, satchels)
#define FN_FABH_POS        0x13693e4ull  // FabhView prompt position update (Investigate/Talk)
#define FN_FABH_FIND_VIEW  0x136fe3cull  // FabhView lookup by name hash
#define FN_ENEMY_PLATE_UPD 0x1332d1cull  // EnemyNSPlateView / EnemyVisilancePlateView update
#define FN_MSGPOP_POS      0x1344e20ull  // PopupMessageView floating speech popup position
#define FN_BATTLE_HUD_POS1 0x10d8a60ull  // battle_top_02 target plate position
#define FN_BATTLE_HUD_POS2 0x10da1f0ull  // battle_top_03 target plate position
#define FN_RETICLE_POS     0x247e4dcull  // capture reticle(view, vec3* screen): places pane_N_lock, the brackets
#define FN_RETICLE_LV_POS  0x247e530ull  // the same for pane_N_difficulty, its second part
#define FN_PANE_DTOR       0x01429fcull  // nn::ui2d::Pane destructor / Finalize
#define FN_VIEW_FIND       0x2a11e64ull  // ViewManager::FindView(vm, &hash)
#define STR_FABH_VIEW      0x37d530full  // "FabhView"
#define HASH_FABH_VIEW     0x7f7e4efd5cc9936bull
#define HASH_MAIN_VIEW     0x6723799257d05608ull
#define HASH_MSGPOP_PANE   0x080a8e808288e407ull
#define HASH_BATTLE_HUD2   0x1ac9ca5b52f44cccull
// CSV-only (CEUS_SMOOTH60_CSV) player mesh/skeleton identity observers:
#define FN_MODEL_LATE    0x2997c94ull  // model_update_lod_mesh (slot 0)
#define FN_SKEL_LATE     0x29abf80ull  // skeleton_component_late_update (slot 0)
#define FN_GET_PLAYER    0x0d90bd0ull  // field active player getter
#define G_GAME_MANAGER   0x42a7000ull
#define VT_FIELD_PROC    0x4155a10ull
#define VT_PLAYER_CTRL   0x413d710ull

#define VT_CLOCK         0x4171538ull  // clock vtable (slots at +8+16*slot, delta_ns at +16+16*slot)
#define G_MAP_JUMP_FLAG  0x42ef5e4ull  // g_map_jump_active (byte)
#define FN_WIND_UPDATE   0x2a0ca7cull
#define G_RENDERER       0x42ef568ull  // g_renderer (gpu time at +0x158)
#define G_VIEW_MANAGER   0x42ef5a8ull  // g_view_manager (active views at +0x60, handle map at +0x100)
#define STR_WATER_TIME   0x3982a28ull  // "WaterCurrentTime"
#define HASH_WATER_TIME  0x01e7bc05d43fbcf4ull
#define G_FLASH_UP       0x4181020ull  // float flash_dim_step_up
#define G_FLASH_DOWN     0x4181024ull  // float flash_dim_step_down
#define G_FLASH_HOLD     0x4181028ull  // int32 flash_dim_hold_frames

static _Atomic int g_mode = -1;     // index into k_rates: 0 = 30 mode (cached once at start)
static _Atomic int g_log = -1;      // 0 = off, 1 = 10 s counter log (CEUS_SMOOTH60_LOG=1)
static _Atomic int g_no_drop = -1;  // 1 = never drop frame I (CEUS_SMOOTH60_NO_DROP=1, for screenshot bursts)

// ---- The schedule: which pictures are drawn, when, and what game time each one shows
typedef struct {
    int fps;
    int step;            // game time from one picture to the next (1/180 s)
    int vsyncs;          // what the game is told (frame_rate_vsyncs)
    uint64_t period_ns;
    uint64_t slack_ns;   // about half a period. Less than this until the next tick: frame I is left out.
                         // A picture later than this: pace_present starts over from it.
    uint64_t stall_ns;   // a tick later than this was a stall: the world goes on from here and doesn't catch up
    bool exact_after_drop;  // the tick after a dropped frame I is drawn as it is, not blended
} Rate;

// stall_ns must be longer than the lateness that adds up before the next frame I can be dropped, or a slow PC would play
// in slow motion: up to 25 ms in 60 mode, and 33.4 in 45, where two ticks follow each other without a frame I.
static const Rate k_rates[] = {
    {30, 6, CEUS_VSYNCS_PER_FRAME, CEUS_FRAME_NS, 8000000, 30000000, false},
    {45, 4, 1, 22222223, 11000000, 40000000, false},
    {60, 3, 1, VSYNC_NS, 8000000, 30000000, true},
};

typedef struct {
    int pos;            // game time of the last picture minus that of the newest tick (1/180 s, never above 0)
    uint64_t tick_due;  // when the next tick should start
} Schedule;

typedef struct {
    bool tick, dropped;
    int step;             // (frame_rate_step_units)
    float blend;          // (frame_rate_blend)
    uint64_t wait_until;  // a tick that took the place of a dropped frame I may be early: start it then
} Picture;

// The next picture. Its time goes on by one step, and where that is past the newest tick, the world has to tick first:
// 60 mode shows 1/2 (tick), 1 (extra), 45 mode 2/3 (tick), 1/3 (tick), 1 (extra).
static Picture schedule_next(const Rate *r, Schedule *s, uint64_t now, bool no_drop) {
    Picture p = {.step = r->step};
    s->pos += r->step;
    if (s->pos <= 0 && !no_drop && s->tick_due && now + r->slack_ns >= s->tick_due) {
        // Behind schedule: leave out this one frame I, so the game's speed stays right. Nothing else slows down:
        // the next frame I is tried again at once. Waits if early, so the world never exceeds 30 Hz.
        p.dropped = true;
        p.step += r->step;
        s->pos += r->step;
        if (now < s->tick_due) p.wait_until = s->tick_due;
    }
    if (s->pos > 0) {
        p.tick = true;
        s->pos -= FRAME_TICK_UNITS;
    }
    p.blend = p.dropped && r->exact_after_drop ? 1.0f : (float)(FRAME_TICK_UNITS + s->pos) / FRAME_TICK_UNITS;
    return p;
}

// A tick starts now: sets when the next one is due, one or two pictures later.
static void schedule_tick(const Rate *r, Schedule *s, uint64_t now) {
    uint64_t gap = r->period_ns;
    for (int pos = s->pos + r->step; pos <= 0; pos += r->step) gap += r->period_ns;
    // Re-anchor on first tick, after a stall, or on startup pipeline fill (> 2 ms early).
    if (!s->tick_due || now > s->tick_due + r->stall_ns || now + 2000000ull < s->tick_due)
        s->tick_due = now + gap;
    else
        s->tick_due += gap;
}

#ifndef FRAME_RATE_TEST
static bool frame_rate_hooks_supported(void) {
#if defined(__x86_64__) && (defined(_WIN32) || defined(__linux__))
    return true;
#else
    return false;
#endif
}
#endif

int frame_rate_wanted(void) {
#ifndef FRAME_RATE_TEST
    if (!frame_rate_hooks_supported()) return 30;
    settings_load();
#endif
    const char *e = getenv("CEUS_SMOOTH60");
    if (e && *e) {
        if (!strcmp(e, "1")) return 60;
        if (!strcmp(e, "45")) return 45;
        if (!strcmp(e, "0")) return 30;
    }
    return g_settings.frame_rate == 60 || g_settings.frame_rate == 45 ? g_settings.frame_rate : 30;
}

static void init_env(void) {
    if (atomic_load_explicit(&g_mode, memory_order_relaxed) < 0) {
        const int fps = frame_rate_wanted();
        atomic_store_explicit(&g_mode, fps == 60 ? 2 : fps == 45 ? 1 : 0, memory_order_relaxed);
    }
    if (atomic_load_explicit(&g_log, memory_order_relaxed) < 0) {
        const char *e = getenv("CEUS_SMOOTH60_LOG");
        atomic_store_explicit(&g_log, (e && !strcmp(e, "1")) ? 1 : 0, memory_order_relaxed);
    }
    if (atomic_load_explicit(&g_no_drop, memory_order_relaxed) < 0) {
        const char *e = getenv("CEUS_SMOOTH60_NO_DROP");
        atomic_store_explicit(&g_no_drop, (e && !strcmp(e, "1")) ? 1 : 0, memory_order_relaxed);
    }
}

static const Rate *rate(void) {
    init_env();
    return &k_rates[atomic_load_explicit(&g_mode, memory_order_relaxed)];
}
bool frame_rate_is_smooth(void) { return rate() != k_rates; }
int frame_rate_vsyncs(void) { return rate()->vsyncs; }
uint64_t frame_rate_period_ns(void) { return rate()->period_ns; }

// CEUS_SHOT_AT is sorted. Leave the renderer's own cursor untouched.
static bool wind_shot_due(const char **next, uint64_t frame) {
    while (*next && **next) {
        char *end;
        uint64_t at = strtoull(*next, &end, 10);
        if (end == *next || (*end && *end != ',')) break;
        if (at >= frame) return at == frame;
        *next = *end ? end + 1 : end;
    }
    return false;
}

static double wind_previous(double now, double previous, bool capture, int fps) {
    return capture ? now - 1. / fps : previous;
}

#ifdef FRAME_RATE_TEST
void test_capture_wind(void) {
    const char *next = "3,4,5,90";
    for (int i = 1; i <= 91; i++) {
        bool capture = wind_shot_due(&next, i);
        if (capture != ((i >= 3 && i <= 5) || i == 90)) abort();
        for (int fps = 30; fps <= 60; fps += 15) {
            double now = 1000. + .229 * i, last = now - .229;
            double prev = wind_previous(now, last, capture, fps);
            if (capture ? fabs(now - prev - 1. / fps) > 1e-10 : prev != last) abort();
        }
    }
}
#endif

// Phase state (written only on the game main-loop thread inside hook_job_graph; atomics read by worker threads).
static _Atomic bool g_in_inter;
static _Atomic bool g_last_dropped_i;
static _Atomic int g_step = FRAME_TICK_UNITS;
static _Atomic float g_blend = 1.0f;
static uint64_t g_pace_slot, g_pace_due;
#ifndef FRAME_RATE_TEST
static Schedule g_schedule;
#endif

float frame_rate_blend(void) { return atomic_load_explicit(&g_blend, memory_order_acquire); }
int frame_rate_step_units(void) { return atomic_load_explicit(&g_step, memory_order_acquire); }

#ifndef FRAME_RATE_TEST
// Private guest-memory clocks/contexts for 2b8fe98 (effects) and 2b433bc (2D layouts), plus scratch for water param.
typedef struct {
    struct {
        uint64_t clock[10];  // vt + 4x{0, ns}
        uint64_t ctx[2];     // {&clock, 0}
    } one, two, sixtieth;    // one picture, two (after a dropped frame I), 1/60 s (effects in 45 mode)
    uint64_t water_key[4]; // {HASH_WATER_TIME, STR_WATER_TIME, 0x1f, 0}
    uint64_t fabh_key[4];  // {HASH_FABH_VIEW, STR_FABH_VIEW, 8, 0}
    uint64_t main_view_hash;
    float water_val;
    uint32_t _pad;
} Smooth60GuestMem;

static Smooth60GuestMem *g_guest_mem;
static _Atomic uint64_t g_status_chart_obj, g_status_chart_tick;

static void clock_init(uint64_t clock[10], uint64_t ctx[2], uint64_t ns) {
    clock[0] = MAIN_BASE + VT_CLOCK;
    for (int i = 0; i < 4; i++) clock[2 + i * 2] = ns;
    ctx[0] = (uint64_t)(uintptr_t)clock;
}

static Smooth60GuestMem *ensure_guest_mem(void) {
    if (g_guest_mem) return g_guest_mem;
    Smooth60GuestMem *m = (Smooth60GuestMem *)hle_alloc(sizeof *m);
    if (!m) return NULL;
    memset(m, 0, sizeof *m);
    clock_init(m->one.clock, m->one.ctx, rate()->period_ns);  // (60 mode: >= 16,666,666 so particles never freeze)
    clock_init(m->two.clock, m->two.ctx, rate()->period_ns * 2);
    clock_init(m->sixtieth.clock, m->sixtieth.ctx, VSYNC_NS);
    m->main_view_hash = HASH_MAIN_VIEW;
    g_guest_mem = m;
    return m;
}
#endif

bool frame_rate_is_inter_frame(void) { return atomic_load_explicit(&g_in_inter, memory_order_acquire); }

// Counters (ticks/inter/dropped always kept when hooked; function counters only when CEUS_SMOOTH60_LOG=1).
static _Atomic uint64_t g_ticks, g_inter_frames, g_dropped_i;
static _Atomic uint64_t g_cnt_c8ee14, g_cnt_2af25b4, g_cnt_phys_ns;
static _Atomic uint64_t g_cnt_29d9130, g_cnt_2b433bc, g_cnt_2b8fe98;
static _Atomic uint32_t g_log_water_bits, g_log_cloud_bits, g_log_star_bits, g_log_exp_bits;
static _Atomic uint64_t g_cam_mix_cnt, g_cam_cut_cnt;
static _Atomic uint64_t g_obj_mix_cnt, g_obj_cut_cnt;
static _Atomic uint64_t g_skel_mix_cnt, g_skel_cut_cnt;
static _Atomic uint64_t g_vfx_view_cnt, g_emit_mix_cnt, g_emit_cut_cnt;

// Developer-only per-drawn-frame CSV (CEUS_SMOOTH60_CSV=<path>); NULL when off (zero runtime cost).
typedef struct {
    bool inter;
    bool drop;
    float blend;
    float cam_pos[3], cam_fwd[3];
    float player_pos[3], bone_pos[3];
    float vfx_cam_pos[3];
} CsvSample;

#define CSV_FIFO_CAP 16
static FILE *g_csv_fp;
static pthread_mutex_t g_csv_lock = PTHREAD_MUTEX_INITIALIZER;
static CsvSample g_csv_cur;
static CsvSample g_csv_fifo[CSV_FIFO_CAP];
static int g_csv_head, g_csv_count;
static uint64_t g_csv_rows;
#ifndef FRAME_RATE_TEST
static int g_csv_tail;
static uint64_t g_csv_player_obj;
static _Atomic uint64_t g_csv_player_mesh, g_csv_player_skel;
static int g_csv_bone_idx = -1;

static void csv_record_cam(const uint8_t view[0xd0]) {
    if (!g_csv_fp) return;
    uint32_t pt;
    memcpy(&pt, view + 0x10, 4);
    if (pt != 0) return;  // perspective 3D camera only
    float p[3], V[16];
    memcpy(p, view + 0x40, 12);
    memcpy(V, view + 0x50, 64);
    // Forward vector is -Z in view space = negated row 2 of V = (-V[2], -V[6], -V[10]).
    pthread_mutex_lock(&g_csv_lock);
    g_csv_cur.cam_pos[0] = p[0]; g_csv_cur.cam_pos[1] = p[1]; g_csv_cur.cam_pos[2] = p[2];
    g_csv_cur.cam_fwd[0] = -V[2]; g_csv_cur.cam_fwd[1] = -V[6]; g_csv_cur.cam_fwd[2] = -V[10];
    pthread_mutex_unlock(&g_csv_lock);
}

static void csv_record_player_pos(const float p[3]) {
    if (!g_csv_fp) return;
    pthread_mutex_lock(&g_csv_lock);
    g_csv_cur.player_pos[0] = p[0]; g_csv_cur.player_pos[1] = p[1]; g_csv_cur.player_pos[2] = p[2];
    pthread_mutex_unlock(&g_csv_lock);
}

static void csv_record_bone(const float *bone_mats, uint32_t nbones) {
    if (!g_csv_fp || !bone_mats || nbones == 0) return;
    // Track a foot/limb bone (index 10 if available, else last bone) in model space (col 3 = translation).
    uint32_t idx = (g_csv_bone_idx >= 0 && (uint32_t)g_csv_bone_idx < nbones)
                       ? (uint32_t)g_csv_bone_idx
                       : (nbones > 10 ? 10u : nbones - 1u);
    const float *m = bone_mats + idx * 16;
    pthread_mutex_lock(&g_csv_lock);
    g_csv_cur.bone_pos[0] = m[12]; g_csv_cur.bone_pos[1] = m[13]; g_csv_cur.bone_pos[2] = m[14];
    pthread_mutex_unlock(&g_csv_lock);
}

static void csv_record_vfx_cam(const float p[3]) {
    if (!g_csv_fp) return;
    pthread_mutex_lock(&g_csv_lock);
    g_csv_cur.vfx_cam_pos[0] = p[0]; g_csv_cur.vfx_cam_pos[1] = p[1]; g_csv_cur.vfx_cam_pos[2] = p[2];
    pthread_mutex_unlock(&g_csv_lock);
}

// Snapshot this rendered frame's exact phase & drawn transforms at the end of render job 29d9130,
// so pace_present() on the present thread emits the exact matching frame without 1-frame pipeline shift.
static void csv_push_frame(void) {
    if (!g_csv_fp) return;
    pthread_mutex_lock(&g_csv_lock);
    CsvSample s = g_csv_cur;
    s.inter = atomic_load_explicit(&g_in_inter, memory_order_acquire);
    s.drop = atomic_load_explicit(&g_last_dropped_i, memory_order_acquire);
    s.blend = frame_rate_blend();
    if (g_csv_count == CSV_FIFO_CAP) {
        g_csv_head = (g_csv_head + 1) % CSV_FIFO_CAP;
        g_csv_count--;
    }
    g_csv_fifo[g_csv_tail] = s;
    g_csv_tail = (g_csv_tail + 1) % CSV_FIFO_CAP;
    g_csv_count++;
    pthread_mutex_unlock(&g_csv_lock);
}
#endif

static void csv_emit_frame(uint64_t frame) {
    if (!g_csv_fp) return;
    pthread_mutex_lock(&g_csv_lock);
    CsvSample s;
    if (g_csv_count > 0) {
        s = g_csv_fifo[g_csv_head];
        g_csv_head = (g_csv_head + 1) % CSV_FIFO_CAP;
        g_csv_count--;
    } else {
        s = g_csv_cur;
        s.inter = atomic_load_explicit(&g_in_inter, memory_order_acquire);
        s.drop = atomic_load_explicit(&g_last_dropped_i, memory_order_acquire);
        s.blend = frame_rate_blend();
    }
    fprintf(g_csv_fp, "%llu,%c,%d,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.3f\n",
            (unsigned long long)frame, s.inter ? 'I' : 'T', s.drop ? 1 : 0,
            s.cam_pos[0], s.cam_pos[1], s.cam_pos[2],
            s.cam_fwd[0], s.cam_fwd[1], s.cam_fwd[2],
            s.player_pos[0], s.player_pos[1], s.player_pos[2],
            s.bone_pos[0], s.bone_pos[1], s.bone_pos[2],
            s.vfx_cam_pos[0], s.vfx_cam_pos[1], s.vfx_cam_pos[2], s.blend);
    if ((++g_csv_rows & 31) == 0) fflush(g_csv_fp);
    pthread_mutex_unlock(&g_csv_lock);
}

// ---- Step 4: Camera view smoothing (0xd0-byte View in g_view_manager)
// View layout: +0x00 win[4], +0x10 proj_type (0=persp,1=ortho), +0x14 near, +0x18 far, +0x1c fovy, +0x20 aspect,
// +0x24 ortho[4], +0x40 cam_pos[4], +0x50 V[16] (col-major), +0x90 P[16] (col-major); +0xd0 cam_handle (outside 0xd0).
#ifndef FRAME_RATE_TEST
#define MAX_CAM_VIEWS 16
typedef struct {
    uint64_t view_addr;
    uint64_t cam_handle;
    uint64_t last_tick;
    uint8_t prev[0xd0];
    uint8_t cur[0xd0];
    bool has_prev;
    bool mixed_active;
} CamViewState;

static CamViewState g_cam_views[MAX_CAM_VIEWS];
static int g_cam_view_cnt;
static pthread_mutex_t g_cam_lock = PTHREAD_MUTEX_INITIALIZER;
static bool g_cam_rt_checked;

// Convert upper-left 3x3 of column-major 4x4 matrix V (m(r,c) = V[c*4+r]) to unit quaternion (x,y,z,w).
static void view_mat3_to_quat(const float V[16], float q[4]) {
    float m00 = V[0], m10 = V[1], m20 = V[2];
    float m01 = V[4], m11 = V[5], m21 = V[6];
    float m02 = V[8], m12 = V[9], m22 = V[10];
    float tr = m00 + m11 + m22;
    if (tr > 0.0f) {
        float s = sqrtf(tr + 1.0f) * 2.0f;
        q[3] = 0.25f * s;
        q[0] = (m21 - m12) / s;
        q[1] = (m02 - m20) / s;
        q[2] = (m10 - m01) / s;
    } else if (m00 > m11 && m00 > m22) {
        float s = sqrtf(1.0f + m00 - m11 - m22) * 2.0f;
        q[3] = (m21 - m12) / s;
        q[0] = 0.25f * s;
        q[1] = (m01 + m10) / s;
        q[2] = (m02 + m20) / s;
    } else if (m11 > m22) {
        float s = sqrtf(1.0f + m11 - m00 - m22) * 2.0f;
        q[3] = (m02 - m20) / s;
        q[0] = (m01 + m10) / s;
        q[1] = 0.25f * s;
        q[2] = (m12 + m21) / s;
    } else {
        float s = sqrtf(1.0f + m22 - m00 - m11) * 2.0f;
        q[3] = (m10 - m01) / s;
        q[0] = (m02 + m20) / s;
        q[1] = (m12 + m21) / s;
        q[2] = 0.25f * s;
    }
    float len = sqrtf(q[0]*q[0] + q[1]*q[1] + q[2]*q[2] + q[3]*q[3]);
    if (len > 1e-12f) { float inv = 1.0f / len; for (int i = 0; i < 4; i++) q[i] *= inv; }
}

// Rebuild column-major view matrix V from unit quaternion q (representing upper 3x3 of V) and world cam_pos.
static void quat_pos_to_view(const float q[4], const float pos[3], float V[16]) {
    float x = q[0], y = q[1], z = q[2], w = q[3];
    float xx = x*x, yy = y*y, zz = z*z;
    float xy = x*y, xz = x*z, yz = y*z;
    float wx = w*x, wy = w*y, wz = w*z;
    float m00 = 1.0f - 2.0f*(yy + zz), m01 = 2.0f*(xy - wz),        m02 = 2.0f*(xz + wy);
    float m10 = 2.0f*(xy + wz),        m11 = 1.0f - 2.0f*(xx + zz), m12 = 2.0f*(yz - wx);
    float m20 = 2.0f*(xz - wy),        m21 = 2.0f*(yz + wx),        m22 = 1.0f - 2.0f*(xx + yy);
    V[0] = m00; V[1] = m10; V[2]  = m20; V[3]  = 0.0f;
    V[4] = m01; V[5] = m11; V[6]  = m21; V[7]  = 0.0f;
    V[8] = m02; V[9] = m12; V[10] = m22; V[11] = 0.0f;
    V[12] = -(m00*pos[0] + m01*pos[1] + m02*pos[2]);
    V[13] = -(m10*pos[0] + m11*pos[1] + m12*pos[2]);
    V[14] = -(m20*pos[0] + m21*pos[1] + m22*pos[2]);
    V[15] = 1.0f;
}

// a at weight 0, b at weight 1.
static inline float mix(float a, float b, float w) { return (1.0f - w) * a + w * b; }

static bool mix_view(const uint8_t prev[0xd0], const uint8_t cur[0xd0], float w, uint8_t out[0xd0]) {
    uint32_t pt0, pt1;
    memcpy(&pt0, prev + 0x10, 4);
    memcpy(&pt1, cur + 0x10, 4);
    if (pt0 != pt1 || pt1 != 0) return false;  // only mix perspective 3D views; cut on mode switch
    float near0, far0, fovy0, asp0, near1, far1, fovy1, asp1;
    memcpy(&near0, prev + 0x14, 4); memcpy(&far0, prev + 0x18, 4);
    memcpy(&fovy0, prev + 0x1c, 4); memcpy(&asp0, prev + 0x20, 4);
    memcpy(&near1, cur  + 0x14, 4); memcpy(&far1, cur  + 0x18, 4);
    memcpy(&fovy1, cur  + 0x1c, 4); memcpy(&asp1, cur  + 0x20, 4);
    if (fabsf(fovy1 - fovy0) > 0.01f || fabsf(asp1 - asp0) > 0.01f || fabsf(near1 - near0) > 0.05f)
        return false;
    float p0[4], p1[4], V0[16], V1[16];
    memcpy(p0, prev + 0x40, 16); memcpy(p1, cur + 0x40, 16);
    memcpy(V0, prev + 0x50, 64); memcpy(V1, cur + 0x50, 64);
    float dx = p1[0] - p0[0], dy = p1[1] - p0[1], dz = p1[2] - p0[2];
    if (dx*dx + dy*dy + dz*dz > 9.0f) return false;  // > 3.0 m in one 1/30 tick -> cut / warp
    float q0[4], q1[4];
    view_mat3_to_quat(V0, q0);
    view_mat3_to_quat(V1, q1);
    float dot = q0[0]*q1[0] + q0[1]*q1[1] + q0[2]*q1[2] + q0[3]*q1[3];
    if (dot < 0.0f) { for (int i = 0; i < 4; i++) q1[i] = -q1[i]; dot = -dot; }
    if (dot < 0.9659258f) return false;  // > 30 deg turn in one tick -> cut
    // One-time round-trip sanity check on real game view matrix when logging is active.
    if (!g_cam_rt_checked && atomic_load_explicit(&g_log, memory_order_relaxed)) {
        g_cam_rt_checked = true;
        float Vrt[16];
        quat_pos_to_view(q1, p1, Vrt);
        float max_err = 0.0f;
        for (int i = 0; i < 16; i++) {
            float e = fabsf(Vrt[i] - V1[i]);
            if (e > max_err) max_err = e;
        }
        LOG("[smooth60] cam matrix round-trip max_err=%.6g pos=(%.2f,%.2f,%.2f) fovy=%.4f\n",
            max_err, p1[0], p1[1], p1[2], fovy1);
    }
    float qm[4] = {mix(q0[0], q1[0], w), mix(q0[1], q1[1], w), mix(q0[2], q1[2], w), mix(q0[3], q1[3], w)};
    float len = sqrtf(qm[0]*qm[0] + qm[1]*qm[1] + qm[2]*qm[2] + qm[3]*qm[3]);
    if (len < 1e-6f) return false;
    float inv = 1.0f / len;
    for (int i = 0; i < 4; i++) qm[i] *= inv;
    float pm[4] = {mix(p0[0], p1[0], w), mix(p0[1], p1[1], w), mix(p0[2], p1[2], w), p1[3]};
    float Vm[16];
    quat_pos_to_view(qm, pm, Vm);
    memcpy(out, cur, 0xd0);
    memcpy(out + 0x40, pm, 16);
    memcpy(out + 0x50, Vm, 64);
    return true;
}

static bool view_is_live(uint64_t view_addr) {
    uint64_t vm = LD64(MAIN_BASE + G_VIEW_MANAGER);
    if (!vm || !view_addr) return false;
    uint64_t beg = LD64(vm + 0x60), end = LD64(vm + 0x68);
    if (!beg || end <= beg || end - beg > 0x4000) return false;
    for (uint64_t p = beg; p < end; p += 0x20) {
        if (LD64(p) == view_addr) return true;
    }
    return false;
}

static uint64_t resolve_view_from_gfx_cam(uint64_t gfx_cam) {
    if (!gfx_cam) return 0;
    uint64_t vm = LD64(MAIN_BASE + G_VIEW_MANAGER);
    if (!vm) return 0;
    uint64_t handle = LD64(gfx_cam + 0x218);
    uint32_t idx = (uint32_t)(handle >> 32);
    uint64_t beg = LD64(vm + 0x100), end = LD64(vm + 0x108);
    uint64_t cnt = (end > beg) ? ((end - beg) >> 2) : 0;
    if ((uint64_t)idx >= cnt) return 0;
    int32_t slot = (int32_t)LD32(beg + (uint64_t)idx * 4);
    if (slot < 0) return 0;
    uint64_t arr = LD64(vm + 0x60);
    if (!arr) return 0;
    uint64_t view = LD64(arr + ((uint64_t)(uint32_t)slot << 5));
    if (!view) return 0;
    uint8_t vflag = LD8(view + 0xd0);
    uint8_t hflag = (uint8_t)(handle & 0xff);
    if (hflag && vflag) {
        if (LD32(view + 0xd4) != idx) return 0;
    } else if ((vflag | hflag) != 0) {
        return 0;
    }
    return view;
}

static void cam_restore_all(bool clear_history) {
    pthread_mutex_lock(&g_cam_lock);
    for (int i = 0; i < g_cam_view_cnt; i++) {
        CamViewState *s = &g_cam_views[i];
        if (s->mixed_active) {
            if (view_is_live(s->view_addr))
                memcpy((void *)(uintptr_t)s->view_addr, s->cur, 0xd0);
            s->mixed_active = false;
        }
    }
    if (clear_history) g_cam_view_cnt = 0;
    pthread_mutex_unlock(&g_cam_lock);
}

static bool g_turned;  // this frame I has a newer camera angle than its tick (cam_turn_now)

static void cam_on_gfx_push(uint64_t gfx_cam) {
    uint64_t view = resolve_view_from_gfx_cam(gfx_cam);
    if (!view) return;
    uint8_t raw[0xd0];
    memcpy(raw, (const void *)(uintptr_t)view, 0xd0);
    if (!atomic_load_explicit(&g_mode, memory_order_relaxed) || frame_rate_is_inter_frame()) {
        if (g_csv_fp) csv_record_cam(raw);
        if (g_turned && frame_rate_is_inter_frame()) {  // the next tick is blended from what this picture shows
            pthread_mutex_lock(&g_cam_lock);
            for (int i = 0; i < g_cam_view_cnt; i++)
                if (g_cam_views[i].view_addr == view &&
                    g_cam_views[i].last_tick == atomic_load_explicit(&g_ticks, memory_order_relaxed))
                    memcpy(g_cam_views[i].cur, raw, 0xd0);
            pthread_mutex_unlock(&g_cam_lock);
        }
        return;  // 30 mode or frame I: draw exact finished tick
    }
    uint64_t handle = LD64(view + 0xd0);
    uint64_t tk = atomic_load_explicit(&g_ticks, memory_order_relaxed);
    const float w = frame_rate_blend();
    bool can_mix = w < 1.0f && !LD8(MAIN_BASE + G_MAP_JUMP_FLAG);
    pthread_mutex_lock(&g_cam_lock);
    CamViewState *s = NULL;
    for (int i = 0; i < g_cam_view_cnt; i++) {
        if (g_cam_views[i].view_addr == view) { s = &g_cam_views[i]; break; }
    }
    if (!s) {
        if (g_cam_view_cnt < MAX_CAM_VIEWS) {
            s = &g_cam_views[g_cam_view_cnt++];
        } else {
            // Evict oldest entry.
            int old = 0;
            for (int i = 1; i < MAX_CAM_VIEWS; i++)
                if (g_cam_views[i].last_tick < g_cam_views[old].last_tick) old = i;
            s = &g_cam_views[old];
        }
        memset(s, 0, sizeof *s);
        s->view_addr = view;
    }
    if (s->last_tick != tk) {
        if (s->last_tick && s->last_tick + 1 == tk && s->cam_handle == handle) {
            memcpy(s->prev, s->cur, 0xd0);
            s->has_prev = true;
        } else {
            s->has_prev = false;
        }
        s->last_tick = tk;
        s->cam_handle = handle;
    }
    memcpy(s->cur, raw, 0xd0);
    if (can_mix && s->has_prev) {
        uint8_t mid[0xd0];
        if (mix_view(s->prev, s->cur, w, mid)) {
            memcpy((void *)(uintptr_t)view, mid, 0xd0);
            s->mixed_active = true;
            atomic_fetch_add(&g_cam_mix_cnt, 1);
            if (g_csv_fp) csv_record_cam(mid);
        } else {
            s->mixed_active = false;
            atomic_fetch_add(&g_cam_cut_cnt, 1);
            if (g_csv_fp) csv_record_cam(raw);
        }
    } else {
        s->mixed_active = false;
        if (g_csv_fp) csv_record_cam(raw);
    }
    pthread_mutex_unlock(&g_cam_lock);
}

// ---- Step 5a: Object (mesh part) smoothing at 2a3781c (mesh_set_world_matrix)
// g_orig_2a3781c decomposes x1 (mat4x4) into mesh+0xf0 (scale), +0x100 (quat), +0x110 (pos) and sets +0x22b = 1.
#define OBJ_TAB_BITS 13
#define OBJ_TAB_SIZE (1u << OBJ_TAB_BITS)  // 8192 slots (8-way linear probe)
#define OBJ_STRIPES  64

typedef struct {
    uint64_t key;
    uint64_t last_tick;
    uint32_t gen;
    uint8_t has_prev;
    float prev_s[4], prev_q[4], prev_p[4];
    float cur_s[4],  cur_q[4],  cur_p[4];
} ObjEntry;

static ObjEntry g_objs[OBJ_TAB_SIZE];
static _Atomic bool g_obj_locks[OBJ_STRIPES];
static _Atomic uint32_t g_obj_gen = 1;

static inline void spin_lock(_Atomic bool *f) {
    while (atomic_exchange_explicit(f, true, memory_order_acquire)) {}
}
static inline void spin_unlock(_Atomic bool *f) {
    atomic_store_explicit(f, false, memory_order_release);
}

static void obj_clear_history(void) {
    atomic_fetch_add_explicit(&g_obj_gen, 1, memory_order_release);
}

static void obj_on_set_mat(uint64_t mesh) {
    float cur[12];  // scale[4], quat[4], pos[4] at mesh+0xf0..0x11f
    memcpy(cur, (const void *)(uintptr_t)(mesh + 0xf0), sizeof cur);
    bool is_player = g_csv_fp && mesh == atomic_load_explicit(&g_csv_player_mesh, memory_order_relaxed);
    if (!atomic_load_explicit(&g_mode, memory_order_relaxed) || frame_rate_is_inter_frame() ||
        LD8(MAIN_BASE + G_MAP_JUMP_FLAG)) {
        if (is_player) csv_record_player_pos(cur + 8);
        return;
    }
    uint32_t gen = atomic_load_explicit(&g_obj_gen, memory_order_acquire);
    uint64_t tk = atomic_load_explicit(&g_ticks, memory_order_relaxed);
    uint32_t h = (uint32_t)(((mesh >> 6) * 11400714819323198485ull) >> (64 - OBJ_TAB_BITS));
    uint32_t base = h & ~7u;  // 8-slot cache-aligned group owned by one stripe lock
    _Atomic bool *lk = &g_obj_locks[(base >> 3) & (OBJ_STRIPES - 1)];
    spin_lock(lk);
    ObjEntry *e = NULL, *empty = NULL, *oldest = &g_objs[base];
    for (uint32_t i = 0; i < 8; i++) {
        ObjEntry *p = &g_objs[base + i];
        if (p->gen == gen && p->key == mesh) { e = p; break; }
        if (p->gen != gen && !empty) empty = p;
        if (p->last_tick < oldest->last_tick) oldest = p;
    }
    if (!e) {
        e = empty ? empty : oldest;
        e->key = mesh;
        e->gen = gen;
        e->last_tick = 0;
        e->has_prev = 0;
    }
    if (e->last_tick != tk) {
        if (e->last_tick && e->last_tick + 1 == tk) {
            memcpy(e->prev_s, e->cur_s, 16);
            memcpy(e->prev_q, e->cur_q, 16);
            memcpy(e->prev_p, e->cur_p, 16);
            e->has_prev = 1;
        } else {
            e->has_prev = 0;
        }
        e->last_tick = tk;
    }
    memcpy(e->cur_s, cur, 16);
    memcpy(e->cur_q, cur + 4, 16);
    memcpy(e->cur_p, cur + 8, 16);

    float drawn_p[3] = {cur[8], cur[9], cur[10]};
    const float w = frame_rate_blend();
    if (e->has_prev && w < 1.0f) {
        float dx = cur[8] - e->prev_p[0], dy = cur[9] - e->prev_p[1], dz = cur[10] - e->prev_p[2];
        float d2 = dx*dx + dy*dy + dz*dz;
        float sd2 = 0.0f;
        bool scale_jump = false;
        for (int i = 0; i < 3; i++) {
            float ds = fabsf(cur[i] - e->prev_s[i]);
            sd2 += ds * ds;
            float lim = 0.5f * fmaxf(1.0f, fabsf(cur[i]));
            if (ds > lim) scale_jump = true;
        }
        float pq[4] = {e->prev_q[0], e->prev_q[1], e->prev_q[2], e->prev_q[3]};
        float cq[4] = {cur[4], cur[5], cur[6], cur[7]};
        float dot = pq[0]*cq[0] + pq[1]*cq[1] + pq[2]*cq[2] + pq[3]*cq[3];
        if (dot < 0.0f) { for (int i = 0; i < 4; i++) cq[i] = -cq[i]; dot = -dot; }
        if (d2 > 16.0f || scale_jump || dot < 0.7071f) {
            // Warp / teleport / spawn pop-in / huge snap rotation -> cut (no sliding).
            atomic_fetch_add(&g_obj_cut_cnt, 1);
        } else if (d2 > 1e-10f || sd2 > 1e-10f || dot < 0.9999998f) {
            float mid[12];
            for (int i = 0; i < 4; i++) mid[i] = mix(e->prev_s[i], cur[i], w);
            float qm[4] = {mix(pq[0], cq[0], w), mix(pq[1], cq[1], w), mix(pq[2], cq[2], w), mix(pq[3], cq[3], w)};
            float qlen = sqrtf(qm[0]*qm[0] + qm[1]*qm[1] + qm[2]*qm[2] + qm[3]*qm[3]);
            if (qlen > 1e-6f) {
                float inv = 1.0f / qlen;
                for (int i = 0; i < 4; i++) mid[4 + i] = qm[i] * inv;
            } else {
                memcpy(mid + 4, cur + 4, 16);
            }
            for (int i = 0; i < 3; i++) mid[8 + i] = mix(e->prev_p[i], cur[8 + i], w);
            mid[11] = cur[11];
            memcpy((void *)(uintptr_t)(mesh + 0xf0), mid, sizeof mid);
            drawn_p[0] = mid[8]; drawn_p[1] = mid[9]; drawn_p[2] = mid[10];
            atomic_fetch_add(&g_obj_mix_cnt, 1);
        }
    }
    spin_unlock(lk);
    if (is_player) csv_record_player_pos(drawn_p);
}

// ---- Step 5b: Skeleton / bone smoothing at 2a6ba60 (skeleton_update_and_upload)
// Model-space bone 4x4 matrices live at [skel+0x2a8]..[skel+0x2b0]; uploaded via
// [[skel+0x3c0]+0x58]->vt+0x10(obj, inv_bind, bones, remap, nbones) and [[skel+0x3c8]+0x58]->vt+0x18(obj).
#define SKEL_TAB_BITS  9
#define SKEL_TAB_SIZE  (1u << SKEL_TAB_BITS)  // 512 slots (8-way probe)
#define SKEL_STRIPES   16
#define MAX_SKEL_BONES 256

typedef struct {
    uint64_t key;
    uint64_t bone_buf;
    uint64_t last_tick;
    uint32_t gen;
    uint32_t nbones;
    uint32_t cap;
    float *prev_mats;
    float *cur_mats;
    bool has_prev;
    bool mixed_active;
} SkelEntry;

static SkelEntry g_skels[SKEL_TAB_SIZE];
static _Atomic bool g_skel_locks[SKEL_STRIPES];
static _Atomic uint32_t g_skel_gen = 1;
static SkelEntry *g_mixed_skels[SKEL_TAB_SIZE];
static int g_mixed_skel_cnt;
static pthread_mutex_t g_mixed_skel_lock = PTHREAD_MUTEX_INITIALIZER;

static void skel_restore_all(bool clear_history) {
    pthread_mutex_lock(&g_mixed_skel_lock);
    int n = g_mixed_skel_cnt;
    g_mixed_skel_cnt = 0;
    for (int i = 0; i < n; i++) {
        SkelEntry *e = g_mixed_skels[i];
        if (!e || !e->mixed_active) continue;
        uint32_t idx = (uint32_t)(e - g_skels);
        _Atomic bool *lk = &g_skel_locks[(idx >> 3) & (SKEL_STRIPES - 1)];
        spin_lock(lk);
        if (e->mixed_active && e->key && e->bone_buf && e->cur_mats && e->nbones > 0 &&
            LD64(e->key + 0x2a8) == e->bone_buf) {
            memcpy((void *)(uintptr_t)e->bone_buf, e->cur_mats, (size_t)e->nbones * 64u);
        }
        e->mixed_active = false;
        spin_unlock(lk);
    }
    pthread_mutex_unlock(&g_mixed_skel_lock);
    if (clear_history) atomic_fetch_add_explicit(&g_skel_gen, 1, memory_order_release);
}

static void skel_reset_cache(void) {
    // In-place reboot: never dereference guest memory (guest heap is being torn down); just clear host cache metadata.
    pthread_mutex_lock(&g_mixed_skel_lock);
    g_mixed_skel_cnt = 0;
    pthread_mutex_unlock(&g_mixed_skel_lock);
    for (uint32_t i = 0; i < SKEL_TAB_SIZE; i++) {
        _Atomic bool *lk = &g_skel_locks[(i >> 3) & (SKEL_STRIPES - 1)];
        spin_lock(lk);
        g_skels[i].key = 0;
        g_skels[i].bone_buf = 0;
        g_skels[i].last_tick = 0;
        g_skels[i].has_prev = false;
        g_skels[i].mixed_active = false;
        spin_unlock(lk);
    }
    atomic_fetch_add_explicit(&g_skel_gen, 1, memory_order_release);
}

static void skel_evict(uint64_t skel) {
    if (!skel) return;
    uint32_t h = (uint32_t)(((skel >> 6) * 11400714819323198485ull) >> (64 - SKEL_TAB_BITS));
    uint32_t base = h & ~7u;
    _Atomic bool *lk = &g_skel_locks[(base >> 3) & (SKEL_STRIPES - 1)];
    spin_lock(lk);
    for (uint32_t i = 0; i < 8; i++) {
        SkelEntry *p = &g_skels[base + i];
        if (p->key == skel) {
            p->mixed_active = false;
            p->has_prev = false;
            p->key = 0;
            break;
        }
    }
    spin_unlock(lk);
}

// Blend two column-major 4x4 bone matrices, preserving basis column lengths (no limb shrinkage).
static void mix_bone_mat4(const float a[16], const float b[16], float w, float out[16]) {
    for (int col = 0; col < 3; col++) {
        const float *ca = a + col * 4, *cb = b + col * 4;
        float la = sqrtf(ca[0]*ca[0] + ca[1]*ca[1] + ca[2]*ca[2]);
        float lb = sqrtf(cb[0]*cb[0] + cb[1]*cb[1] + cb[2]*cb[2]);
        float mx = mix(ca[0], cb[0], w);
        float my = mix(ca[1], cb[1], w);
        float mz = mix(ca[2], cb[2], w);
        float lm = sqrtf(mx*mx + my*my + mz*mz);
        float lt = mix(la, lb, w);
        float s = (lm > 1e-5f) ? (lt / lm) : 1.0f;
        out[col*4 + 0] = mx * s;
        out[col*4 + 1] = my * s;
        out[col*4 + 2] = mz * s;
        out[col*4 + 3] = 0.0f;
    }
    out[12] = mix(a[12], b[12], w);
    out[13] = mix(a[13], b[13], w);
    out[14] = mix(a[14], b[14], w);
    out[15] = 1.0f;
}

// Copy the unmixed tick-N bone matrix if `skel` currently holds blended bones in [skel+0x2a8],
// so bone-attached emitters (2b91034) always receive pure tick-N transforms regardless of component order.
static bool skel_copy_cur_bone(uint64_t skel, uint64_t bone_ptr, float out[16]) {
    if (!skel || !bone_ptr) return false;
    uint32_t h = (uint32_t)(((skel >> 6) * 11400714819323198485ull) >> (64 - SKEL_TAB_BITS));
    uint32_t base = h & ~7u;
    _Atomic bool *lk = &g_skel_locks[(base >> 3) & (SKEL_STRIPES - 1)];
    bool found = false;
    spin_lock(lk);
    for (uint32_t i = 0; i < 8; i++) {
        SkelEntry *p = &g_skels[base + i];
        if (p->key == skel) {
            if (p->mixed_active && p->cur_mats && p->bone_buf && bone_ptr >= p->bone_buf) {
                uint64_t diff = bone_ptr - p->bone_buf;
                uint64_t idx = diff >> 6;
                if ((diff & 63ull) == 0 && idx < (uint64_t)p->nbones) {
                    memcpy(out, p->cur_mats + idx * 16u, 64u);
                    found = true;
                }
            }
            break;
        }
    }
    spin_unlock(lk);
    return found;
}

// ---- Step 5c: VFX emitter smoothing at 1667f0 (nn::vfx::EmitterSet::SetMatrix, called from slot-0 2b924ac)
// Keeps emitters attached to moving objects or bones at the drawn position (blended on T, exact tick N on I).
#define EMIT_TAB_BITS 11
#define EMIT_TAB_SIZE (1u << EMIT_TAB_BITS)  // 2048 slots (8-way linear probe)
#define EMIT_STRIPES  32

typedef struct {
    uint64_t key;
    uint64_t last_tick;
    uint32_t gen;
    uint32_t emit_gen;  // [emitter_set + 0x2c]: differentiates recycled addresses on spawn
    uint8_t has_prev;
    float prev[16];
    float cur[16];
} EmitEntry;

static EmitEntry g_emits[EMIT_TAB_SIZE];
static _Atomic bool g_emit_locks[EMIT_STRIPES];
static _Atomic uint32_t g_emit_gen = 1;
static __thread bool g_in_vfx_comp_late;
static __thread bool g_in_vfx_attach;
static __thread float g_vfx_unmixed_bone[16];
static __thread float g_vfx_mix_mat[16];

static void emit_clear_history(void) {
    atomic_fetch_add_explicit(&g_emit_gen, 1, memory_order_release);
}

static bool emit_should_cut(const float a[16], const float b[16], bool *moved_out) {
    float dx = b[12] - a[12], dy = b[13] - a[13], dz = b[14] - a[14];
    float d2 = dx*dx + dy*dy + dz*dz;
    if (d2 > 16.0f) return true;  // > 4.0 m in one tick -> warp/teleport cut
    float trace = 0.0f;
    bool moved = d2 > 1e-10f;
    for (int col = 0; col < 3; col++) {
        const float *ca = a + col * 4, *cb = b + col * 4;
        float la = sqrtf(ca[0]*ca[0] + ca[1]*ca[1] + ca[2]*ca[2]);
        float lb = sqrtf(cb[0]*cb[0] + cb[1]*cb[1] + cb[2]*cb[2]);
        float ds = fabsf(lb - la);
        if (ds > 0.5f * fmaxf(1.0f, lb)) return true;  // > 50% scale jump -> cut
        if (ds > 1e-5f) moved = true;
        if (la > 1e-5f && lb > 1e-5f) {
            float dot = (ca[0]*cb[0] + ca[1]*cb[1] + ca[2]*cb[2]) / (la * lb);
            trace += dot;
            if (dot < 0.999999f) moved = true;
        } else {
            trace += 1.0f;
        }
    }
    if (trace < 1.0f) return true;  // > 90 deg rotation in one tick (1 + 2*cos(90) = 1) -> cut
    *moved_out = moved;
    return false;
}

static bool emit_on_set_mat(uint64_t emitter_set, const float cur[16], float out[16]) {
    if (!emitter_set || !atomic_load_explicit(&g_mode, memory_order_relaxed) ||
        frame_rate_is_inter_frame() || LD8(MAIN_BASE + G_MAP_JUMP_FLAG)) {
        return false;
    }
    uint32_t emit_gen = LD32(emitter_set + 0x2c);
    uint32_t gen = atomic_load_explicit(&g_emit_gen, memory_order_acquire);
    uint64_t tk = atomic_load_explicit(&g_ticks, memory_order_relaxed);
    uint32_t h = (uint32_t)(((emitter_set >> 6) * 11400714819323198485ull) >> (64 - EMIT_TAB_BITS));
    uint32_t base = h & ~7u;
    _Atomic bool *lk = &g_emit_locks[(base >> 3) & (EMIT_STRIPES - 1)];
    bool mixed = false;
    spin_lock(lk);
    EmitEntry *e = NULL, *empty = NULL, *oldest = &g_emits[base];
    for (uint32_t i = 0; i < 8; i++) {
        EmitEntry *p = &g_emits[base + i];
        if (p->gen == gen && p->key == emitter_set) { e = p; break; }
        if (p->gen != gen && !empty) empty = p;
        if (p->last_tick < oldest->last_tick) oldest = p;
    }
    if (!e) {
        e = empty ? empty : oldest;
        e->key = emitter_set;
        e->gen = gen;
        e->emit_gen = emit_gen;
        e->last_tick = 0;
        e->has_prev = 0;
    } else if (e->emit_gen != emit_gen) {
        e->emit_gen = emit_gen;
        e->last_tick = 0;
        e->has_prev = 0;
    }
    if (e->last_tick != tk) {
        if (e->last_tick && e->last_tick + 1 == tk) {
            memcpy(e->prev, e->cur, 64u);
            e->has_prev = 1;
        } else {
            e->has_prev = 0;
        }
        e->last_tick = tk;
    }
    memcpy(e->cur, cur, 64u);
    const float w = frame_rate_blend();
    if (e->has_prev && w < 1.0f) {
        bool moved = false;
        if (emit_should_cut(e->prev, cur, &moved)) {
            atomic_fetch_add(&g_emit_cut_cnt, 1);
        } else if (moved) {
            mix_bone_mat4(e->prev, cur, w, out);
            atomic_fetch_add(&g_emit_mix_cnt, 1);
            mixed = true;
        }
    }
    spin_unlock(lk);
    return mixed;
}

static void skel_on_update(Cpu *c, uint64_t skel) {
    uint64_t bone_buf = LD64(skel + 0x2a8);
    uint64_t bone_end = LD64(skel + 0x2b0);
    if (!bone_buf || bone_end <= bone_buf) return;
    uint32_t nbones = (uint32_t)((bone_end - bone_buf) >> 6);
    if (nbones == 0 || nbones > MAX_SKEL_BONES) return;
    bool is_player = g_csv_fp && skel == atomic_load_explicit(&g_csv_player_skel, memory_order_relaxed);
    if (!atomic_load_explicit(&g_mode, memory_order_relaxed) || frame_rate_is_inter_frame() ||
        LD8(MAIN_BASE + G_MAP_JUMP_FLAG)) {
        if (is_player) csv_record_bone((const float *)(uintptr_t)bone_buf, nbones);
        return;
    }
    uint32_t gen = atomic_load_explicit(&g_skel_gen, memory_order_acquire);
    uint64_t tk = atomic_load_explicit(&g_ticks, memory_order_relaxed);
    uint32_t h = (uint32_t)(((skel >> 6) * 11400714819323198485ull) >> (64 - SKEL_TAB_BITS));
    uint32_t base = h & ~7u;
    _Atomic bool *lk = &g_skel_locks[(base >> 3) & (SKEL_STRIPES - 1)];
    spin_lock(lk);
    SkelEntry *e = NULL, *empty = NULL, *oldest = &g_skels[base];
    for (uint32_t i = 0; i < 8; i++) {
        SkelEntry *p = &g_skels[base + i];
        if (p->gen == gen && p->key == skel) { e = p; break; }
        if (p->gen != gen && !empty) empty = p;
        if (p->last_tick < oldest->last_tick) oldest = p;
    }
    if (!e) {
        e = empty ? empty : oldest;
        e->key = skel;
        e->gen = gen;
        e->last_tick = 0;
        e->has_prev = false;
        e->mixed_active = false;
    }
    if (e->cap < nbones) {
        float *pm = (float *)realloc(e->prev_mats, (size_t)nbones * 64u);
        float *cm = (float *)realloc(e->cur_mats, (size_t)nbones * 64u);
        if (!pm || !cm) {
            if (pm) e->prev_mats = pm;
            if (cm) e->cur_mats = cm;
            spin_unlock(lk);
            return;
        }
        e->prev_mats = pm;
        e->cur_mats = cm;
        e->cap = nbones;
        e->has_prev = false;
    }
    if (e->last_tick != tk) {
        if (e->last_tick && e->last_tick + 1 == tk && e->nbones == nbones && e->bone_buf == bone_buf) {
            memcpy(e->prev_mats, e->cur_mats, (size_t)nbones * 64u);
            e->has_prev = true;
        } else {
            e->has_prev = false;
        }
        e->last_tick = tk;
        e->nbones = nbones;
        e->bone_buf = bone_buf;
    }
    const float *src = (const float *)(uintptr_t)bone_buf;
    memcpy(e->cur_mats, src, (size_t)nbones * 64u);

    bool do_upload = false;
    const float w = frame_rate_blend();
    if (e->has_prev && w < 1.0f) {
        bool moved = false, cut = false;
        for (uint32_t i = 0; i < nbones; i++) {
            const float *a = e->prev_mats + i * 16;
            const float *b = e->cur_mats + i * 16;
            float dx = b[12] - a[12], dy = b[13] - a[13], dz = b[14] - a[14];
            if (dx*dx + dy*dy + dz*dz > 2.25f) { cut = true; break; }  // > 1.5 m model-space bone snap -> cut
            if (!moved) {
                for (int k = 0; k < 15; k++) {
                    if (fabsf(b[k] - a[k]) > 1e-5f) { moved = true; break; }
                }
            }
        }
        if (cut) {
            atomic_fetch_add(&g_skel_cut_cnt, 1);
        } else if (moved) {
            float *dst = (float *)(uintptr_t)bone_buf;
            for (uint32_t i = 0; i < nbones; i++)
                mix_bone_mat4(e->prev_mats + i * 16, e->cur_mats + i * 16, w, dst + i * 16);
            if (!e->mixed_active) {
                e->mixed_active = true;
                pthread_mutex_lock(&g_mixed_skel_lock);
                if (g_mixed_skel_cnt < (int)SKEL_TAB_SIZE) g_mixed_skels[g_mixed_skel_cnt++] = e;
                pthread_mutex_unlock(&g_mixed_skel_lock);
            }
            do_upload = true;
            atomic_fetch_add(&g_skel_mix_cnt, 1);
        }
    }
    spin_unlock(lk);

    if (do_upload) {
        // Re-run skinning matrix build + GPU commit using the blended bones now in [skel+0x2a8].
        uint64_t skin_obj = LD64(skel + 0x3c0);
        uint64_t inv_bind = LD64(skel + 0x388);
        uint64_t remap = LD64(skel + 0x350);
        if (skin_obj && inv_bind) {
            uint64_t s0 = skin_obj + 0x58;
            uint64_t svt = LD64(s0);
            uint64_t sfn = svt ? LD64(svt + 0x10) : 0;
            if (sfn) {
                uint64_t args[5] = {s0, inv_bind, bone_buf, remap, (uint64_t)nbones};
                game_call(c, sfn, args, 5);
            }
        }
        uint64_t gpu_obj = LD64(skel + 0x3c8);
        if (gpu_obj) {
            uint64_t g0 = gpu_obj + 0x58;
            uint64_t gvt = LD64(g0);
            uint64_t gfn = gvt ? LD64(gvt + 0x18) : 0;
            if (gfn) game_call(c, gfn, &g0, 1);
        }
    }
    if (is_player) csv_record_bone((const float *)(uintptr_t)bone_buf, nbones);
}

static uint64_t csv_find_player_obj(Cpu *c) {
    if (LD8(MAIN_BASE + G_MAP_JUMP_FLAG)) return 0;
    uint64_t gm = LD64(MAIN_BASE + G_GAME_MANAGER);
    if (!gm) return 0;
    uint64_t pm = LD64(gm + 0xc0);
    if (!pm) return 0;
    uint64_t procs = LD64(pm + 0xc0), cnt = LD64(pm + 0xc8);
    if (cnt != 1 || !procs) return 0;
    uint64_t field = LD64(procs);
    if (!field || LD64(field) != MAIN_BASE + VT_FIELD_PROC || !LD64(field + 0xd0)) return 0;
    uint64_t fh = LD64(field + 0x58);
    if (!fh || LD64(fh + 0x10) != MAIN_BASE + 0x42b13f0ull) return 0;
    uint64_t fa[2] = {field, 0};
    if (!(game_call(c, MAIN_BASE + 0x217eddcull, fa, 2) & 1) ||
        !(game_call(c, MAIN_BASE + 0x1d560b4ull, fa, 2) & 1) ||
        !(game_call(c, MAIN_BASE + 0x1d5b238ull, fa, 2) & 1)) return 0;
    uint64_t player = game_call(c, MAIN_BASE + FN_GET_PLAYER, NULL, 0);
    if (!player || LD64(player) != MAIN_BASE + VT_PLAYER_CTRL) return 0;
    uint64_t handle = LD64(player + 0x1a8);
    if (!handle || !LD32(handle + 12)) return 0;
    uint64_t obj = LD64(handle + 0x18);
    return obj > 0x50 ? obj - 0x50 : 0;
}
#endif

#ifndef FRAME_RATE_TEST
// Component classes (second vtable) that actually execute Update or LateUpdate on frame I.
#define MAX_FI_CLASSES 512
typedef struct {
    uint64_t vt;       // second vtable (Component + 0x48)
    uint64_t vt1;      // primary vtable (Component + 0x00)
    uint64_t upd_fn;   // primary vtable + 0x88 (actual Update)
    uint64_t late_fn;  // primary vtable + 0x90 (actual LateUpdate)
    int32_t slot;
    uint64_t upd_cnt;
    uint64_t late_cnt;
} FrameIClass;

static FrameIClass g_fi_classes[MAX_FI_CLASSES];
static int g_fi_count;
static pthread_mutex_t g_fi_lock = PTHREAD_MUTEX_INITIALIZER;

static void record_frame_i_class(uint64_t vt, uint64_t vt1, int32_t slot, bool late, uint64_t fn) {
    bool is_new = false;
    int idx = -1;
    pthread_mutex_lock(&g_fi_lock);
    for (int i = 0; i < g_fi_count; i++) {
        if (g_fi_classes[i].vt == vt) {
            idx = i;
            break;
        }
    }
    if (idx < 0 && g_fi_count < MAX_FI_CLASSES) {
        idx = g_fi_count++;
        g_fi_classes[idx] = (FrameIClass){.vt = vt, .vt1 = vt1, .slot = slot};
        is_new = true;
    }
    if (idx >= 0) {
        if (late) {
            g_fi_classes[idx].late_cnt++;
            if (!g_fi_classes[idx].late_fn) g_fi_classes[idx].late_fn = fn;
        } else {
            g_fi_classes[idx].upd_cnt++;
            if (!g_fi_classes[idx].upd_fn) g_fi_classes[idx].upd_fn = fn;
        }
    }
    pthread_mutex_unlock(&g_fi_lock);
    if (is_new) {
        LOG("[smooth60] frame-I class #%d: vt2=main+%llx vt1=main+%llx slot=%d %s=main+%llx\n", idx + 1,
            (unsigned long long)(vt - MAIN_BASE),
            (unsigned long long)(vt1 >= MAIN_BASE ? vt1 - MAIN_BASE : vt1), slot, late ? "late" : "upd",
            (unsigned long long)(fn >= MAIN_BASE ? fn - MAIN_BASE : fn));
    }
}

static void log_frame_i_summary(void) {
    pthread_mutex_lock(&g_fi_lock);
    int n = g_fi_count;
    if (n > 0) {
        LOG("[smooth60] frame-I component classes (%d total):\n", n);
        for (int i = 0; i < n; i++) {
            const FrameIClass *fc = &g_fi_classes[i];
            LOG("[smooth60]   vt2=main+%llx vt1=main+%llx slot=%d upd=%llu (main+%llx) late=%llu (main+%llx)\n",
                (unsigned long long)(fc->vt - MAIN_BASE),
                (unsigned long long)(fc->vt1 >= MAIN_BASE ? fc->vt1 - MAIN_BASE : fc->vt1), fc->slot,
                (unsigned long long)fc->upd_cnt,
                (unsigned long long)(fc->upd_fn >= MAIN_BASE ? fc->upd_fn - MAIN_BASE : fc->upd_fn),
                (unsigned long long)fc->late_cnt,
                (unsigned long long)(fc->late_fn >= MAIN_BASE ? fc->late_fn - MAIN_BASE : fc->late_fn));
        }
    }
    pthread_mutex_unlock(&g_fi_lock);
}

static void smooth60_atexit(void) {
    if (atomic_load_explicit(&g_log, memory_order_relaxed) && frame_rate_is_smooth()) log_frame_i_summary();
    if (g_csv_fp) {
        pthread_mutex_lock(&g_csv_lock);
        fflush(g_csv_fp);
        fclose(g_csv_fp);
        g_csv_fp = NULL;
        pthread_mutex_unlock(&g_csv_lock);
    }
}

static void hud_clear_all(void);
static void hud_reproject_all(Cpu *c);

// ---- The camera turns in every picture (CEUS_SMOOTH60_CAM=0: with the world, 30 times a second)
// The game reads the right stick (the mouse is one too) once a tick. Frame T already shows it: of the tick's turn, the
// blended picture shows the part up to its own time. But a stick that moves after that waited for the next tick. So
// before frame I the tick's turn is worked out again from where it began, by the game's own function, with the stick as
// it is now, and the camera takes the difference for the part of the tick this picture adds (half at 60, 2/3 at 45):
// the turn of a game that reads the stick once per picture. It is the game's own angle that changes, not only the
// picture's: the next tick goes on from what the player saw, and throws go where the picture points. A stick at rest or
// held still changes nothing, not one bit. The camera's wall check has run for the tick and isn't repeated.
// FieldCameraComponent: +340 pivot, +358 distance, +360 yaw, +364 pitch, +370 look-at instead of angles, +380 input on,
// +38c/+390 stick, +3e4 moving to another mode, +3f4 rest timer, +3f9 camera reset, +434..+440 how far the stick's turn
// has built up, +468/+46c distance wanted / kept by walls, +470 it grew, +700 tilt 0..1 (a double: a curve from low to
// high that also sets height and distance), +dd60 what the curve gave (pivot, +18 distance, +24 pitch).
typedef struct {
    uint64_t cam, vt, tick;  // tick 0: none
    int count;               // turns in this tick (more than one: left alone)
    float built[4], yaw, turned;
    double tilt, tilted;
    bool input;              // (the game takes its input away again at the end of the tick)
} CamTurn;
#define MAX_CAM_TURNS 4     // (the village has one field camera, the open areas two)
static CamTurn g_turns[MAX_CAM_TURNS];
bool input_rstick_newer(float *x, float *y);  // runtime/hle/input.c
static bool g_turn_again;  // cam_turn_now calls the game's function itself

static bool cam_every_picture(void) {
    static _Atomic int on = -1;
    int v = atomic_load_explicit(&on, memory_order_relaxed);
    if (v < 0) {
        const char *e = getenv("CEUS_SMOOTH60_CAM");
        atomic_store_explicit(&on, v = !(e && !strcmp(e, "0")), memory_order_relaxed);
    }
    return v;
}

static inline float ld_f32(uint64_t addr) {
    uint32_t u = LD32(addr);
    float f;
    memcpy(&f, &u, sizeof f);
    return f;
}
static inline void st_f32(uint64_t addr, float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof u);
    ST32(addr, u);
}
static inline double ld_f64(uint64_t a) { double d; memcpy(&d, (const void *)(uintptr_t)a, sizeof d); return d; }
static inline void st_f64(uint64_t a, double d) { memcpy((void *)(uintptr_t)a, &d, sizeof d); }

static GuestFn g_orig_cam_turn;
static void hook_cam_turn(Cpu *c) {
    const uint64_t cam = c->x[0];
    if (!cam || g_turn_again || frame_rate_is_inter_frame()) {
        __attribute__((musttail)) return g_orig_cam_turn(c);
    }
    CamTurn t = {.cam = cam, .vt = LD64(cam), .tick = atomic_load_explicit(&g_ticks, memory_order_relaxed),
                 .yaw = ld_f32(cam + 0x360), .tilt = ld_f64(cam + 0x700)};
    for (int i = 0; i < 4; i++) t.built[i] = ld_f32(cam + 0x434 + 4 * i);
    t.input = LD8(cam + 0x380) != 0;
    g_orig_cam_turn(c);
    t.turned = ld_f32(cam + 0x360) - t.yaw, t.tilted = ld_f64(cam + 0x700) - t.tilt;
    pthread_mutex_lock(&g_cam_lock);
    CamTurn *slot = &g_turns[0];  // its own, else the one unused for longest
    for (int i = 0; i < MAX_CAM_TURNS; i++) {
        if (g_turns[i].cam == cam) { slot = &g_turns[i]; break; }
        if (g_turns[i].tick < slot->tick) slot = &g_turns[i];
    }
    t.count = slot->cam == cam && slot->tick == t.tick ? slot->count + 1 : 1;
    *slot = t;
    pthread_mutex_unlock(&g_cam_lock);
}

// The stick is now at x, y, and frame I adds `part` of the tick to what the last picture showed
static void cam_turn_again(Cpu *c, const CamTurn t, float x, float y, float part) {
    const uint64_t cam = t.cam;
    if (!t.tick || t.tick != atomic_load_explicit(&g_ticks, memory_order_relaxed) || t.count != 1 || !t.input ||
        LD64(cam) != t.vt || LD8(cam + 0x370) || LD32(cam + 0x3e4) || LD8(cam + 0x3f9))
        return;
    // Everything the two functions write is put back or worked out below
    float kept[10], dist[2], built[4], rig[10], stick[2];
    const float yaw = ld_f32(cam + 0x360);
    const double tilt = ld_f64(cam + 0x700);
    const uint32_t rest = LD32(cam + 0x3f4);
    const uint8_t grew = LD8(cam + 0x470), input = LD8(cam + 0x380);
    for (int i = 0; i < 10; i++) kept[i] = ld_f32(cam + 0x340 + 4 * i), rig[i] = ld_f32(cam + 0xdd60 + 4 * i);
    for (int i = 0; i < 2; i++) dist[i] = ld_f32(cam + 0x468 + 4 * i), stick[i] = ld_f32(cam + 0x38c + 4 * i);
    for (int i = 0; i < 4; i++) built[i] = ld_f32(cam + 0x434 + 4 * i), st_f32(cam + 0x434 + 4 * i, t.built[i]);
    st_f32(cam + 0x360, t.yaw), st_f64(cam + 0x700, t.tilt);
    st_f32(cam + 0x38c, x), st_f32(cam + 0x390, y), ST8(cam + 0x380, 1);

    GameRegs regs;
    game_regs_save(c, &regs);
    g_turn_again = true;
    c->x[0] = cam;
    guest_call(c, MAIN_BASE + FN_CAM_TURN);
    g_turn_again = false;
    const float more = part * (ld_f32(cam + 0x360) - t.yaw - t.turned);
    const double up = part * (ld_f64(cam + 0x700) - t.tilt - t.tilted);

    for (int i = 0; i < 4; i++) st_f32(cam + 0x434 + 4 * i, built[i]);
    for (int i = 0; i < 2; i++) st_f32(cam + 0x468 + 4 * i, dist[i]), st_f32(cam + 0x38c + 4 * i, stick[i]);
    st_f64(cam + 0x700, fmin(fmax(tilt + up, 0.0), 1.0));
    c->x[0] = cam;
    c->v[0] = 0;
    memcpy(&c->v[0], &(float){yaw + more}, 4);
    guest_call(c, MAIN_BASE + FN_CAM_PLACE);
    // The tick moved pivot, pitch and distance on from what the curve gave (walls, slopes): keep that, add the change
    for (int i = 0; i < 3; i++) st_f32(cam + 0x340 + 4 * i, kept[i] + ld_f32(cam + 0xdd60 + 4 * i) - rig[i]);
    st_f32(cam + 0x364, kept[9] + ld_f32(cam + 0xdd84) - rig[9]);
    st_f32(cam + 0x358, fminf(ld_f32(cam + 0x46c), ld_f32(cam + 0x468)));
    ST32(cam + 0x3f4, rest), ST8(cam + 0x470, grew), ST8(cam + 0x380, input);
    c->x[0] = cam;
    guest_call(c, LD64(t.vt + 0x130));  // hands the pose to the graphics camera, whose update runs in frame I too
    game_regs_restore(c, &regs);
    g_turned = true;
}

// Before frame I
static void cam_turn_now(Cpu *c, float part) {
    float x, y;
    if (!input_rstick_newer(&x, &y)) return;
    for (int i = 0; i < MAX_CAM_TURNS; i++) cam_turn_again(c, g_turns[i], x, y, part);
}

// ---- hooks
static GuestFn g_orig_job_graph;
static bool g_was_map_jump;
static void hook_job_graph(Cpu *c) {
    extern __thread uint64_t g_blocked_ns;
    Picture p = {.tick = true, .step = FRAME_TICK_UNITS, .blend = 1.0f};
    float turn_part = 0.0f;
    if (g_csv_fp) g_csv_player_obj = csv_find_player_obj(c);
    if (atomic_load_explicit(&g_mode, memory_order_relaxed)) {
        if (!g_guest_mem) ensure_guest_mem();
        bool map_jump = LD8(MAIN_BASE + G_MAP_JUMP_FLAG) != 0;
        if (g_was_map_jump && !map_jump) output_scale_on_area_change();
        g_was_map_jump = map_jump;
        // Restore unmixed camera views and skeleton bone buffers before any frame
        // (frame I draws exact finished tick; tick T always reads untouched world state).
        cam_restore_all(map_jump);
        skel_restore_all(map_jump);
        if (map_jump) {
            obj_clear_history();
            emit_clear_history();
            hud_clear_all();
        }

        uint64_t now = plat_now_ns();
        bool no_drop = atomic_load_explicit(&g_no_drop, memory_order_relaxed) != 0;
        p = schedule_next(rate(), &g_schedule, now, no_drop);
        if (p.dropped) atomic_fetch_add(&g_dropped_i, 1);
        if (p.wait_until) {
            const uint64_t start = now;
            plat_sleep_until_ns(p.wait_until);
            now = plat_now_ns();
            g_blocked_ns += now - start;
        }
        if (p.tick) {
            schedule_tick(rate(), &g_schedule, now);
            atomic_fetch_add(&g_ticks, 1);
        } else {
            uint64_t ctx = c->x[1];
            uint64_t clock = ctx ? LD64(ctx) : 0;
            if (clock) {
                // Zero slot 1 (game jobs/UI, clock+0x20) and slot 3 (field/world GameObjects, clock+0x40).
                // Main loop (main+27814f8..27815a4) restores both to 1/30 on the next frame; slot 0 stays active to draw.
                ST64(clock + 0x20, 0);
                ST64(clock + 0x40, 0);
            }
            atomic_fetch_add(&g_inter_frames, 1);
        }
        // (g_blend is still the last picture's. After a dropped frame I that one showed its whole tick: nothing to add)
        g_turned = false;
        turn_part = p.tick || map_jump ? 0.0f : p.blend - frame_rate_blend();
    } else {
        atomic_fetch_add(&g_ticks, 1);
    }
    atomic_store_explicit(&g_last_dropped_i, p.dropped, memory_order_release);
    atomic_store_explicit(&g_in_inter, !p.tick, memory_order_release);
    atomic_store_explicit(&g_step, p.step, memory_order_release);
    atomic_store_explicit(&g_blend, p.blend, memory_order_release);
    if (turn_part > 0.0f && g_orig_cam_turn) cam_turn_now(c, turn_part);
    __attribute__((musttail)) return g_orig_job_graph(c);
}

static GuestFn g_orig_c8ee14;
static void hook_c8ee14(Cpu *c) {
    atomic_fetch_add(&g_cnt_c8ee14, 1);
    __attribute__((musttail)) return g_orig_c8ee14(c);
}

static GuestFn g_orig_2af25b4;
static void hook_2af25b4(Cpu *c) {
    uint32_t bits = (uint32_t)c->v[0];
    float dt;
    memcpy(&dt, &bits, sizeof dt);
    atomic_fetch_add(&g_cnt_2af25b4, 1);
    if (dt > 0.0f && dt < 10.0f)
        atomic_fetch_add(&g_cnt_phys_ns, (uint64_t)llround((double)dt * 1e9));
    __attribute__((musttail)) return g_orig_2af25b4(c);
}

static GuestFn g_orig_status_chart;
static void hook_status_chart(Cpu *c) {
    if (atomic_load_explicit(&g_mode, memory_order_relaxed) && !frame_rate_is_inter_frame() && c->x[0]) {
        atomic_store_explicit(&g_status_chart_obj, c->x[0], memory_order_relaxed);
        atomic_store_explicit(&g_status_chart_tick, atomic_load_explicit(&g_ticks, memory_order_relaxed),
                              memory_order_release);
    }
    __attribute__((musttail)) return g_orig_status_chart(c);
}

static GuestFn g_orig_status_dtor;
static void hook_status_dtor(Cpu *c) {
    uint64_t obj = c->x[0];
    if (obj && atomic_load_explicit(&g_status_chart_obj, memory_order_relaxed) == obj) {
        atomic_store_explicit(&g_status_chart_tick, 0, memory_order_release);
        atomic_store_explicit(&g_status_chart_obj, 0, memory_order_release);
    }
    __attribute__((musttail)) return g_orig_status_dtor(c);
}

static GuestFn g_orig_29d9130;
static void hook_29d9130(Cpu *c) {
    if (atomic_load_explicit(&g_log, memory_order_relaxed)) atomic_fetch_add(&g_cnt_29d9130, 1);
    hud_reproject_all(c);
    // Replay status screen chart draw_commit on frame I if it was active on the immediately preceding tick T
    // and the view object is still alive (vtable matches and chart payload at +0x5f0 is non-null).
    if (atomic_load_explicit(&g_mode, memory_order_relaxed) && frame_rate_is_inter_frame() && g_orig_status_chart) {
        uint64_t tk = atomic_load_explicit(&g_status_chart_tick, memory_order_acquire);
        if (tk && tk == atomic_load_explicit(&g_ticks, memory_order_relaxed)) {
            uint64_t obj = atomic_load_explicit(&g_status_chart_obj, memory_order_acquire);
            if (obj && LD64(obj) == MAIN_BASE + VT_STATUS_TOP && LD32(obj + 0x5b8) == 2 && LD64(obj + 0x5f0)) {
                GameRegs r;
                game_regs_save(c, &r);
                c->x[0] = obj;
                g_orig_status_chart(c);
                game_regs_restore(c, &r);
            }
        }
    }
    if (g_csv_fp) csv_push_frame();
    __attribute__((musttail)) return g_orig_29d9130(c);
}

static GuestFn g_orig_2b433bc;
static void hook_2b433bc(Cpu *c) {
    if (atomic_load_explicit(&g_log, memory_order_relaxed)) atomic_fetch_add(&g_cnt_2b433bc, 1);
    if (atomic_load_explicit(&g_mode, memory_order_relaxed)) {
        Smooth60GuestMem *m = ensure_guest_mem();
        if (m) c->x[1] = (uint64_t)(uintptr_t)(frame_rate_step_units() == rate()->step ? m->one.ctx : m->two.ctx);
    }
    __attribute__((musttail)) return g_orig_2b433bc(c);
}

static GuestFn g_orig_2b8fe98;
static __thread bool g_in_vfx_step;
static void hook_2b8fe98(Cpu *c) {
    if (atomic_load_explicit(&g_log, memory_order_relaxed)) atomic_fetch_add(&g_cnt_2b8fe98, 1);
    if (atomic_load_explicit(&g_mode, memory_order_relaxed)) {
        Smooth60GuestMem *m = ensure_guest_mem();
        // The game cuts an effect step to whole 60ths (2b90040). 45 mode's 1 1/3 would play them at 3/4 speed, so
        // there it is told one 60th and hook_vfx_calc puts the real step in behind the cut.
        if (m) {
            bool part_60ths = rate()->step % STEP_60TH != 0;
            c->x[1] = (uint64_t)(uintptr_t)(part_60ths ? m->sixtieth.ctx :
                                            frame_rate_step_units() == rate()->step ? m->one.ctx : m->two.ctx);
            if (part_60ths) {
                bool prev = g_in_vfx_step;
                g_in_vfx_step = true;
                g_orig_2b8fe98(c);
                g_in_vfx_step = prev;
                return;
            }
        }
    }
    __attribute__((musttail)) return g_orig_2b8fe98(c);
}

// 45 mode only. s0: 60ths to go on by, times the effect's own speed; 0 while it is paused.
// Guarded by g_in_vfx_step so only calls from hook_2b8fe98 (which passed 1/60 s) are rescaled.
static GuestFn g_orig_vfx_calc;
static void hook_vfx_calc(Cpu *c) {
    if (!g_in_vfx_step || !atomic_load_explicit(&g_mode, memory_order_relaxed)) {
        __attribute__((musttail)) return g_orig_vfx_calc(c);
    }
    uint32_t bits = (uint32_t)c->v[0];
    float step;
    memcpy(&step, &bits, sizeof step);
    step *= (float)frame_rate_step_units() / STEP_60TH;
    memcpy(&bits, &step, sizeof bits);
    c->v[0] = bits;
    __attribute__((musttail)) return g_orig_vfx_calc(c);
}

// ---- Step 3 render-pass hooks (installed only in 45 and 60 mode)
// These passes go on by a whole tick (1/30 s) per picture. tick_share() is the part of a tick this picture really took:
// 1/2 in 60 mode, 2/3 in 45, 1 and 1 1/3 after a dropped frame I.
static inline bool step_is_tick(void) { return frame_rate_step_units() == FRAME_TICK_UNITS; }
static inline float tick_share(void) { return (float)frame_rate_step_units() / FRAME_TICK_UNITS; }
// WaterCurrentTime: main_scene_update adds 1/30 per drawn frame; take off what is too much beforehand.
static GuestFn g_orig_main_scene;
static void hook_main_scene(Cpu *c) {
    bool smooth = atomic_load_explicit(&g_mode, memory_order_relaxed) != 0;
    bool log_on = atomic_load_explicit(&g_log, memory_order_relaxed) != 0;
    bool adj = smooth && !step_is_tick() && !LD8(MAIN_BASE + G_MAP_JUMP_FLAG);
    const int step = adj ? frame_rate_step_units() : FRAME_TICK_UNITS;
    if ((adj || log_on) && c->x[1]) {
        Smooth60GuestMem *m = ensure_guest_mem();
        uint64_t param = c->x[1];
        uint64_t vt = LD64(param);
        if (m && vt >= MAIN_BASE) {
            m->water_key[0] = HASH_WATER_TIME;
            m->water_key[1] = MAIN_BASE + STR_WATER_TIME;
            m->water_key[2] = 0x1f;
            m->water_key[3] = 0;
            m->water_val = 0.0f;
            uint64_t args[3] = {param, (uint64_t)(uintptr_t)m->water_key, (uint64_t)(uintptr_t)&m->water_val};
            uint64_t ok = game_call(c, LD64(vt + 0x38), args, 3);
            if (m->water_key[3]) {
                uint64_t h = m->water_key[3];
                game_call(c, LD64(LD64(h) + 0x20), &h, 1);
                m->water_key[3] = 0;
            }
            if (ok & 1) {
                if (log_on) {
                    float after = m->water_val + (float)step / FRAME_UNITS_PER_SECOND;
                    uint32_t bits;
                    memcpy(&bits, &after, sizeof bits);
                    atomic_store_explicit(&g_log_water_bits, bits, memory_order_relaxed);
                }
                if (adj) {
                    m->water_val -= (float)(FRAME_TICK_UNITS - step) / FRAME_UNITS_PER_SECOND;
                    m->water_key[0] = HASH_WATER_TIME;
                    m->water_key[1] = MAIN_BASE + STR_WATER_TIME;
                    m->water_key[2] = 0x1f;
                    m->water_key[3] = 0;
                    game_call(c, LD64(vt + 0x10), args, 3);
                    if (m->water_key[3]) {
                        uint64_t h = m->water_key[3];
                        game_call(c, LD64(LD64(h) + 0x20), &h, 1);
                        m->water_key[3] = 0;
                    }
                }
            }
        }
    }
    __attribute__((musttail)) return g_orig_main_scene(c);
}

// Sky constants (29bfdac): stars (+0x5dc, +0x614) and clouds (+0x64c, +0x650) wrap in [0, 1) and advance 1/30 per call.
static float share_wrapped_unit(float old_v, float new_v, float share) {
    float d = new_v - old_v;
    if (d > 0.5f) d -= 1.0f;
    else if (d < -0.5f) d += 1.0f;
    float v = old_v + share * d;
    if (v < 0.0f) v += 1.0f;
    else if (v >= 1.0f) v -= 1.0f;
    return v;
}

static GuestFn g_orig_sky_consts;
static void hook_sky_consts(Cpu *c) {
    bool smooth = atomic_load_explicit(&g_mode, memory_order_relaxed) != 0;
    bool log_on = atomic_load_explicit(&g_log, memory_order_relaxed) != 0;
    bool adj = smooth && !step_is_tick();
    if ((!adj && !log_on) || !c->x[0]) {
        __attribute__((musttail)) return g_orig_sky_consts(c);
    }
    uint64_t buf = LD64(c->x[0] + 0x58);
    if (!buf) {
        __attribute__((musttail)) return g_orig_sky_consts(c);
    }
    static const uint32_t offs[4] = {0x5dc, 0x614, 0x64c, 0x650};
    float prev[4];
    if (adj) {
        for (int i = 0; i < 4; i++) prev[i] = ld_f32(buf + offs[i]);
    }
    g_orig_sky_consts(c);
    if (adj) {
        for (int i = 0; i < 4; i++) {
            float cur = ld_f32(buf + offs[i]);
            if (cur != prev[i]) st_f32(buf + offs[i], share_wrapped_unit(prev[i], cur, tick_share()));
        }
    }
    if (log_on) {
        atomic_store_explicit(&g_log_star_bits, LD32(buf + 0x5dc), memory_order_relaxed);
        atomic_store_explicit(&g_log_cloud_bits, LD32(buf + 0x64c), memory_order_relaxed);
    }
}

// Global light constants (29bd304): exposure eye adaptation TMChangeSpeed at [buf + 0x7c4]: a -> 1 - (1 - a)^share.
static GuestFn g_orig_light_consts;
static void hook_light_consts(Cpu *c) {
    bool smooth = atomic_load_explicit(&g_mode, memory_order_relaxed) != 0;
    bool log_on = atomic_load_explicit(&g_log, memory_order_relaxed) != 0;
    bool adj = smooth && !step_is_tick();
    if ((!adj && !log_on) || !c->x[0]) {
        __attribute__((musttail)) return g_orig_light_consts(c);
    }
    uint64_t buf = LD64(c->x[0] + 0x58);
    g_orig_light_consts(c);
    if (buf) {
        float a = ld_f32(buf + 0x7c4);
        if (adj && a > 0.0f && a < 1.0f) {
            a = 1.0f - (tick_share() == 0.5f ? sqrtf(1.0f - a) : powf(1.0f - a, tick_share()));
            st_f32(buf + 0x7c4, a);
        }
        if (log_on) {
            uint32_t bits;
            memcpy(&bits, &a, sizeof bits);
            atomic_store_explicit(&g_log_exp_bits, bits, memory_order_relaxed);
        }
    }
}

// Post effects (29b2420): scale flash dimming globals around the call. The hold is a count of pictures: 3 becomes
// 6 in 60 mode and 5 (4.5) in 45.
static GuestFn g_orig_post_update;
static void hook_post_update(Cpu *c) {
    if (!atomic_load_explicit(&g_mode, memory_order_relaxed) || step_is_tick()) {
        __attribute__((musttail)) return g_orig_post_update(c);
    }
    float up = ld_f32(MAIN_BASE + G_FLASH_UP);
    float dn = ld_f32(MAIN_BASE + G_FLASH_DOWN);
    uint32_t hold = LD32(MAIN_BASE + G_FLASH_HOLD);
    const uint32_t step = (uint32_t)frame_rate_step_units();
    st_f32(MAIN_BASE + G_FLASH_UP, up * tick_share());
    st_f32(MAIN_BASE + G_FLASH_DOWN, dn * tick_share());
    ST32(MAIN_BASE + G_FLASH_HOLD, (hold * FRAME_TICK_UNITS + step / 2) / step);
    g_orig_post_update(c);
    st_f32(MAIN_BASE + G_FLASH_UP, up);
    st_f32(MAIN_BASE + G_FLASH_DOWN, dn);
    ST32(MAIN_BASE + G_FLASH_HOLD, hold);
}

// Screen noise (29d5d68): more delay frames (+0xf0) and a slower return (+0xf8), by this picture's share of a tick.
static GuestFn g_orig_noise_update;
static void hook_noise_update(Cpu *c) {
    if (!atomic_load_explicit(&g_mode, memory_order_relaxed) ||
        step_is_tick() || !c->x[0]) {
        __attribute__((musttail)) return g_orig_noise_update(c);
    }
    uint64_t obj = c->x[0];
    float delay = ld_f32(obj + 0xf0);
    float ret = ld_f32(obj + 0xf8);
    st_f32(obj + 0xf0, delay / tick_share());
    st_f32(obj + 0xf8, ret * tick_share());
    g_orig_noise_update(c);
    st_f32(obj + 0xf0, delay);
    st_f32(obj + 0xf8, ret);
}

// Developer recordings only. Wind subtracts its own previous time from the
// renderer's nanosecond clock. Offset the private operand for this call only.
// The game writes the real timestamp back, so there is no catch-up on exit.
static GuestFn g_orig_wind;
static bool g_capture_wind, g_wind_log;
static const char *g_wind_shots;

static void hook_capture_wind(Cpu *c) {
    extern uint64_t renderer_present_count(void);
    extern bool input_live_shot_pending(uint64_t frame);
    uint64_t frame = renderer_present_count() + 1;
    bool capture = g_capture_wind &&
        (wind_shot_due(&g_wind_shots, frame) || input_live_shot_pending(frame));
    if ((!capture && !g_wind_log) || !c->x[0]) {
        __attribute__((musttail)) return g_orig_wind(c);
    }
    uint64_t renderer = LD64(MAIN_BASE + G_RENDERER);
    uint64_t clock = renderer ? LD64(renderer + 0x98) : 0;
    if (!clock) { __attribute__((musttail)) return g_orig_wind(c); }
    uint64_t addr = c->x[0] + 0x3c8;
    uint64_t before = LD64(addr), bits;
    double last;
    memcpy(&last, &before, sizeof last);
    double now = (double)(int64_t)LD64(clock + 0x148) / 1000000. / 1000.;
    double prev = wind_previous(now, last, capture, rate()->fps);
    memcpy(&bits, &prev, sizeof bits);
    if (capture) ST64(addr, bits);
    g_orig_wind(c);
    uint64_t result = LD64(addr);
    if (capture && result == bits) ST64(addr, before);  // early return
    if (g_wind_log) {
        double after;
        memcpy(&after, &result, sizeof after);
        double dt = after - prev;
        LOG("[wind] frame %llu capture %d clock %.9f dt %.9f\n",
            (unsigned long long)frame, capture, now, !result || dt > 1. ? 0. : dt);
    }
}

// Game dynamic resolution (cc35a4): show more GPU time (2x in 60 mode, 1.5x in 45, also after a dropped frame I)
// so its 33.33 ms budget acts as one picture's and doesn't oscillate when a slow GPU drops frame I.
static GuestFn g_orig_dynres_step;
static void hook_dynres_step(Cpu *c) {
    uint64_t ren = LD64(MAIN_BASE + G_RENDERER);
    if (!ren || !atomic_load_explicit(&g_mode, memory_order_relaxed)) {
        __attribute__((musttail)) return g_orig_dynres_step(c);
    }
    uint64_t orig_ns = LD64(ren + 0x158);
    ST64(ren + 0x158, orig_ns * FRAME_TICK_UNITS / (uint64_t)rate()->step);
    g_orig_dynres_step(c);
    ST64(ren + 0x158, orig_ns);
}

// ---- Step 4 camera pusher hooks
static GuestFn g_orig_gfx_cam_late;
static void hook_gfx_cam_late(Cpu *c) {
    uint64_t gfx_cam = c->x[0];
    g_orig_gfx_cam_late(c);
    if (gfx_cam) cam_on_gfx_push(gfx_cam);
}

static GuestFn g_orig_gfx_cam_push;
static void hook_gfx_cam_push(Cpu *c) {
    uint64_t gfx_cam = c->x[0] ? c->x[0] - 0x48 : 0;
    g_orig_gfx_cam_push(c);
    if (gfx_cam) cam_on_gfx_push(gfx_cam);
}

static GuestFn g_orig_fld_cam_upd;
static void hook_fld_cam_upd(Cpu *c) {
    uint64_t field_cam = c->x[0];
    g_orig_fld_cam_upd(c);
    if (field_cam && atomic_load_explicit(&g_mode, memory_order_relaxed) && !frame_rate_is_inter_frame()) {
        uint64_t gfx_cam = game_call(c, MAIN_BASE + FN_FLD_CAM_GFX, &field_cam, 1);
        if (gfx_cam) cam_on_gfx_push(gfx_cam);
    }
}

static GuestFn g_orig_fld_cam_push;
static void hook_fld_cam_push(Cpu *c) {
    uint64_t field_cam = c->x[0];
    bool push = (c->x[1] & 1) != 0;
    g_orig_fld_cam_push(c);
    if (push && field_cam && atomic_load_explicit(&g_mode, memory_order_relaxed) && !frame_rate_is_inter_frame()) {
        uint64_t gfx_cam = game_call(c, MAIN_BASE + FN_FLD_CAM_GFX, &field_cam, 1);
        if (gfx_cam) cam_on_gfx_push(gfx_cam);
    }
}

// ---- Step 5 object & skeleton/bone hooks
static GuestFn g_orig_mesh_set_mat;
static void hook_mesh_set_mat(Cpu *c) {
    uint64_t mesh = c->x[0];
    g_orig_mesh_set_mat(c);
    if (mesh) obj_on_set_mat(mesh);
}

static GuestFn g_orig_skel_update;
static void hook_skel_update(Cpu *c) {
    uint64_t skel = c->x[0];
    g_orig_skel_update(c);
    if (skel) skel_on_update(c, skel);
}

static GuestFn g_orig_skel_dtor;
static void hook_skel_dtor(Cpu *c) {
    uint64_t comp = c->x[0];
    if (comp) {
        uint64_t wrap = LD64(comp + 0x208);
        if (wrap) skel_evict(LD64(wrap + 0x88));
    }
    __attribute__((musttail)) return g_orig_skel_dtor(c);
}

// ---- Step 5c VFX camera & emitter hooks
static inline void vfx_view_force_slot0(uint64_t view_entry) {
    uint64_t job = view_entry ? LD64(view_entry + 0x168) : 0;
    if (job && LD32(job + 0x398) != 0) ST32(job + 0x398, 0);
}

static GuestFn g_orig_vfx_view_init;
static void hook_vfx_view_init(Cpu *c) {
    uint64_t mgr = c->x[0];
    g_orig_vfx_view_init(c);
    if (mgr && atomic_load_explicit(&g_mode, memory_order_relaxed)) {
        uint64_t beg = LD64(mgr + 0x460), end = LD64(mgr + 0x468);
        if (beg && end > beg && end - beg <= 0x178ull * 64ull) {
            for (uint64_t p = beg; p + 0x178ull <= end; p += 0x178ull)
                vfx_view_force_slot0(p);
        }
    }
}

static GuestFn g_orig_vfx_view_upd;
static void hook_vfx_view_upd(Cpu *c) {
    uint64_t arg = c->x[0];
    uint64_t view_entry = arg ? LD64(arg + 8) : 0;
    if (view_entry && atomic_load_explicit(&g_mode, memory_order_relaxed))
        vfx_view_force_slot0(view_entry);
    g_orig_vfx_view_upd(c);
    if (view_entry) {
        if (atomic_load_explicit(&g_log, memory_order_relaxed))
            atomic_fetch_add(&g_vfx_view_cnt, 1);
        if (g_csv_fp && LD32(view_entry + 0x170) == 0) {
            float p[3];
            memcpy(p, (const void *)(uintptr_t)(view_entry + 0x110), sizeof p);
            csv_record_vfx_cam(p);
        }
    }
}

static GuestFn g_orig_vfx_comp_late;
static void hook_vfx_comp_late(Cpu *c) {
    if (!atomic_load_explicit(&g_mode, memory_order_relaxed)) {
        __attribute__((musttail)) return g_orig_vfx_comp_late(c);
    }
    bool prev = g_in_vfx_comp_late;
    g_in_vfx_comp_late = true;
    g_orig_vfx_comp_late(c);
    g_in_vfx_comp_late = prev;
}

static GuestFn g_orig_vfx_comp_xfm;
static void hook_vfx_comp_xfm(Cpu *c) {
    if (!atomic_load_explicit(&g_mode, memory_order_relaxed) || frame_rate_is_inter_frame() ||
        frame_rate_blend() >= 1.0f) {
        __attribute__((musttail)) return g_orig_vfx_comp_xfm(c);
    }
    bool prev = g_in_vfx_attach;
    g_in_vfx_attach = true;
    g_orig_vfx_comp_xfm(c);
    g_in_vfx_attach = prev;
}

static GuestFn g_orig_skel_get_bone;
static void hook_skel_get_bone(Cpu *c) {
    if (!g_in_vfx_attach) {
        __attribute__((musttail)) return g_orig_skel_get_bone(c);
    }
    uint64_t skel = c->x[0];
    g_orig_skel_get_bone(c);
    if (c->x[0] && skel_copy_cur_bone(skel, c->x[0], g_vfx_unmixed_bone))
        c->x[0] = (uint64_t)(uintptr_t)g_vfx_unmixed_bone;
}

static GuestFn g_orig_vfx_set_mat;
static void hook_vfx_set_mat(Cpu *c) {
    if (!g_in_vfx_comp_late || !c->x[0] || !c->x[1]) {
        __attribute__((musttail)) return g_orig_vfx_set_mat(c);
    }
    uint64_t orig_x1 = c->x[1];
    float cur[16];
    memcpy(cur, (const void *)(uintptr_t)orig_x1, sizeof cur);
    if (emit_on_set_mat(c->x[0], cur, g_vfx_mix_mat)) {
        c->x[1] = (uint64_t)(uintptr_t)g_vfx_mix_mat;
        g_orig_vfx_set_mat(c);
        c->x[1] = orig_x1;
        return;
    }
    __attribute__((musttail)) return g_orig_vfx_set_mat(c);
}

// ---- Step 5d: World-projected 2D HUD icon smoothing
typedef struct {
    bool valid;
    uint64_t tick;
    float wpos[3];
    float sx, sy;
    uint64_t src;  // where the caller keeps wpos (hook_reticle)
} TlsW2S;

static __thread TlsW2S g_tls_w2s;
static HudSmoothTable g_hud_table;
static pthread_mutex_t g_hud_lock = PTHREAD_MUTEX_INITIALIZER;
static _Atomic int g_hud_active;

static const uint64_t k_battle_hud1_hashes[6] = {
    0x5ff521b38bac66ddull,
    0x8ec74ddbabeb84f4ull,
    0x8ec74edbabeb86a7ull,
    0x8ec74fdbabeb885aull,
    0x8ec750dbabeb8a0dull,
    0x8ec749dbabeb7e28ull,
};

static void hud_clear_all(void) {
    pthread_mutex_lock(&g_hud_lock);
    hud_smooth_clear(&g_hud_table);
    atomic_store_explicit(&g_hud_active, 0, memory_order_release);
    pthread_mutex_unlock(&g_hud_lock);
}

static void hud_record_pane(uint64_t pane, uint64_t subject, uint64_t tk, const float wpos[3],
                            float off_x, float off_y, bool has_clamp_y,
                            float min_y, float max_y) {
    if (!pane) return;
    pthread_mutex_lock(&g_hud_lock);
    hud_smooth_record(&g_hud_table, pane, subject, tk, wpos, off_x, off_y, has_clamp_y, min_y, max_y);
    atomic_store_explicit(&g_hud_active, g_hud_table.count, memory_order_release);
    pthread_mutex_unlock(&g_hud_lock);
}

static void hud_evict_pane(uint64_t pane) {
    if (!pane || !atomic_load_explicit(&g_hud_active, memory_order_acquire)) return;
    pthread_mutex_lock(&g_hud_lock);
    if (hud_smooth_evict(&g_hud_table, pane))
        atomic_store_explicit(&g_hud_active, g_hud_table.count, memory_order_release);
    pthread_mutex_unlock(&g_hud_lock);
}

static uint64_t find_pane_by_hash(uint64_t wrapper, uint64_t hash) {
    if (!wrapper) return 0;
    uint64_t arr = LD64(wrapper + 0x148);
    uint64_t cnt = LD64(wrapper + 0x150);
    if (!arr || cnt == 0 || cnt > 4096) return 0;
    for (uint64_t i = 0; i < cnt; i++) {
        if (LD64(arr + i * 0x30) == hash) return LD64(arr + i * 0x30 + 0x20);
    }
    return 0;
}

static void hud_record_from_w2s(uint64_t pane, uint64_t subject, uint64_t tk) {
    if (!pane) return;
    float off_x = ld_f32(pane + 0x30) - (g_tls_w2s.sx - 960.0f);
    float off_y = ld_f32(pane + 0x34) - (540.0f - g_tls_w2s.sy);
    if (isfinite(off_x) && isfinite(off_y) && fabsf(off_x) < 1920.0f && fabsf(off_y) < 1080.0f)
        hud_record_pane(pane, subject, tk, g_tls_w2s.wpos, off_x, off_y, false, 0.0f, 0.0f);
}

static void hud_reproject_all(Cpu *c) {
    if (!atomic_load_explicit(&g_mode, memory_order_relaxed) || !hud_smooth_enabled() ||
        LD8(MAIN_BASE + G_MAP_JUMP_FLAG) ||
        atomic_load_explicit(&g_hud_active, memory_order_acquire) <= 0) {
        return;
    }
    Smooth60GuestMem *m = ensure_guest_mem();
    uint64_t vm = LD64(MAIN_BASE + G_VIEW_MANAGER);
    if (!m || !vm) return;
    uint64_t args[2] = {vm, (uint64_t)(uintptr_t)&m->main_view_hash};
    uint64_t view = game_call(c, MAIN_BASE + FN_VIEW_FIND, args, 2);
    if (!view || LD32(view + 0x10) != 0) return;  // perspective 3D view only
    float V[16], P[16];
    memcpy(V, (const void *)(uintptr_t)(view + 0x50), sizeof V);
    memcpy(P, (const void *)(uintptr_t)(view + 0x90), sizeof P);

    const uint64_t tk = atomic_load_explicit(&g_ticks, memory_order_relaxed);
    const bool is_inter = frame_rate_is_inter_frame();
    const float blend = frame_rate_blend();

    pthread_mutex_lock(&g_hud_lock);
    for (int i = 0; i < HUD_SMOOTH_MAX; i++) {
        const HudSmoothEntry *e = &g_hud_table.entries[i];
        if (!e->pane || e->last_tick != tk) continue;
        float world[3];
        hud_smooth_eval_pos(e, is_inter, blend, world);
        float ui_x, ui_y;
        if (hud_smooth_project(V, P, world, e->off_x, e->off_y,
                               e->has_clamp_y, e->min_y, e->max_y, &ui_x, &ui_y)) {
            st_f32(e->pane + 0x30, ui_x);
            st_f32(e->pane + 0x34, ui_y);
            ST32(e->pane + 0x38, 0);
            ST8(e->pane + 0x58, LD8(e->pane + 0x58) | 0x10);
        }
    }
    pthread_mutex_unlock(&g_hud_lock);
}

static GuestFn g_orig_world_to_screen;
static void hook_world_to_screen(Cpu *c) {
    if (!atomic_load_explicit(&g_mode, memory_order_relaxed) || frame_rate_is_inter_frame() || !c->x[0]) {
        __attribute__((musttail)) return g_orig_world_to_screen(c);
    }
    float wpos[3];
    const uint64_t src = c->x[0];
    memcpy(wpos, (const void *)(uintptr_t)src, sizeof wpos);
    g_orig_world_to_screen(c);
    uint64_t lo = (uint64_t)c->v[0];
    uint32_t bx = (uint32_t)lo, by = (uint32_t)(lo >> 32);
    float sx, sy;
    memcpy(&sx, &bx, sizeof sx);
    memcpy(&sy, &by, sizeof sy);
    if (isfinite(wpos[0]) && isfinite(wpos[1]) && isfinite(wpos[2]) && isfinite(sx) && isfinite(sy)) {
        g_tls_w2s.valid = true;
        g_tls_w2s.tick = atomic_load_explicit(&g_ticks, memory_order_relaxed);
        g_tls_w2s.wpos[0] = wpos[0];
        g_tls_w2s.wpos[1] = wpos[1];
        g_tls_w2s.wpos[2] = wpos[2];
        g_tls_w2s.sx = sx;
        g_tls_w2s.sy = sy;
        g_tls_w2s.src = src;
    } else {
        g_tls_w2s.valid = false;
    }
}

static GuestFn g_orig_qicon_upd;
static void hook_qicon_upd(Cpu *c) {
    if (!atomic_load_explicit(&g_mode, memory_order_relaxed) || frame_rate_is_inter_frame()) {
        __attribute__((musttail)) return g_orig_qicon_upd(c);
    }
    uint64_t icon = c->x[0];
    g_orig_qicon_upd(c);
    if (icon && (LD8(icon + 0xd0) & 1)) {
        uint64_t pane = LD64(icon + 0x58);
        if (pane) {
            float wpos[3];
            memcpy(wpos, (const void *)(uintptr_t)(icon + 0xb0), sizeof wpos);
            if (isfinite(wpos[0]) && isfinite(wpos[1]) && isfinite(wpos[2])) {
                bool has_clamp_y = (LD8(icon + 0xd0) & 0x10) != 0;
                float max_y = ld_f32(icon + 0xc0);
                float min_y = ld_f32(icon + 0xc4);
                uint64_t tk = atomic_load_explicit(&g_ticks, memory_order_relaxed);
                hud_record_pane(pane, 0, tk, wpos, 0.0f, 0.0f, has_clamp_y, min_y, max_y);
            }
        }
    }
}

static GuestFn g_orig_fabh_pos;
static void hook_fabh_pos(Cpu *c) {
    if (!atomic_load_explicit(&g_mode, memory_order_relaxed) || frame_rate_is_inter_frame()) {
        __attribute__((musttail)) return g_orig_fabh_pos(c);
    }
    uint64_t proc = c->x[0], idx_ptr = c->x[2];
    g_orig_fabh_pos(c);
    uint64_t tk = atomic_load_explicit(&g_ticks, memory_order_relaxed);
    if (g_tls_w2s.valid && g_tls_w2s.tick == tk && proc && idx_ptr) {
        uint64_t mgr = LD64(proc + 0x4c8);
        Smooth60GuestMem *m = ensure_guest_mem();
        if (mgr && m) {
            m->fabh_key[0] = HASH_FABH_VIEW;
            m->fabh_key[1] = MAIN_BASE + STR_FABH_VIEW;
            m->fabh_key[2] = 8;
            m->fabh_key[3] = 0;
            uint64_t args[2] = {mgr, (uint64_t)(uintptr_t)m->fabh_key};
            uint64_t fabh_view = game_call(c, MAIN_BASE + FN_FABH_FIND_VIEW, args, 2);
            if (m->fabh_key[3]) {
                uint64_t h = m->fabh_key[3];
                game_call(c, LD64(LD64(h) + 0x20), &h, 1);
                m->fabh_key[3] = 0;
            }
            if (fabh_view) {
                uint8_t idx = LD8(idx_ptr);
                if (idx >= 2) idx = 0;
                uint64_t pane = LD64(fabh_view + 0x5c0 + (uint64_t)idx * 0x28);
                hud_record_from_w2s(pane, 0, tk);
            }
        }
    }
}

static GuestFn g_orig_enemy_plate_upd;
static void hook_enemy_plate_upd(Cpu *c) {
    if (!atomic_load_explicit(&g_mode, memory_order_relaxed) || frame_rate_is_inter_frame()) {
        __attribute__((musttail)) return g_orig_enemy_plate_upd(c);
    }
    uint64_t plate = c->x[0];
    g_tls_w2s.valid = false;
    g_orig_enemy_plate_upd(c);
    uint64_t tk = atomic_load_explicit(&g_ticks, memory_order_relaxed);
    if (plate && g_tls_w2s.valid && g_tls_w2s.tick == tk) {
        uint64_t owner = LD64(plate + 0x10);
        uint64_t wrapper = owner ? LD64(owner + 0x148) : 0;
        uint64_t hash = LD64(plate + 0x3a8);
        uint64_t pane = find_pane_by_hash(wrapper, hash);
        hud_record_from_w2s(pane, 0, tk);
    }
}

static GuestFn g_orig_msgpop_pos;
static void hook_msgpop_pos(Cpu *c) {
    if (!atomic_load_explicit(&g_mode, memory_order_relaxed) || frame_rate_is_inter_frame()) {
        __attribute__((musttail)) return g_orig_msgpop_pos(c);
    }
    uint64_t view = c->x[0];
    g_orig_msgpop_pos(c);
    uint64_t tk = atomic_load_explicit(&g_ticks, memory_order_relaxed);
    if (view && g_tls_w2s.valid && g_tls_w2s.tick == tk) {
        uint64_t pane = find_pane_by_hash(LD64(view + 0x2c8), HASH_MSGPOP_PANE);
        hud_record_from_w2s(pane, 0, tk);
    }
}

static GuestFn g_orig_battle_hud_pos1;
static void hook_battle_hud_pos1(Cpu *c) {
    if (!atomic_load_explicit(&g_mode, memory_order_relaxed) || frame_rate_is_inter_frame()) {
        __attribute__((musttail)) return g_orig_battle_hud_pos1(c);
    }
    uint64_t obj = c->x[0];
    g_orig_battle_hud_pos1(c);
    uint64_t tk = atomic_load_explicit(&g_ticks, memory_order_relaxed);
    if (obj && g_tls_w2s.valid && g_tls_w2s.tick == tk) {
        uint32_t slot = LD32(obj + 0x3c);
        if (slot < 6) {
            uint64_t pane = find_pane_by_hash(LD64(obj), k_battle_hud1_hashes[slot]);
            hud_record_from_w2s(pane, 0, tk);
        }
    }
}

static GuestFn g_orig_battle_hud_pos2;
static void hook_battle_hud_pos2(Cpu *c) {
    if (!atomic_load_explicit(&g_mode, memory_order_relaxed) || frame_rate_is_inter_frame()) {
        __attribute__((musttail)) return g_orig_battle_hud_pos2(c);
    }
    uint64_t view = c->x[0];
    g_orig_battle_hud_pos2(c);
    uint64_t tk = atomic_load_explicit(&g_ticks, memory_order_relaxed);
    if (view && g_tls_w2s.valid && g_tls_w2s.tick == tk) {
        uint64_t pane = find_pane_by_hash(LD64(view + 0x2c8), HASH_BATTLE_HUD2);
        hud_record_from_w2s(pane, 0, tk);
    }
}

// The capture reticle: the brackets around the Pokemon a throw would go to, and the level mark in them. main+1e2c388
// projects the target once and hands the point to both of these. One pane serves every target, so its subject is the
// target's object id (a generation in it: never the same for two). It lies 8 bytes before the position in the target
// record on the caller's stack, which is still there: both are called from the function that projected the point.
static void hook_reticle(Cpu *c, GuestFn orig, uint32_t part) {
    const uint64_t view = c->x[0], at = c->x[1];
    const bool tick = atomic_load_explicit(&g_mode, memory_order_relaxed) && !frame_rate_is_inter_frame() && view && at;
    const float sx = tick ? ld_f32(at) : 0, sy = tick ? ld_f32(at + 4) : 0;
    orig(c);
    const uint64_t tk = atomic_load_explicit(&g_ticks, memory_order_relaxed);
    if (!tick || !g_tls_w2s.valid || g_tls_w2s.tick != tk || sx != g_tls_w2s.sx || sy != g_tls_w2s.sy) return;
    const uint64_t layout = LD64(view + part);
    hud_record_from_w2s(layout ? LD64(layout + 0x18) : 0, LD64(g_tls_w2s.src - 8), tk);
}
static GuestFn g_orig_reticle_pos, g_orig_reticle_lv_pos;
static void hook_reticle_pos(Cpu *c) { hook_reticle(c, g_orig_reticle_pos, 0x5b0); }
static void hook_reticle_lv_pos(Cpu *c) { hook_reticle(c, g_orig_reticle_lv_pos, 0x5d0); }

static GuestFn g_orig_pane_dtor;
static void hook_pane_dtor(Cpu *c) {
    if (c->x[0]) hud_evict_pane(c->x[0]);
    __attribute__((musttail)) return g_orig_pane_dtor(c);
}

// CSV-only observers (installed only when CEUS_SMOOTH60_CSV is set): identify player mesh & skeleton by owner.
static GuestFn g_orig_model_late;
static void hook_model_late(Cpu *c) {
    uint64_t comp = c->x[0];
    if (g_csv_fp && comp && g_csv_player_obj && LD32(comp + 0x1f8) == 4) {
        uint64_t h = LD64(comp + 0x1a8);
        uint64_t owner = (h && LD32(h + 12)) ? LD64(h + 0x18) : 0;
        if (owner > 0x50 && owner - 0x50 == g_csv_player_obj) {
            uint64_t mdl = LD64(comp + 0x200);
            if (mdl) {
                uint64_t beg = LD64(mdl + 0x90), end = LD64(mdl + 0x98);
                if (beg && end > beg)
                    atomic_store_explicit(&g_csv_player_mesh, LD64(beg), memory_order_relaxed);
            }
        }
    }
    __attribute__((musttail)) return g_orig_model_late(c);
}

static GuestFn g_orig_skel_late;
static void hook_skel_late(Cpu *c) {
    uint64_t comp = c->x[0];
    if (g_csv_fp && comp && g_csv_player_obj && LD32(comp + 0x200) == 2) {
        uint64_t h = LD64(comp + 0x1a8);
        uint64_t owner = (h && LD32(h + 12)) ? LD64(h + 0x18) : 0;
        if (owner > 0x50 && owner - 0x50 == g_csv_player_obj) {
            uint64_t wrap = LD64(comp + 0x208);
            if (wrap) atomic_store_explicit(&g_csv_player_skel, LD64(wrap + 0x88), memory_order_relaxed);
        }
    }
    __attribute__((musttail)) return g_orig_skel_late(c);
}

static void note_frame_i_components(Cpu *c, bool late) {
    if (!atomic_load_explicit(&g_mode, memory_order_relaxed) || !frame_rate_is_inter_frame()) return;
    uint64_t list = c->x[0], ctx = c->x[1];
    if (!list || !ctx) return;
    uint64_t clock = LD64(ctx);
    if (!clock || LD64(clock + 0x20) != 0) return;  // confirm slot 1 is zeroed on this context
    uint64_t beg = LD64(list + 0xe8), end = LD64(list + 0xf0);
    if (!beg || end <= beg || end - beg > 0x100000 || ((end - beg) & 7)) return;
    for (uint64_t p = beg; p < end; p += 8) {
        uint64_t comp2 = LD64(p);
        if (comp2 < 0x10000000ull) continue;
        uint64_t vt = LD64(comp2);
        if (vt < MAIN_BASE) continue;
        uint64_t get_slot = LD64(vt + 0x40);
        int32_t slot;
        if (get_slot == MAIN_BASE + FN_COMP_GET_SLOT) slot = (int32_t)LD32(comp2 + 0x1a0);
        else slot = (int32_t)game_call(c, get_slot, &comp2, 1);
        int64_t dt;
        if (slot >= -1 && slot < 4) {
            dt = (int64_t)LD64(clock + 0x10 + (int64_t)slot * 16);
        } else {
            uint64_t clk_vt = LD64(clock);
            uint64_t clk_get = clk_vt ? LD64(clk_vt) : 0;
            uint64_t args[2] = {clock, (uint64_t)(int64_t)slot};
            uint64_t sp = clk_get ? game_call(c, clk_get, args, 2) : 0;
            dt = sp ? (int64_t)LD64(sp + 8) : 0;
        }
        if (dt < 1) continue;
        uint64_t vt1 = LD64(comp2 - 0x48);
        uint64_t fn = (vt1 >= MAIN_BASE) ? LD64(vt1 + (late ? 0x90 : 0x88)) : LD64(vt + (late ? 0xb0 : 0xa8));
        record_frame_i_class(vt, vt1, slot, late, fn);
    }
}

static GuestFn g_orig_comp_upd;
static void hook_comp_upd(Cpu *c) {
    note_frame_i_components(c, false);
    __attribute__((musttail)) return g_orig_comp_upd(c);
}

static GuestFn g_orig_comp_late;
static void hook_comp_late(Cpu *c) {
    note_frame_i_components(c, true);
    __attribute__((musttail)) return g_orig_comp_late(c);
}

RT_ON_RESET(frame_rate_reset) {
    g_schedule = (Schedule){0};
    g_was_map_jump = false;
    atomic_store_explicit(&g_in_inter, false, memory_order_relaxed);
    atomic_store_explicit(&g_step, FRAME_TICK_UNITS, memory_order_relaxed);
    atomic_store_explicit(&g_blend, 1.0f, memory_order_relaxed);
    atomic_store_explicit(&g_last_dropped_i, false, memory_order_relaxed);
    g_pace_slot = g_pace_due = 0;
    g_guest_mem = NULL;  // HLE heap is wiped on reboot
    memset(g_turns, 0, sizeof g_turns);
    g_turned = g_turn_again = false;
    atomic_store_explicit(&g_status_chart_obj, 0, memory_order_relaxed);
    atomic_store_explicit(&g_status_chart_tick, 0, memory_order_relaxed);
    pthread_mutex_lock(&g_cam_lock);
    g_cam_view_cnt = 0;
    g_cam_rt_checked = false;
    pthread_mutex_unlock(&g_cam_lock);
    obj_clear_history();
    emit_clear_history();
    skel_reset_cache();
    hud_clear_all();
    g_csv_player_obj = 0;
    atomic_store_explicit(&g_csv_player_mesh, 0, memory_order_relaxed);
    atomic_store_explicit(&g_csv_player_skel, 0, memory_order_relaxed);
    pthread_mutex_lock(&g_csv_lock);
    g_csv_head = g_csv_tail = g_csv_count = 0;
    pthread_mutex_unlock(&g_csv_lock);
}

void frame_rate_boot(void) {
    init_env();
    bool smooth = atomic_load_explicit(&g_mode, memory_order_relaxed) != 0;
    bool log_on = atomic_load_explicit(&g_log, memory_order_relaxed) != 0;
    const char *csv_path = getenv("CEUS_SMOOTH60_CSV");
    bool csv_on = csv_path && *csv_path;
    const char *capture = getenv("CEUS_CAPTURE_WIND"), *wind_log = getenv("CEUS_WIND_LOG");
    g_capture_wind = capture && !strcmp(capture, "1");
    g_wind_log = wind_log && !strcmp(wind_log, "1");
    g_wind_shots = getenv("CEUS_SHOT_AT");
    if (!smooth && !log_on && !csv_on && !g_capture_wind && !g_wind_log) return;  // untouched default 30 mode: no hooks, no extra logs
    const GameLibTables *g = gamelib_tables();
    if (!g || !strstr(g->id, BUILD_111)) {
        if (smooth) {
            LOG("[smooth60] build id %s is not 1.1.1; staying at 30 fps\n", g ? g->id : "none");
            atomic_store_explicit(&g_mode, 0, memory_order_relaxed);
        }
        return;
    }
    if ((g_capture_wind || g_wind_log) && frame_rate_hooks_supported() &&
        !game_hook(MAIN_BASE + FN_WIND_UPDATE, hook_capture_wind, &g_orig_wind, "capture_wind"))
        LOG("[wind] capture hook unavailable\n");
    if (smooth) {
        // Install all required hooks first; if any fails, stay cleanly at 30 fps (never half-installed).
        bool ok = true;
        ok = ok && game_hook(MAIN_BASE + FN_RENDER_JOB, hook_29d9130, &g_orig_29d9130, "smooth60_29d9130");
        ok = ok && game_hook(MAIN_BASE + FN_UI2D_STEP, hook_2b433bc, &g_orig_2b433bc, "smooth60_2b433bc");
        ok = ok && game_hook(MAIN_BASE + FN_VFX_STEP, hook_2b8fe98, &g_orig_2b8fe98, "smooth60_2b8fe98");
        ok = ok && game_hook(MAIN_BASE + FN_MAIN_SCENE, hook_main_scene, &g_orig_main_scene, "smooth60_water");
        ok = ok && game_hook(MAIN_BASE + FN_SKY_CONSTS, hook_sky_consts, &g_orig_sky_consts, "smooth60_sky");
        ok = ok && game_hook(MAIN_BASE + FN_LIGHT_CONSTS, hook_light_consts, &g_orig_light_consts, "smooth60_exposure");
        ok = ok && game_hook(MAIN_BASE + FN_POST_UPDATE, hook_post_update, &g_orig_post_update, "smooth60_post");
        ok = ok && game_hook(MAIN_BASE + FN_NOISE_UPDATE, hook_noise_update, &g_orig_noise_update, "smooth60_noise");
        ok = ok && game_hook(MAIN_BASE + FN_DYNRES_STEP, hook_dynres_step, &g_orig_dynres_step, "smooth60_dynres");
        ok = ok && game_hook(MAIN_BASE + FN_STATUS_CHART, hook_status_chart, &g_orig_status_chart, "smooth60_chart");
        ok = ok && game_hook(MAIN_BASE + FN_STATUS_DTOR, hook_status_dtor, &g_orig_status_dtor, "smooth60_chart_dtor");
        ok = ok && game_hook(MAIN_BASE + FN_GFX_CAM_LATE, hook_gfx_cam_late, &g_orig_gfx_cam_late, "smooth60_cam_late");
        ok = ok && game_hook(MAIN_BASE + FN_GFX_CAM_PUSH, hook_gfx_cam_push, &g_orig_gfx_cam_push, "smooth60_cam_push");
        ok = ok && game_hook(MAIN_BASE + FN_FLD_CAM_UPD, hook_fld_cam_upd, &g_orig_fld_cam_upd, "smooth60_fcam_upd");
        ok = ok && game_hook(MAIN_BASE + FN_FLD_CAM_PUSH, hook_fld_cam_push, &g_orig_fld_cam_push, "smooth60_fcam_push");
        ok = ok && game_hook(MAIN_BASE + FN_MESH_SET_MAT, hook_mesh_set_mat, &g_orig_mesh_set_mat, "smooth60_mesh");
        ok = ok && game_hook(MAIN_BASE + FN_SKEL_UPDATE, hook_skel_update, &g_orig_skel_update, "smooth60_skel");
        ok = ok && game_hook(MAIN_BASE + FN_SKEL_DTOR, hook_skel_dtor, &g_orig_skel_dtor, "smooth60_skel_dtor");
        ok = ok && game_hook(MAIN_BASE + FN_VFX_VIEW_INIT, hook_vfx_view_init, &g_orig_vfx_view_init, "smooth60_vfx_vinit");
        ok = ok && game_hook(MAIN_BASE + FN_VFX_VIEW_UPD, hook_vfx_view_upd, &g_orig_vfx_view_upd, "smooth60_vfx_view");
        ok = ok && game_hook(MAIN_BASE + FN_VFX_COMP_LATE, hook_vfx_comp_late, &g_orig_vfx_comp_late, "smooth60_vfx_late");
        ok = ok && game_hook(MAIN_BASE + FN_VFX_COMP_XFM, hook_vfx_comp_xfm, &g_orig_vfx_comp_xfm, "smooth60_vfx_xfm");
        ok = ok && game_hook(MAIN_BASE + FN_SKEL_GET_BONE, hook_skel_get_bone, &g_orig_skel_get_bone, "smooth60_skel_bone");
        ok = ok && game_hook(MAIN_BASE + FN_VFX_SET_MAT, hook_vfx_set_mat, &g_orig_vfx_set_mat, "smooth60_vfx_mat");
        const bool part_60ths = rate()->step % STEP_60TH != 0;
        int n_hooks = 25;
        if (part_60ths) {
            ok = ok && game_hook(MAIN_BASE + FN_VFX_CALC, hook_vfx_calc, &g_orig_vfx_calc, "smooth60_vfx_calc");
            n_hooks++;
        }
        if (cam_every_picture()) {
            ok = ok && game_hook(MAIN_BASE + FN_CAM_TURN, hook_cam_turn, &g_orig_cam_turn, "smooth60_cam_turn");
            n_hooks++;
        }
        if (hud_smooth_enabled()) {
            ok = ok && game_hook(MAIN_BASE + FN_WORLD_TO_SCREEN, hook_world_to_screen, &g_orig_world_to_screen, "smooth60_w2s");
            ok = ok && game_hook(MAIN_BASE + FN_QICON_UPD, hook_qicon_upd, &g_orig_qicon_upd, "smooth60_qicon");
            ok = ok && game_hook(MAIN_BASE + FN_FABH_POS, hook_fabh_pos, &g_orig_fabh_pos, "smooth60_fabh");
            ok = ok && game_hook(MAIN_BASE + FN_ENEMY_PLATE_UPD, hook_enemy_plate_upd, &g_orig_enemy_plate_upd, "smooth60_enemy_plate");
            ok = ok && game_hook(MAIN_BASE + FN_MSGPOP_POS, hook_msgpop_pos, &g_orig_msgpop_pos, "smooth60_msgpop");
            ok = ok && game_hook(MAIN_BASE + FN_BATTLE_HUD_POS1, hook_battle_hud_pos1, &g_orig_battle_hud_pos1, "smooth60_bhud1");
            ok = ok && game_hook(MAIN_BASE + FN_BATTLE_HUD_POS2, hook_battle_hud_pos2, &g_orig_battle_hud_pos2, "smooth60_bhud2");
            ok = ok && game_hook(MAIN_BASE + FN_RETICLE_POS, hook_reticle_pos, &g_orig_reticle_pos, "smooth60_reticle");
            ok = ok && game_hook(MAIN_BASE + FN_RETICLE_LV_POS, hook_reticle_lv_pos, &g_orig_reticle_lv_pos, "smooth60_reticle_lv");
            ok = ok && game_hook(MAIN_BASE + FN_PANE_DTOR, hook_pane_dtor, &g_orig_pane_dtor, "smooth60_pane_dtor");
            n_hooks += 10;
        }
        ok = ok && game_hook(MAIN_BASE + FN_JOB_GRAPH, hook_job_graph, &g_orig_job_graph, "smooth60_job_graph");
        if (!ok) {
            LOG("[smooth60] required hook failed; staying at 30 fps\n");
            atomic_store_explicit(&g_mode, 0, memory_order_release);
            smooth = false;
        } else {
            LOG("[smooth60] enabled (30 Hz ticks, %d Hz draw; slot 1+3 gated at main+%llx, %d/%d hooks)\n", rate()->fps,
                (unsigned long long)FN_JOB_GRAPH, n_hooks, n_hooks);
        }
    }
    if (csv_on) {
        const char *bi = getenv("CEUS_SMOOTH60_BONE");
        if (bi && *bi) g_csv_bone_idx = atoi(bi);
        if (!g_csv_fp) {
            FILE *f = fopen(csv_path, "w");
            if (f) {
                fprintf(f, "frame,phase,drop_i,cam_x,cam_y,cam_z,cam_fx,cam_fy,cam_fz,player_x,player_y,player_z,bone_x,bone_y,bone_z,vfx_cam_x,vfx_cam_y,vfx_cam_z,blend\n");
                fflush(f);
                g_csv_fp = f;
                LOG("[smooth60] csv logging to %s (mode=%d)\n", csv_path, rate()->fps);
                static bool reg_csv;
                if (!reg_csv) { reg_csv = true; atexit(smooth60_atexit); }
            } else {
                LOG("[smooth60] failed to open csv %s\n", csv_path);
            }
        }
        if (g_csv_fp) {
            if (!g_orig_job_graph)
                game_hook(MAIN_BASE + FN_JOB_GRAPH, hook_job_graph, &g_orig_job_graph, "smooth60_job_graph");
            if (!g_orig_29d9130)
                game_hook(MAIN_BASE + FN_RENDER_JOB, hook_29d9130, &g_orig_29d9130, "smooth60_29d9130");
            if (!g_orig_gfx_cam_late)
                game_hook(MAIN_BASE + FN_GFX_CAM_LATE, hook_gfx_cam_late, &g_orig_gfx_cam_late, "smooth60_cam_late");
            if (!g_orig_mesh_set_mat)
                game_hook(MAIN_BASE + FN_MESH_SET_MAT, hook_mesh_set_mat, &g_orig_mesh_set_mat, "smooth60_mesh");
            if (!g_orig_skel_update)
                game_hook(MAIN_BASE + FN_SKEL_UPDATE, hook_skel_update, &g_orig_skel_update, "smooth60_skel");
            if (!g_orig_vfx_view_upd)
                game_hook(MAIN_BASE + FN_VFX_VIEW_UPD, hook_vfx_view_upd, &g_orig_vfx_view_upd, "smooth60_vfx_view");
            game_hook(MAIN_BASE + FN_MODEL_LATE, hook_model_late, &g_orig_model_late, "smooth60_csv_model");
            game_hook(MAIN_BASE + FN_SKEL_LATE, hook_skel_late, &g_orig_skel_late, "smooth60_csv_skel");
        }
    }
    if (log_on) {
        if (!g_orig_job_graph)
            game_hook(MAIN_BASE + FN_JOB_GRAPH, hook_job_graph, &g_orig_job_graph, "smooth60_job_graph");
        int n = 0;
        n += game_hook(MAIN_BASE + FN_SEQ_JOB, hook_c8ee14, &g_orig_c8ee14, "smooth60_c8ee14");
        n += game_hook(MAIN_BASE + FN_PHYS_STEP, hook_2af25b4, &g_orig_2af25b4, "smooth60_2af25b4");
        n += game_hook(MAIN_BASE + FN_RENDER_JOB, hook_29d9130, &g_orig_29d9130, "smooth60_29d9130");
        n += game_hook(MAIN_BASE + FN_UI2D_STEP, hook_2b433bc, &g_orig_2b433bc, "smooth60_2b433bc");
        n += game_hook(MAIN_BASE + FN_VFX_STEP, hook_2b8fe98, &g_orig_2b8fe98, "smooth60_2b8fe98");
        n += game_hook(MAIN_BASE + FN_COMP_UPD, hook_comp_upd, &g_orig_comp_upd, "smooth60_294ddd4");
        n += game_hook(MAIN_BASE + FN_COMP_LATE, hook_comp_late, &g_orig_comp_late, "smooth60_294e5f4");
        game_hook(MAIN_BASE + FN_MAIN_SCENE, hook_main_scene, &g_orig_main_scene, "smooth60_water");
        game_hook(MAIN_BASE + FN_SKY_CONSTS, hook_sky_consts, &g_orig_sky_consts, "smooth60_sky");
        game_hook(MAIN_BASE + FN_LIGHT_CONSTS, hook_light_consts, &g_orig_light_consts, "smooth60_exposure");
        LOG("[smooth60] counter logging enabled (%d/7 test hooks installed, mode=%d)\n", n, rate()->fps);
        static bool reg;
        if (!reg) { reg = true; atexit(smooth60_atexit); }
    }
}
#endif

static void smooth60_report(void) {
    if (!atomic_load_explicit(&g_log, memory_order_relaxed)) return;
    extern uint64_t renderer_present_count(void);
    static uint64_t t0, pc0, tk0, in0, dr0, c0, p0, pns0, r0, u0, v0;
    static float wat0, cld0, str0;
    uint64_t now = plat_now_ns();
    uint64_t pc = renderer_present_count();
    uint64_t tk = atomic_load(&g_ticks), in = atomic_load(&g_inter_frames), dr = atomic_load(&g_dropped_i);
    uint64_t c = atomic_load(&g_cnt_c8ee14), p = atomic_load(&g_cnt_2af25b4), pns = atomic_load(&g_cnt_phys_ns);
    uint64_t r = atomic_load(&g_cnt_29d9130), u = atomic_load(&g_cnt_2b433bc), v = atomic_load(&g_cnt_2b8fe98);
    float wat = 0.0f, cld = 0.0f, str = 0.0f, expa = 0.0f;
    uint32_t wb = atomic_load_explicit(&g_log_water_bits, memory_order_relaxed);
    uint32_t cb = atomic_load_explicit(&g_log_cloud_bits, memory_order_relaxed);
    uint32_t sb = atomic_load_explicit(&g_log_star_bits, memory_order_relaxed);
    uint32_t eb = atomic_load_explicit(&g_log_exp_bits, memory_order_relaxed);
    memcpy(&wat, &wb, sizeof wat);
    memcpy(&cld, &cb, sizeof cld);
    memcpy(&str, &sb, sizeof str);
    memcpy(&expa, &eb, sizeof expa);
    if (!t0 || now < t0) {
        t0 = now, pc0 = pc, tk0 = tk, in0 = in, dr0 = dr;
        c0 = c, p0 = p, pns0 = pns, r0 = r, u0 = u, v0 = v;
        wat0 = wat, cld0 = cld, str0 = str;
        return;
    }
    if (now - t0 < 10000000000ull) return;
    double wall = (double)(now - t0) / 1e9;
    double ps = (double)(pns - pns0) / 1e9;
    double dw = (double)(wat - wat0);
    if (dw < -5000.0) dw += 10000.0;
    double dc = (double)(cld - cld0);
    if (dc < -0.5) dc += 1.0; else if (dc > 0.5) dc -= 1.0;
    double ds = (double)(str - str0);
    if (ds < -0.5) ds += 1.0; else if (ds > 0.5) ds -= 1.0;
    LOG("[smooth60] %.1f s (%d): drawn %llu (%.2f/s) ticks %llu (%.2f/s) inter %llu (%.2f/s) drop_i %llu | "
        "c8ee14 %llu (%.2f/s) 2af25b4 %llu (%.2f/s s0=%.3fs %.3fs/s) 29d9130 %llu (%.2f/s) "
        "2b433bc %llu (%.2f/s) 2b8fe98 %llu (%.2f/s)\n",
        wall, rate()->fps,
        (unsigned long long)(pc - pc0), (pc - pc0) / wall,
        (unsigned long long)(tk - tk0), (tk - tk0) / wall,
        (unsigned long long)(in - in0), (in - in0) / wall,
        (unsigned long long)(dr - dr0),
        (unsigned long long)(c - c0), (c - c0) / wall,
        (unsigned long long)(p - p0), (p - p0) / wall, ps, ps / wall,
        (unsigned long long)(r - r0), (r - r0) / wall,
        (unsigned long long)(u - u0), (u - u0) / wall,
        (unsigned long long)(v - v0), (v - v0) / wall);
    LOG("[smooth60] step3: water_dt=%.4f/s (val=%.3f) cloud_dt=%.6f/s star_dt=%.6f/s exp_a=%.5f | "
        "cam %llu/%llu obj %llu/%llu skel %llu/%llu vfx_view %llu emit %llu/%llu\n",
        dw / wall, wat, dc / wall, ds / wall, expa,
        (unsigned long long)atomic_load(&g_cam_mix_cnt), (unsigned long long)atomic_load(&g_cam_cut_cnt),
        (unsigned long long)atomic_load(&g_obj_mix_cnt), (unsigned long long)atomic_load(&g_obj_cut_cnt),
        (unsigned long long)atomic_load(&g_skel_mix_cnt), (unsigned long long)atomic_load(&g_skel_cut_cnt),
        (unsigned long long)atomic_load(&g_vfx_view_cnt),
        (unsigned long long)atomic_load(&g_emit_mix_cnt), (unsigned long long)atomic_load(&g_emit_cut_cnt));
#ifndef FRAME_RATE_TEST
    if (frame_rate_is_smooth()) log_frame_i_summary();
#endif
    t0 = now, pc0 = pc, tk0 = tk, in0 = in, dr0 = dr;
    c0 = c, p0 = p, pns0 = pns, r0 = r, u0 = u, v0 = v;
    wat0 = wat, cld0 = cld, str0 = str;
}

extern _Atomic uint64_t g_game_time_ns, g_game_frames, g_fg_presents;  // runtime/hle/framepace.c

static void pace_report(void) {
    static int every = -1;
    if (every < 0) every = ENV("CEUS_SPEED_LOG") ? atoi(ENV("CEUS_SPEED_LOG")) : 10;
    static const char *const vs[] = {"off (mailbox)", "on", "off (immediate)"};
    const char *vsync = vs[g_settings.vsync >= 0 && g_settings.vsync < 3 ? g_settings.vsync : 0];
    static struct { int vsync, aspect, fov, res; } last = {-1, -1, -1, -1};
    if (last.vsync != g_settings.vsync || last.aspect != g_settings.aspect || last.fov != g_settings.fov ||
        last.res != g_settings.res_mode) {
        if (last.vsync >= 0)
            LOG("[settings] changed: vsync %s, aspect %s, fov %d, resolution %s\n", vsync,
                g_settings.aspect == ASPECT_ORIGINAL ? "16:9" : "unlocked", g_settings.fov, settings_res_name(g_settings.res_mode));
        last.vsync = g_settings.vsync, last.aspect = g_settings.aspect, last.fov = g_settings.fov, last.res = g_settings.res_mode;
    }
    if (!every) return;
    extern uint64_t renderer_present_count(void);
    static uint64_t t0, gt0, gf0, pc0, fg0;
    const bool smooth = frame_rate_is_smooth();
    char clock[40] = "30 fps (fixed dt)";
    if (smooth) snprintf(clock, sizeof clock, "30 ticks / %d fps (smooth60)", rate()->fps);
    uint64_t now = plat_now_ns(), pc = renderer_present_count(), fg = g_fg_presents;
    uint64_t gf = smooth ? atomic_load(&g_ticks) : g_game_frames;
    uint64_t gt = smooth ? gf * TICK_NS : g_game_time_ns;
    if (!t0 || now < t0) { t0 = now, gt0 = gt, gf0 = gf, pc0 = pc, fg0 = fg; return; }
    if (now - t0 < (uint64_t)every * 1000000000ull) return;
    double wall = (double)(now - t0) / 1e9, game = (double)(gt - gt0) / 1e9, ratio = game / wall;
    uint64_t frames = gf - gf0;
    double drawn = (double)(pc - pc0) / wall, shown = (double)(pc - pc0 + fg - fg0) / wall;
    LOG("[speed] %.0f s: game time %.2fx real time%s (%llu game frames, %.1f ms each), %.1f fps drawn, %.1f fps on screen, "
        "clock %s, present interval %d (paced), vsync %s\n", wall, ratio,
        !frames ? " (clock not running: loading / start screen)" : ratio > 1.15 ? " <- FASTER than real time" :
        ratio < 0.85 ? " <- slow motion" : "",
        (unsigned long long)frames, frames ? (double)(gt - gt0) / 1e6 / (double)frames : 0.0, drawn, shown,
        clock, frame_rate_vsyncs(), vsync);
    t0 = now, gt0 = gt, gf0 = gf, pc0 = pc, fg0 = fg;
}

// Keep Zonith's absolute slots, repaying a small missed deadline over several frames (at most 0.325 ms per slot).
// The period is one picture of the chosen mode.
void pace_present(void) {
    extern __thread uint64_t g_blocked_ns;
    extern uint64_t renderer_present_count(void);
    if (g_csv_fp) csv_emit_frame(renderer_present_count());
    pace_report();
    smooth60_report();
    const uint64_t period = frame_rate_period_ns();
    uint64_t now = plat_now_ns();
    if (g_pace_due > now && g_pace_due - now <= period) {
        const uint64_t start = now;
        plat_sleep_until_ns(g_pace_due);
        now = plat_now_ns();
        g_blocked_ns += now - start;
    } else {
        g_pace_due = now;
    }
    if (!g_pace_slot || now < g_pace_slot || now - g_pace_slot > rate()->slack_ns) g_pace_slot = g_pace_due = now;
    g_pace_slot += period;
    g_pace_due += period - 325000ull;
    if (g_pace_due < g_pace_slot) g_pace_due = g_pace_slot;
}
