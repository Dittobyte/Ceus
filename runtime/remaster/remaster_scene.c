// Observe the game's own water probes and the view used by the main scene.
// Only values cross the guest / renderer boundary. No game calls or retained objects.
#ifndef _WIN32
#define _GNU_SOURCE
#include <sys/uio.h>
#include <unistd.h>
#else
#include <windows.h>
#endif
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "remaster.h"
#include "remaster_trees.h"
#include "remaster_grass.h"
#include "remaster_particles.h"
#include "../frame_rate.h"
#include "../nvn/output_scale.h"
#include "../gamelib.h"
#include "../hook.h"

#define MAIN_SCENE     (MAIN_BASE + 0x29fa554)
#define DEPTH_LATE     (MAIN_BASE + 0x172ee34)
#define MAP_JUMP       (MAIN_BASE + 0x42ef5e4)
#define VIEW_MANAGER   (MAIN_BASE + 0x42ef5a8)
#define MAIN_VIEW_HASH 0x6723799257d05608ull
#define GAME_MANAGER   (MAIN_BASE + 0x42a7000)
#define HANDLE_POOL    (MAIN_BASE + 0x42a6e10)

typedef struct {
    uint64_t id;
    float x, y, z, radius;
    bool entered;
} Contact;

typedef struct {
    Contact at;
    float distance;
    uint64_t last;
} Track;

typedef struct {
    float x, z, strength;
    uint64_t born, id;
} Ring;

extern uint64_t renderer_present_count(void);
extern uint64_t renderer_exec_frame(void);

static GuestFn scene_original, depth_original;
static bool armed, trace;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct {
    RemasterFrame frame;
    // Render command translation may trail the game thread by one present.
    RemasterFrame previous;
    uint64_t frame_id, previous_id;
    uint64_t clock;  // 1/180 s (frame_rate.h)
    bool unknown;
    unsigned probes;
    int area;
    bool open;  // (not a cave or a room)
    Contact wet[256];
    unsigned count;
    Track tracks[REMASTER_BODIES];
    Ring rings[REMASTER_RINGS];
    unsigned next;
    uint64_t cur_player_id, cur_ride_id;
    bool obs_valid, obs_submerged, obs_entered;
    float obs_pos[3], obs_water_y;
    bool p_has_prev;
    float p_prev_pos[3];
    ParticleView p_cur, p_prev;
} scene;

// The field, handles and views can go away during loading. As in the console,
// reject a stale or unreadable link, including on the live-enable path.
static bool read_at(uint64_t a, void *out, size_t size) {
    if (a < GUEST_LO || a >= GUEST_HI || size > GUEST_HI - a) return false;
#ifdef _WIN32
    SIZE_T n;
    return ReadProcessMemory(GetCurrentProcess(), (void *)a, out, size, &n) && n == size;
#elif defined(__linux__)
    struct iovec dst = {out, size}, src = {(void *)a, size};
    return process_vm_readv(getpid(), &dst, 1, &src, 1, 0) == (ssize_t)size;
#else
    return false;
#endif
}

static uint64_t ptr(uint64_t a) {
    uint64_t x;
    return read_at(a, &x, sizeof x) ? x : 0;
}

static bool position(uint64_t a, float xyz[3]) {
    return read_at(a, xyz, 12) && fabsf(xyz[0]) < 10000 &&
           fabsf(xyz[1]) < 10000 && fabsf(xyz[2]) < 10000;
}

static bool main_eye(float eye[4]) {
    // Look up Main by name, since the first view can belong to another camera.
    uint64_t vm = ptr(VIEW_MANAGER), buckets = ptr(vm + 0x98), n = ptr(vm + 0xa0);
    if (!buckets || !n || n > 65536) return false;
    uint64_t node = ptr(ptr(buckets + 8 * (MAIN_VIEW_HASH % n)));
    for (int i = 0; node && i < 64; i++, node = ptr(node)) {
        if (ptr(node + 0x10) != MAIN_VIEW_HASH) continue;
        uint32_t slot;
        uint64_t views = ptr(vm + 0x60), end = ptr(vm + 0x68);
        if (!views || end <= views || end - views > 0x4000 ||
            !read_at(node + 0x30, &slot, 4) || slot >= (end - views) / 32) return false;
        uint64_t view = ptr(views + slot * 32);
        uint8_t active;
        return read_at(view + 0xd0, &active, 1) && active && position(view + 0x40, eye);
    }
    return false;
}

