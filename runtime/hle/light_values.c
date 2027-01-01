// The game keeps one struct with every light value of the frame (sun, sky light, fog, AO...). Its light writers fill it
// from the area's tables, then the frame's draws are made from it. This hook runs between the two: no game code is
// patched, no player recompiles. What we change is put back before the writers run again (some of them scale the value
// that is already there: without that a change would build up frame after frame).
#include "light_values.h"
#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include "../hook.h"
#include "../settings.h"
#include "../remaster/remaster.h"

#define PIPELINE_PARAM  (MAIN_BASE + 0x29d63f8ull)
#define PIPELINE_UPDATE (MAIN_BASE + 0x29eaf7cull)
#define DYNAMIC_AO_STR  (MAIN_BASE + 0x39824c8ull)  // .rodata "DynamicAOEnable"
#define HASH_DYNAMIC_AO 0x88a93e1a8489cbf5ull

#define GAME_AO_SOFT_DENSE    0.2f
#define GAME_AO_SEARCH_RADIUS 5.0f

enum {
    SUN_DIR = 0x0f4, SUN = 0x2e4, FOG = 0x494, FOG_NEAR = 0x4a4, FOG_FAR = 0x4a8,
    AO_RAD = 0x7a4, AO_DENSE = 0x7a8, AO_EN = 0x7ac, GI = 0x9f4,
};

static LightValues shared[4];
static atomic_uint latest;
static struct {
    uint64_t at;
    bool fog_kept, ao_kept;
    float fog_alpha;
    float ao_rad, ao_dense, ao_en;
} kept;
static atomic_bool ao_ready = false;
static int ao_applied = -1;
static bool ao_we_enabled = false;

static bool guest(uint64_t a) { return a >= GUEST_LO && a < GUEST_HI; }
static float get(uint64_t a) { uint32_t u = LD32(a); float f; memcpy(&f, &u, 4); return f; }
static void put(uint64_t a, float f) { uint32_t u; memcpy(&u, &f, 4); ST32(a, u); }
static float step(float a, float b, float x) {
    x = (x - a) / (b - a);
    x = x < 0 ? 0 : x > 1 ? 1 : x;
    return x * x * (3 - 2 * x);
}

static void set_dynamic_ao_param(Cpu *c, uint32_t val) {
    // Matches 277d460..277d490: HashedString (32 B) + uint32_t value on guest stack.
    uint64_t saved_sp = c->sp;
    uint64_t frame = (saved_sp - 48ull) & ~15ull;
    c->sp = frame;
    ST64(frame + 0, HASH_DYNAMIC_AO);
    ST64(frame + 8, DYNAMIC_AO_STR);
    ST64(frame + 16, 0x1full);
    ST64(frame + 24, 0ull);
    ST32(frame + 32, val);
    uint64_t args[2] = {frame, frame + 32};
    game_call(c, PIPELINE_PARAM, args, 2);
    c->sp = saved_sp;
}

// From the live values, not the clock: the game only changes its light in four hours of the day, and blends them
static void mood(LightValues *v) {
    float lum = .25f * v->sun[0] + .65f * v->sun[1] + .1f * v->sun[2];
    v->dusk = v->sun[0] > .01f ? 1 - step(.35f, .80f, v->sun[2] / v->sun[0]) : 0;
    // (the swamp's clear day already ends at 280 m, rain in the first area at 227)
    v->rain = v->fog_far > 1 ? step(2.35f, 2.8f, 650 / v->fog_far) : 0;
    // Night has no painted light yet: its moon is cool and weak (under .6). Noon is 1.4 (snow) to 2.8; the low sun is
    // warm, but only .7 in the snow and .9 in the swamp
    float day = step(.75f, 1.2f, lum), low = v->dusk * step(.35f, .6f, lum);
    v->look = remaster_on("light") && remaster_scene_open() ? (day > low ? day : low) : 0;
}

