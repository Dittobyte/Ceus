// The shared scene observers supply copied positions, including dry probes.
#include "remaster_grass.h"
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

extern uint64_t renderer_exec_frame(void);

typedef struct {
    uint64_t id;
    float xyz[3], trail[3], radius, rank;
} Foot;

typedef struct {
    uint64_t id;
    float time[4], eye[4];
    float chest[4], riding;
    float body[REMASTER_GRASS_BODIES][4], trail[REMASTER_GRASS_BODIES][4];
    float trail_pos[REMASTER_GRASS_TRAILS][4], trail_dir[REMASTER_GRASS_TRAILS][4];
    float weather[4];
} Snapshot;

typedef struct {
    float pos[4]; // xyz (m), w = birth time s (0 unused)
    float dir[4]; // xz normalized travel dir, y = radius m, w = base recovery duration s
} TrailStamp;

// Only the two callbacks touch pending, feet, and trail_ring, under the shared scene lock.
// The renderer takes just the snapshot lock and never follows guest pointers.
static Foot pending[256], feet[REMASTER_GRASS_BODIES];
static TrailStamp trail_ring[REMASTER_GRASS_TRAILS];
static unsigned trail_cursor;
static float last_stamp_xyz[3];
static bool has_last_stamp;
static unsigned count;
static Snapshot current, previous;
static pthread_mutex_t snapshot_lock = PTHREAD_MUTEX_INITIALIZER;
static _Atomic int live_weather = 1;
static float weather_cur[4];
static bool weather_init;
static int last_forced_weather;

void remaster_grass_set_weather(int weather) {
    atomic_store_explicit(&live_weather, (weather >= 1 && weather <= 8) ? weather : 1, memory_order_relaxed);
}

int remaster_grass_weather(void) {
    return atomic_load_explicit(&live_weather, memory_order_relaxed);
}

void remaster_grass_observe(uint64_t id, const float xyz[3]) {
    if (!id) return;
    unsigned i = 0;
    while (i < count && pending[i].id != id) i++;
    if (i == sizeof pending / sizeof *pending) return;
    if (i == count) count++;
    pending[i].id = id;
    memcpy(pending[i].xyz, xyz, sizeof pending[i].xyz);
}

static float distance2(const float *a, const float *b) {
    float x = a[0]-b[0], y = a[1]-b[1], z = a[2]-b[2];
    return x*x + y*y + z*z;
}

static void select_feet(const float *eye, uint64_t player, uint64_t ride) {
    memset(feet, 0, sizeof feet);
    for (unsigned i = 0; i < count; i++) {
        Foot p = pending[i];
        p.radius = p.id == ride ? 1.1f : 0.8f;
        p.rank = p.id == player ? -2 : p.id == ride ? -1 : distance2(p.xyz, eye);
        int j = 0;
        while (j < REMASTER_GRASS_BODIES && feet[j].id && feet[j].rank <= p.rank) j++;
        if (j == REMASTER_GRASS_BODIES) continue;
        memmove(feet+j+1, feet+j, (REMASTER_GRASS_BODIES-1-j) * sizeof *feet);
        feet[j] = p;
    }
    count = 0;
}

