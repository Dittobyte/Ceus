// World-projected 2D HUD icon smoothing for 45/60 FPS modes (CEUS_SMOOTH60_HUD).
// Pure C11, self-contained so standalone unit tests exercise the exact production logic.
#pragma once

#include <math.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define HUD_SMOOTH_MAX 128

typedef struct {
    uint64_t pane;
    uint64_t subject;  // what the pane marks, where one pane marks one thing after another (the capture reticle); or 0
    uint64_t last_tick;
    float cur_world[3];
    float prev_world[3];
    float off_x, off_y;
    float min_y, max_y;
    bool has_prev;
    bool has_clamp_y;
} HudSmoothEntry;

typedef struct {
    HudSmoothEntry entries[HUD_SMOOTH_MAX];
    int count;
} HudSmoothTable;

static inline bool hud_smooth_parse_env(const char *val) {
    if (val && *val && strcmp(val, "0") == 0) return false;
    return true;
}

static inline bool hud_smooth_enabled(void) {
    static _Atomic int g_hud_smooth_env = -1;
    int v = atomic_load_explicit(&g_hud_smooth_env, memory_order_relaxed);
    if (v < 0) {
        v = hud_smooth_parse_env(getenv("CEUS_SMOOTH60_HUD")) ? 1 : 0;
        atomic_store_explicit(&g_hud_smooth_env, v, memory_order_relaxed);
    }
    return v != 0;
}

static inline void hud_smooth_clear(HudSmoothTable *t) {
    if (!t) return;
    memset(t, 0, sizeof *t);
}

static inline bool hud_smooth_evict(HudSmoothTable *t, uint64_t pane) {
    if (!t || !pane) return false;
    for (int i = 0; i < HUD_SMOOTH_MAX; i++) {
        if (t->entries[i].pane == pane) {
            memset(&t->entries[i], 0, sizeof t->entries[i]);
            if (t->count > 0) t->count--;
            return true;
        }
    }
    return false;
}

// A pane with a new subject starts over there: between two Pokemon less than the warp cut apart it would slide.
static inline void hud_smooth_record(HudSmoothTable *t, uint64_t pane, uint64_t subject, uint64_t tick,
                                     const float world[3], float off_x, float off_y,
                                     bool has_clamp_y, float min_y, float max_y) {
    if (!t || !pane || !world) return;
    HudSmoothEntry *e = NULL;
    HudSmoothEntry *empty = NULL;
    HudSmoothEntry *oldest = &t->entries[0];
    for (int i = 0; i < HUD_SMOOTH_MAX; i++) {
        HudSmoothEntry *p = &t->entries[i];
        if (p->pane == pane) {
            e = p;
            break;
        }
        if (p->pane == 0 && !empty) empty = p;
        if (p->last_tick < oldest->last_tick) oldest = p;
    }
    if (!e) {
        if (empty) {
            e = empty;
            t->count++;
        } else {
            e = oldest;
        }
        memset(e, 0, sizeof *e);
        e->pane = pane;
        e->last_tick = tick;
        e->has_prev = false;
    } else if (e->last_tick != tick) {
        if (e->last_tick && e->last_tick + 1 == tick && e->subject == subject) {
            e->prev_world[0] = e->cur_world[0];
            e->prev_world[1] = e->cur_world[1];
            e->prev_world[2] = e->cur_world[2];
            e->has_prev = true;
        } else {
            e->has_prev = false;
        }
        e->last_tick = tick;
    } else if (e->subject != subject) {
        e->has_prev = false;  // (twice in one tick)
    }
    e->subject = subject;
    e->cur_world[0] = world[0];
    e->cur_world[1] = world[1];
    e->cur_world[2] = world[2];
    e->off_x = off_x;
    e->off_y = off_y;
    e->has_clamp_y = has_clamp_y;
    e->min_y = min_y;
    e->max_y = max_y;
}

static inline void hud_smooth_eval_pos(const HudSmoothEntry *e, bool is_inter, float blend,
                                       float out_world[3]) {
    if (!e || !out_world) return;
    if (!is_inter && blend < 1.0f && e->has_prev) {
        const float dx = e->cur_world[0] - e->prev_world[0];
        const float dy = e->cur_world[1] - e->prev_world[1];
        const float dz = e->cur_world[2] - e->prev_world[2];
        const float d2 = dx * dx + dy * dy + dz * dz;
        if (d2 <= 16.0f) {  // <= 4.0 m warp cut (matches mesh/emitter smoothing)
            out_world[0] = e->prev_world[0] + dx * blend;
            out_world[1] = e->prev_world[1] + dy * blend;
            out_world[2] = e->prev_world[2] + dz * blend;
            return;
        }
    }
    out_world[0] = e->cur_world[0];
    out_world[1] = e->cur_world[1];
    out_world[2] = e->cur_world[2];
}

// Column-major P * (V * vec4(world, 1.0f)) -> UI pane coordinates [-960..960] x [-540..540] + offset.
static inline bool hud_smooth_project(const float V[16], const float P[16], const float world[3],
                                      float off_x, float off_y, bool has_clamp_y,
                                      float min_y, float max_y,
                                      float *out_ui_x, float *out_ui_y) {
    if (!V || !P || !world || !out_ui_x || !out_ui_y) return false;
    const float x = world[0], y = world[1], z = world[2];
    const float vx = V[0] * x + V[4] * y + V[8] * z + V[12];
    const float vy = V[1] * x + V[5] * y + V[9] * z + V[13];
    const float vz = V[2] * x + V[6] * y + V[10] * z + V[14];
    const float vw = V[3] * x + V[7] * y + V[11] * z + V[15];

    const float cx = P[0] * vx + P[4] * vy + P[8] * vz + P[12] * vw;
    const float cy = P[1] * vx + P[5] * vy + P[9] * vz + P[13] * vw;
    const float cw = P[3] * vx + P[7] * vy + P[11] * vz + P[15] * vw;

    if (!isfinite(cw) || cw <= 1e-6f) return false;

    const float inv_w = 1.0f / cw;
    float ui_x = cx * inv_w * 960.0f + off_x;
    float ui_y = cy * inv_w * 540.0f + off_y;
    if (!isfinite(ui_x) || !isfinite(ui_y)) return false;

    if (has_clamp_y && min_y <= max_y) {
        if (ui_y > max_y) ui_y = max_y;
        else if (ui_y < min_y) ui_y = min_y;
    }

    *out_ui_x = ui_x;
    *out_ui_y = ui_y;
    return true;
}