GAME_HOOK(light_ao_param_set, PIPELINE_PARAM) {
    uint64_t key = c->x[0], val_ptr = c->x[1];
    if (guest(key) && guest(val_ptr) && LD64(key) == HASH_DYNAMIC_AO) {
        uint64_t sp = LD64(key + 8);
        if (guest(sp) && !strncmp((const char *)(uintptr_t)sp, "DynamicAOEnable", 16)) {
            kept.at = 0;
            kept.fog_kept = kept.ao_kept = false;
            atomic_store_explicit(&ao_ready, true, memory_order_release);
            if (settings_game_ao() && LD32(val_ptr) == 0) {
                ST32(val_ptr, 1u);
                ao_we_enabled = true;
            } else {
                ao_we_enabled = false;
            }
            ao_applied = LD32(val_ptr) ? 1 : 0;
        }
    }
    __attribute__((musttail)) return light_ao_param_set_original(c);
}

GAME_HOOK(light_values_update, PIPELINE_UPDATE) {
    uint64_t pipe = c->x[0];
    if (kept.at) {
        if (kept.fog_kept) put(kept.at + FOG + 12, kept.fog_alpha);
        if (kept.ao_kept) {
            put(kept.at + AO_RAD, kept.ao_rad);
            put(kept.at + AO_DENSE, kept.ao_dense);
            put(kept.at + AO_EN, kept.ao_en);
        }
    }
    kept.at = 0;
    kept.fog_kept = kept.ao_kept = false;

    int want_ao = settings_game_ao() ? 1 : 0;
    if (atomic_load_explicit(&ao_ready, memory_order_acquire)) {
        if (want_ao && ao_applied != 1) {
            set_dynamic_ao_param(c, 1u);
            ao_applied = 1;
            ao_we_enabled = true;
        } else if (!want_ao && ao_we_enabled) {
            set_dynamic_ao_param(c, 0u);
            ao_applied = 0;
            ao_we_enabled = false;
        }
    }

    light_values_update_original(c);

    uint64_t writer = guest(pipe) ? LD64(pipe + 0x340) : 0, at = guest(writer) ? LD64(writer + 0x58) : 0;
    unsigned n = atomic_load(&latest) + 1;
    LightValues *v = &shared[n % 4];
    memset(v, 0, sizeof *v);
    if (guest(at)) {
        v->valid = true;
        for (int i = 0; i < 3; i++) v->sun_dir[i] = get(at + SUN_DIR + 4 * i), v->sun[i] = get(at + SUN + 4 * i);
        for (int i = 0; i < 4; i++) v->gi[i] = get(at + GI + 4 * i), v->fog[i] = get(at + FOG + 4 * i);
        v->fog_near = get(at + FOG_NEAR), v->fog_far = get(at + FOG_FAR);
        mood(v);
        if (v->look > 0) {  // (our distance takes the place of the game's fog: both would be fog on fog)
            kept.at = at, kept.fog_kept = true, kept.fog_alpha = v->fog[3];
            put(at + FOG + 12, v->fog[3] * (1 - v->look));
        }
        if (want_ao) {
            kept.at = at, kept.ao_kept = true;
            kept.ao_rad = get(at + AO_RAD);
            kept.ao_dense = get(at + AO_DENSE);
            kept.ao_en = get(at + AO_EN);
            // Keep any non-zero AODense supplied by the game itself (battle, mystery zone, photo looks).
            if (kept.ao_dense <= 0.0f) put(at + AO_DENSE, GAME_AO_SOFT_DENSE);
            if (kept.ao_rad <= 0.0f) put(at + AO_RAD, GAME_AO_SEARCH_RADIUS);
            put(at + AO_EN, 1.0f);
        }
    }
    atomic_store(&latest, n);
    static int every = -1;
    if (every < 0) every = getenv("CEUS_LIGHT_LOG") ? atoi(getenv("CEUS_LIGHT_LOG")) : 0;
    if (every > 0 && n % every == 0)
        LOG("[light] sun %.2f %.2f %.2f sky %.2f %.2f %.2f x %.2f fog %.2f %.2f %.2f %.2f far %.0f: look %.2f dusk %.2f murk %.2f\n", v->sun[0], v->sun[1], v->sun[2],
            v->gi[0], v->gi[1], v->gi[2], v->gi[3], v->fog[0], v->fog[1], v->fog[2], v->fog[3], v->fog_far, v->look, v->dusk, v->rain);
}

void light_values_get(LightValues *out) { *out = shared[atomic_load(&latest) % 4]; }
bool light_ao_available(void) { return light_ao_param_set_original != NULL && light_values_update_original != NULL; }