void remaster_grass_advance(const RemasterFrame *f, uint64_t frame_id, uint64_t player_id,
                            uint64_t ride_id, bool inter, float blend) {
    Snapshot next = {.id = frame_id};
    memcpy(next.time, f->time, sizeof next.time);
    memcpy(next.eye, f->eye, sizeof next.eye);
    bool still = remaster_still();
    if (!f->time[3] || current.time[2] != f->time[2] || still) {
        memset(feet, 0, sizeof feet);
        memset(trail_ring, 0, sizeof trail_ring);
        trail_cursor = 0;
        has_last_stamp = false;
        count = 0;
    }
    Foot old[REMASTER_GRASS_BODIES];
    memcpy(old, feet, sizeof old);
    if (!inter) select_feet(f->eye, player_id, ride_id);
    float follow = still ? 1.0f : 1.0f - expf(-f->time[1] / 0.19f);
    float primary_xyz[3] = {0}, primary_rad = 0.0f;
    bool has_primary = false;
    for (int i = 0; i < REMASTER_GRASS_BODIES && feet[i].id; i++) {
        Foot *p = feet+i;
        const Foot *q = NULL;
        for (int j = 0; j < REMASTER_GRASS_BODIES && old[j].id; j++) {
            if (p->id == old[j].id && distance2(p->xyz, old[j].xyz) <= 16) {
                q = old+j;
                break;
            }
        }
        for (int k = 0; k < 3; k++) {
            float x = q ? (1 - blend) * q->xyz[k] + blend * p->xyz[k] : p->xyz[k];
            p->trail[k] = q ? q->trail[k] + follow * (x - q->trail[k]) : x;
            next.body[i][k] = x;
            next.trail[i][k] = p->trail[k];
        }
        next.body[i][3] = p->radius;
        if (p->id == player_id || (p->id == ride_id && !next.chest[3])) {
            memcpy(next.chest, next.body[i], 12);
            next.chest[1] += p->id == player_id ? 1.05f : 1.8f;
            next.chest[3] = 1;
            next.riding = ride_id ? .35f : 0;
            memcpy(primary_xyz, next.body[i], sizeof primary_xyz);
            primary_rad = p->id == ride_id ? 1.15f : 0.85f;
            has_primary = true;
        }
        next.trail[i][3] = 1;
    }
    // Persistent staggered-rebound footprint ring buffer for player/ride traversal.
    if (!still && !inter && f->time[3] && has_primary && f->time[0] > 0.0f) {
        if (!has_last_stamp) {
            memcpy(last_stamp_xyz, primary_xyz, sizeof last_stamp_xyz);
            has_last_stamp = true;
        } else {
            float dx = primary_xyz[0] - last_stamp_xyz[0];
            float dy = primary_xyz[1] - last_stamp_xyz[1];
            float dz = primary_xyz[2] - last_stamp_xyz[2];
            float d2 = dx * dx + dy * dy + dz * dz;
            if (d2 > 16.0f) {
                // Teleport / cut: reset trail cleanly.
                memset(trail_ring, 0, sizeof trail_ring);
                trail_cursor = 0;
                memcpy(last_stamp_xyz, primary_xyz, sizeof last_stamp_xyz);
            } else if (d2 >= 0.35f * 0.35f) {
                float hlen = sqrtf(dx * dx + dz * dz);
                float dirx = hlen > 1e-4f ? dx / hlen : 0.0f;
                float dirz = hlen > 1e-4f ? dz / hlen : 0.0f;
                TrailStamp *st = &trail_ring[trail_cursor % REMASTER_GRASS_TRAILS];
                st->pos[0] = primary_xyz[0];
                st->pos[1] = primary_xyz[1];
                st->pos[2] = primary_xyz[2];
                st->pos[3] = f->time[0];
                st->dir[0] = dirx;
                st->dir[1] = primary_rad;
                st->dir[2] = dirz;
                st->dir[3] = 3.6f; // Base recovery duration (s); staggered per clump/blade in shader.
                trail_cursor++;
                memcpy(last_stamp_xyz, primary_xyz, sizeof last_stamp_xyz);
            }
        }
        // Expire stamps well past the maximum staggered recovery window (~6.5 s).
        for (int i = 0; i < REMASTER_GRASS_TRAILS; i++) {
            float born = trail_ring[i].pos[3];
            if (born > 0.0f && (f->time[0] < born || f->time[0] - born > 7.0f)) {
                memset(&trail_ring[i], 0, sizeof trail_ring[i]);
            }
        }
    }
    for (int i = 0; i < REMASTER_GRASS_TRAILS; i++) {
        memcpy(next.trail_pos[i], trail_ring[i].pos, sizeof next.trail_pos[i]);
        memcpy(next.trail_dir[i], trail_ring[i].dir, sizeof next.trail_dir[i]);
    }
    // Weather-reactive surface factors: (rain_wetness, puddle_fill, snow_dust, storm_intensity).
    // Instant snap on area load, forced-weather change, or CEUS_REMASTER_STILL=1; smooth slew live.
    if (!remaster_weather_surfaces_enabled()) {
        memset(weather_cur, 0, sizeof weather_cur);
        weather_init = false;
    } else {
        int forced = remaster_weather_force_id();
        int eff = forced ? forced : remaster_grass_weather();
        float target[4];
        remaster_weather_targets(eff, target);
        bool snap = !weather_init || !f->time[3] || current.time[2] != f->time[2] || still ||
                    forced != last_forced_weather;
        last_forced_weather = forced;
        if (snap) {
            memcpy(weather_cur, target, sizeof weather_cur);
            weather_init = true;
        } else {
            float dt = fmaxf(0.0f, f->time[1]);
            for (int k = 0; k < 4; k++) {
                float tau = target[k] > weather_cur[k] ? (k == 1 ? 6.5f : 4.0f) : 8.0f;
                float alpha = dt > 0.0f ? (1.0f - expf(-dt / tau)) : 0.0f;
                weather_cur[k] += alpha * (target[k] - weather_cur[k]);
                if (target[k] == 0.0f && weather_cur[k] < 1e-4f) weather_cur[k] = 0.0f;
                if (weather_cur[k] < 0.0f) weather_cur[k] = 0.0f;
                if (weather_cur[k] > 1.0f) weather_cur[k] = 1.0f;
            }
        }
    }
    memcpy(next.weather, weather_cur, sizeof next.weather);
    pthread_mutex_lock(&snapshot_lock);
    if (current.id != frame_id) previous = current;
    current = next;
    pthread_mutex_unlock(&snapshot_lock);
}

void remaster_grass_scene_fill(RemasterGrass *g) {
    uint64_t id = renderer_exec_frame();
    pthread_mutex_lock(&snapshot_lock);
    const Snapshot *s = id != current.id && id == previous.id ? &previous : &current;
    memcpy(g->time, s->time, sizeof g->time);
    memcpy(g->eye, s->eye, sizeof g->eye);
    memcpy(g->body, s->body, sizeof g->body);
    memcpy(g->trail, s->trail, sizeof g->trail);
    memcpy(g->trail_pos, s->trail_pos, sizeof g->trail_pos);
    memcpy(g->trail_dir, s->trail_dir, sizeof g->trail_dir);
    if (!remaster_weather_surfaces_enabled()) {
        memset(g->weather, 0, sizeof g->weather);
    } else if (s->id == 0 && remaster_weather_force_id() != 0) {
        remaster_weather_targets(remaster_weather_force_id(), g->weather);
    } else {
        memcpy(g->weather, s->weather, sizeof g->weather);
    }
    pthread_mutex_unlock(&snapshot_lock);
}

void remaster_grass_chest(float body[4], float *riding) {
    uint64_t id = renderer_exec_frame();
    pthread_mutex_lock(&snapshot_lock);
    const Snapshot *s = id != current.id && id == previous.id ? &previous : &current;
    memcpy(body, s->chest, sizeof s->chest);
    *riding = s->riding;
    pthread_mutex_unlock(&snapshot_lock);
}