static uint64_t object(uint64_t handle) {
    uint32_t refs;
    if (!read_at(handle + 12, &refs, 4) || !refs) return 0;
    uint64_t base = ptr(handle + 0x18);
    return base > 0x50 && ptr(base + 8) == handle ? base - 0x50 : 0;
}

static int area_id(const char *name) {
    if (strncmp(name, "ha_area0", 8) || !name[8] || (name[9] && name[9] != '_')) return 0;
    if (name[8] == '0') return 6;
    return name[8] >= '1' && name[8] <= '5' ? name[8] - '0' : 0;
}

// With the scene log on, print the running processes whenever the list changes.
static void log_processes(uint64_t list, uint64_t count) {
    static char last[256];
    char now[256];
    int n = snprintf(now, sizeof now, "%llu:", (unsigned long long)count);
    for (uint64_t i = 0; i < count && i < 8; i++) {
        uint64_t type = ptr(ptr(list + i * 8));
        n += snprintf(now + n, sizeof now - n, " %llx", (unsigned long long)(type > MAIN_BASE ? type - MAIN_BASE : type));
    }
    if (!strcmp(now, last)) return;
    strcpy(last, now);
    LOG("[remaster] processes %s\n", now);
}

static uint64_t field_modules(void) {
    uint64_t pm = ptr(ptr(GAME_MANAGER) + 0xc0);
    // A tutorial or another window runs as its own process next to the field.
    uint64_t list = ptr(pm + 0xc0), count = ptr(pm + 0xc8), field = 0;
    for (uint64_t i = 0; i < count && i < 16; i++) {
        uint64_t process = ptr(list + i * 8);
        if (ptr(process) == MAIN_BASE + 0x4155a10) { field = process; break; }
    }
    if (trace) log_processes(list, count);
    if (!field) return 0;
    // Resolve the full generation-tagged area id, without acquiring a reference.
    uint64_t id = ptr(ptr(field + 0xd0) + 0x1c8), pool = ptr(HANDLE_POOL);
    if (!id || !pool || (uint32_t)id >= ptr(pool + 0xb0)) return 0;
    uint64_t i = ptr(pool + 0xa8) + (uint32_t)id;
    uint64_t handle = ptr(ptr(pool + 0x70) + (i >> 7) * 8) + (i & 127) * 32;
    if (ptr(handle) != id || ptr(handle + 0x10) != MAIN_BASE + 0x42b1400) return 0;
    return ptr(object(handle) + 0x70);
}

