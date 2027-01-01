// The shared scene observers supply copied positions, including dry probes.
#include "remaster_grass.h"
#include <math.h>
#include <pthread.h>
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
} Snapshot;

// Only the two callbacks touch pending and feet, under the shared scene lock.
// The renderer takes just the snapshot lock and never follows guest pointers.
static Foot pending[256], feet[REMASTER_GRASS_BODIES];
static unsigned count;
static Snapshot current, previous;
static pthread_mutex_t snapshot_lock = PTHREAD_MUTEX_INITIALIZER;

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
    if (!f->time[3] || current.time[2] != f->time[2]) {
        memset(feet, 0, sizeof feet);
        count = 0;
    }
    Foot old[REMASTER_GRASS_BODIES];
    memcpy(old, feet, sizeof old);
    if (!inter) select_feet(f->eye, player_id, ride_id);
    float follow = remaster_still() ? 1.0f : 1.0f - expf(-f->time[1] / 0.19f);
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
        }
        next.trail[i][3] = 1;
    }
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