static bool field_area(uint64_t modules) {
    uint64_t setting = ptr(modules + 0xa8);
    char name[64];
    if (!setting || !read_at(ptr(ptr(setting + 0x68) + 0x60), name, sizeof name) ||
        !*name || !memchr(name, 0, sizeof name) ||
        strspn(name, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-.") != strlen(name))
        return false;
    int area = area_id(name);
    if (!area && !scene.unknown) {
        LOG("[remaster] unknown area %.63s, using default\n", name);
        scene.unknown = true;
    }
    scene.area = area;
    scene.open = area && !name[9];
    return true;
}

static bool submerged(uint64_t component, float *level) {
    uint8_t valid;
    float depth;
    return read_at(component + 0x290, &valid, 1) && valid &&
           read_at(component + 0x2c4, &depth, 4) && depth > 0 && depth < 10000 &&
           read_at(component + 0x2a4, level, 4) && fabsf(*level) < 10000;
}

static void depth_late(Cpu *cpu) {
    bool water = armed && remaster_on("water"), particles = armed && remaster_on("particles");
    bool grass = armed && (remaster_on("grass") || remaster_on("trees") || remaster_on("flowers") || remaster_on("ground"));
    if (!water && !grass && !particles) { __attribute__((musttail)) return depth_original(cpu); }
    uint64_t component = cpu->x[0];
    float level;
    bool was_wet = (water || particles) && submerged(component, &level);
    depth_original(cpu);
    if (trace) {
        pthread_mutex_lock(&lock);
        scene.probes++;
        pthread_mutex_unlock(&lock);
    }
    uint64_t owner = ptr(component + 0x1a8), obj = object(owner), id = ptr(owner);
    float p[3];
    if (!obj || !id || !position(obj + 0xa0, p)) return;
    pthread_mutex_lock(&lock);
    if (grass) remaster_grass_observe(id, p);
    bool is_wet = (water || particles) && submerged(component, &level);
    if (particles && ((scene.cur_ride_id && id == scene.cur_ride_id) || (!scene.cur_ride_id && scene.cur_player_id && id == scene.cur_player_id))) {
        scene.obs_valid = true;
        memcpy(scene.obs_pos, p, 12);
        scene.obs_submerged = is_wet;
        scene.obs_entered = is_wet && !was_wet;
        scene.obs_water_y = is_wet ? level : 0.f;
    }
    if (!water || !is_wet) {
        pthread_mutex_unlock(&lock);
        return;
    }
    unsigned i = 0;
    while (i < scene.count && scene.wet[i].id != id) i++;
    if (i < sizeof scene.wet / sizeof *scene.wet) {
        if (i == scene.count) scene.count++;
        scene.wet[i] = (Contact){id, p[0], level, p[2], 0.32f, !was_wet};
    }
    pthread_mutex_unlock(&lock);
}

#define RING_COOLDOWN (11 * FRAME_UNITS_PER_SECOND / 60)
#define RING_LIFE     (84 * FRAME_UNITS_PER_SECOND / 60)

static float square(float x) { return x * x; }

static float distance2(Contact p, const float eye[4]) {
    return square(p.x - eye[0]) + square(p.y - eye[1]) + square(p.z - eye[2]);
}

static void ripple(Contact p, float strength) {
    if (remaster_still()) return;
    Ring *ring = &scene.rings[scene.next++ % REMASTER_RINGS];
    *ring = (Ring){p.x, p.z, strength, scene.clock, p.id};
    if (trace) LOG("[remaster] ring %.2f %.2f strength %.1f at %.3f\n",
                   p.x, p.z, strength, scene.clock / (double)FRAME_UNITS_PER_SECOND);
}

static void tick(const float eye[4], uint64_t player, uint64_t ride) {
    Track nearest[REMASTER_BODIES] = {0};
    for (unsigned i = 0; i < scene.count; i++) {
        Contact p = scene.wet[i];
        // Nominal contact radii in metres. The depth probe has no mesh width.
        if (p.id == player) p.radius = 0.22f;
        if (p.id == ride) p.radius = 0.65f;
        int j = 0;
        float d = distance2(p, eye);
        while (j < REMASTER_BODIES && nearest[j].at.id && distance2(nearest[j].at, eye) <= d) j++;
        if (j == REMASTER_BODIES) continue;
        memmove(nearest + j + 1, nearest + j, (REMASTER_BODIES - 1 - j) * sizeof *nearest);
        nearest[j] = (Track){.at = p};
    }
    for (int i = 0; i < REMASTER_BODIES && nearest[i].at.id; i++) {
        Track *t = nearest + i;
        Contact p = t->at;
        for (int j = 0; j < REMASTER_BODIES; j++) {
            Track old = scene.tracks[j];
            if (old.at.id != p.id) continue;
            float step = hypotf(p.x - old.at.x, p.z - old.at.z);
            if (step <= 4.0f) {
                t->last = old.last;
                t->distance = old.distance + step;
            }
            break;
        }
        // A probe can alternate wet/dry on the shoreline. Keep the cooldown
        // on re-entry even though the dry tick removed this body's track.
        if (p.entered) {
            for (int j = 0; j < REMASTER_RINGS; j++)
                if (scene.rings[j].id == p.id && scene.rings[j].born > t->last)
                    t->last = scene.rings[j].born;
        }
        if ((p.entered || t->distance >= 0.55f) && (!t->last || scene.clock - t->last >= RING_COOLDOWN)) {
            ripple(p, p.entered ? 1.6f : 0.8f);
            t->last = scene.clock;
            t->distance = 0;
        }
    }
    memcpy(scene.tracks, nearest, sizeof nearest);
}
static void water_frame(RemasterFrame *f, bool valid, int previous_area, uint64_t player_id, uint64_t ride_id,
                        bool inter, float blend, bool still) {
    if (!valid || previous_area != scene.area) {
        memset(scene.tracks, 0, sizeof scene.tracks);
        memset(scene.rings, 0, sizeof scene.rings);
    }
    if (still) memset(scene.rings, 0, sizeof scene.rings);
    Track previous[REMASTER_BODIES];
    memcpy(previous, scene.tracks, sizeof previous);
    if (valid && !inter) tick(f->eye, player_id, ride_id);
    for (int i = 0; i < REMASTER_BODIES; i++) {
        Contact p = scene.tracks[i].at;
        if (!p.id) break;
        if (blend < 1) {
            for (int j = 0; j < REMASTER_BODIES; j++) {
                Contact q = previous[j].at;
                if (q.id != p.id || square(p.x-q.x) + square(p.z-q.z) + square(p.y-q.y) > 16) continue;
                p.x = (1 - blend) * q.x + blend * p.x;
                p.y = (1 - blend) * q.y + blend * p.y;
                p.z = (1 - blend) * q.z + blend * p.z;
                break;
            }
        }
        memcpy(f->body[i], (float[]){p.x, p.z, p.radius, p.y}, 16);
    }
    if (!still) {
        for (int i = 0; i < REMASTER_RINGS; i++) {
            Ring r = scene.rings[i];
            uint64_t age = scene.clock - r.born;
            if (r.strength && age < RING_LIFE)
                memcpy(f->ring[i], (float[]){r.x, r.z, f->time[0] - age / (float)FRAME_UNITS_PER_SECOND, r.strength}, 16);
        }
    }
}


// The picture lies between two ticks (blend), and the clock goes on by the game time since the last one: both as the
// frame rate says, so they agree with the camera and the objects, also after a picture that was left out.
static void advance(uint64_t modules) {
    const bool inter = frame_rate_is_inter_frame();
    const float blend = frame_rate_blend();
    uint64_t frame_id = renderer_present_count();
    if (frame_id != scene.frame_id) {
        scene.previous = scene.frame;
        scene.p_prev = scene.p_cur;
        scene.previous_id = scene.frame_id;
        scene.frame_id = frame_id;
    }
    RemasterFrame *f = &scene.frame;
    int previous_area = scene.area;
    memset(f, 0, sizeof *f);
    const bool still = remaster_still();
    uint8_t loading = 0;
    if (!read_at(MAP_JUMP, &loading, 1)) loading = 1;
    unsigned step = (loading || still) ? 0 : (unsigned)frame_rate_step_units();
    scene.clock += step;
    bool eye = !loading && main_eye(f->eye);
    bool valid = !loading && field_area(modules) && eye;
    if (valid && scene.area != previous_area) output_scale_on_area_change();
    remaster_tree_select(valid && remaster_on("trees") ? scene.area : 0);
    // The shader mirrors drift at 4096 s, so it meets itself at 8192 s.
    // Keep absolute integer times for movement and rebase live ring births.
    // In composed-still mode (CEUS_REMASTER_STILL=1), freeze animation time at t = 0.
    f->time[0] = still ? 0.0f : (float)(scene.clock % (8192 * FRAME_UNITS_PER_SECOND)) / FRAME_UNITS_PER_SECOND;
    f->time[1] = still ? 0.0f : step / (float)FRAME_UNITS_PER_SECOND;
    f->time[2] = (float)scene.area;
    f->time[3] = valid;
    uint64_t player = valid ? ptr(modules + 0x98) : 0;
    uint64_t player_id = ptr(ptr(player + 0x1a8)), ride_id = ptr(ptr(player + 0x788));
    scene.cur_player_id = player_id;
    scene.cur_ride_id = ride_id;
    uint32_t live_tz = 1, live_we = 1;
    uint64_t fl = valid && modules ? ptr(modules + 0xe0) : 0;
    if (fl) {
        uint32_t tz = 1, we = 1;
        if (read_at(fl + 0x611c, &tz, 4) && tz <= 3) live_tz = tz;
        if (read_at(fl + 0x285c4, &we, 4) && we >= 1 && we <= 8) live_we = we;
    }
    remaster_grass_set_weather((int)live_we);
    remaster_trees_set_weather((int)live_we);
    if (remaster_on("particles")) {
        ParticleView pv = {.outdoor_play = valid && modules != 0, .weather = (ParticleWeather)live_we, .time_zone = (int)live_tz};
        if (valid && scene.obs_valid) {
            pv.player_valid = true;
            pv.riding = ride_id != 0;
            memcpy(pv.player_pos, scene.obs_pos, 12);
            pv.player_submerged = scene.obs_submerged;
            pv.player_entered_water = scene.obs_entered;
            pv.player_water_y = scene.obs_water_y;
            if (!inter) {
                if (scene.p_has_prev) {
                    float dx = scene.obs_pos[0] - scene.p_prev_pos[0], dz = scene.obs_pos[2] - scene.p_prev_pos[2];
                    float d2 = dx * dx + dz * dz;
                    if (d2 > 1e-6f && d2 < 16.f) {
                        float d = sqrtf(d2);
                        pv.player_speed = d * 30.f;
                        pv.player_dir[0] = dx / d;
                        pv.player_dir[1] = dz / d;
                    }
                }
                memcpy(scene.p_prev_pos, scene.obs_pos, 12);
                scene.p_has_prev = true;
            } else {
                pv.player_speed = scene.p_cur.player_speed;
                pv.player_dir[0] = scene.p_cur.player_dir[0];
                pv.player_dir[1] = scene.p_cur.player_dir[1];
            }
            pv.player_mat = scene.area == 1 ? PMAT_GRASS : scene.area == 2 ? (scene.obs_pos[1] < 38.f ? PMAT_MUD : PMAT_GRASS) :
                            scene.area == 3 ? (scene.obs_pos[1] < 34.f ? PMAT_SAND : PMAT_GRASS) : scene.area == 4 ? PMAT_DIRT :
                            scene.area == 5 ? PMAT_SNOW : (scene.obs_pos[1] < 64.f ? PMAT_SAND : PMAT_DIRT);
        } else if (!valid) {
            scene.p_has_prev = false;
        }
        scene.p_cur = pv;
        if (!inter || !valid) { scene.obs_valid = false; scene.obs_entered = false; }
    }
    if (remaster_on("water")) {
        water_frame(f, valid, previous_area, player_id, ride_id, inter, blend, still);
    }
    if (trace && !inter && step && ((scene.clock / FRAME_TICK_UNITS) % (scene.count ? 3 : 15) == 0))
        LOG("[remaster] scene %.3f area %d valid %d field %d probes %u wet %u eye %.2f %.2f %.2f body %.2f %.2f r %.2f level %.2f\n",
            f->time[0], scene.area, valid, modules != 0, scene.probes, scene.count, f->eye[0], f->eye[1], f->eye[2],
            f->body[0][0], f->body[0][1], f->body[0][2], f->body[0][3]);
    if (!inter || !valid) scene.count = scene.probes = 0;
    if (remaster_on("grass") || remaster_on("trees") || remaster_on("flowers") || remaster_on("ground")) remaster_grass_advance(f, frame_id, player_id, ride_id, inter, blend);
}

static void main_scene(Cpu *cpu) {
    if (armed && (remaster_on("water") || remaster_on("light") || remaster_on("grass") || remaster_on("trees") || remaster_on("flowers") || remaster_on("particles") || remaster_on("ground"))) {
        uint64_t modules = field_modules();
        pthread_mutex_lock(&lock);
        advance(modules);
        pthread_mutex_unlock(&lock);
    }
    // game_hook chains to the frame-rate hook when present.
    __attribute__((musttail)) return scene_original(cpu);
}

static bool supported(void) {
    const GameLibTables *game = gamelib_tables();
    return game && strstr(game->id, "-AEE8F150DDA1B5A8");
}

void remaster_scene_boot(void) {
    memset(&scene, 0, sizeof scene);
    trace = getenv("CEUS_REMASTER_SCENE_LOG") != NULL;
    armed = supported() &&
            game_hook(MAIN_SCENE, main_scene, &scene_original, "remaster scene") &&
            game_hook(DEPTH_LATE, depth_late, &depth_original, "remaster contacts");
    if (trace) LOG("[remaster] scene observers %s\n", armed ? "on" : "off");
}

bool remaster_scene_open(void) {
    pthread_mutex_lock(&lock);
    bool open = armed && scene.frame.time[3] && scene.open;
    pthread_mutex_unlock(&lock);
    return open;
}

void remaster_scene_fill(RemasterFrame *f) {
    pthread_mutex_lock(&lock);
    // Enabling mid-game cannot install hooks until the next boot.
    if (!armed && supported()) advance(field_modules());
    uint64_t id = renderer_exec_frame();
    *f = armed && id != scene.frame_id && id == scene.previous_id ? scene.previous : scene.frame;
    pthread_mutex_unlock(&lock);
}

void remaster_particles_scene(ParticleView *view) {
    pthread_mutex_lock(&lock);
    uint64_t id = renderer_exec_frame();
    *view = armed && id != scene.frame_id && id == scene.previous_id ? scene.p_prev : scene.p_cur;
    pthread_mutex_unlock(&lock);
}
