#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define REMASTER_BINDING 24  // fragment set 1
#define REMASTER_BODIES 8
#define REMASTER_RINGS 8

// std140, kept in sync with shaders/common.glsl.
typedef struct {
    float time[4];                          // seconds, frame step, area, valid
    float eye[4];                           // camera position in metres
    float sun_dir[4], sun[4], ambient[4];   // linear light, sun_dir.w == 0 uses the original light
    float body[REMASTER_BODIES][4];         // x, z, radius (zero if unused), water line
    float ring[REMASTER_RINGS][4];          // x, z, birth time, strength
    float shallow[4], deep[4], foam[4];     // linear colours, w holds opacity or foam width
    float look[4];                          // half depth, glints, reflection, bed light
    float look2[4];                         // patch size, bed pattern size, debug mode, layer mask
} RemasterFrame;

extern const char remaster_areas[];
void remaster_boot(void);
bool remaster_on(const char *part);
float remaster_sun_shafts_strength(void);
// Freeze remaster animation time cleanly at t = 0 when CEUS_REMASTER_STILL=1 (off by default).
static inline bool remaster_still(void) {
    const char *s = getenv("CEUS_REMASTER_STILL");
    return s && !strcmp(s, "1");
}
// Runtime toggle for weather-reactive surfaces (CEUS_WEATHER_SURFACES=0/1, default 1).
static inline bool remaster_weather_surfaces_enabled(void) {
    const char *s = getenv("CEUS_WEATHER_SURFACES");
    if (!s || !*s) return true;
    if (!strcmp(s, "0") || !strcmp(s, "false") || !strcmp(s, "FALSE") ||
        !strcmp(s, "off") || !strcmp(s, "OFF")) return false;
    return true;
}

static inline bool remaster_strieq_ascii(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a && *b) {
        unsigned char ca = (unsigned char)*a++;
        unsigned char cb = (unsigned char)*b++;
        if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb - 'A' + 'a');
        if (ca != cb) return false;
    }
    return *a == 0 && *b == 0;
}

// Optional dev/QA weather override (CEUS_FORCE_WEATHER=clear|rain|storm|snow|blizzard).
// Returns 0 when unset or unrecognized; otherwise returns the game weather enum (1..8).
static inline int remaster_weather_force_id(void) {
    const char *s = getenv("CEUS_FORCE_WEATHER");
    if (!s || !*s) return 0;
    if (remaster_strieq_ascii(s, "clear") || remaster_strieq_ascii(s, "sunny")) return 1;
    if (remaster_strieq_ascii(s, "rain")) return 3;
    if (remaster_strieq_ascii(s, "snow")) return 4;
    if (remaster_strieq_ascii(s, "storm") || remaster_strieq_ascii(s, "rainstorm")) return 7;
    if (remaster_strieq_ascii(s, "blizzard") || remaster_strieq_ascii(s, "snowstorm")) return 8;
    return 0;
}

// Maps game weather enum (1..8) to surface factors:
//   out = { rain_wetness, puddle_fill, snow_dust, storm_intensity } in [0..1].
static inline void remaster_weather_targets(int weather, float out[4]) {
    switch (weather) {
    case 3:  // Rain
        out[0] = 0.78f; out[1] = 0.65f; out[2] = 0.00f; out[3] = 0.45f;
        break;
    case 7:  // Rainstorm
        out[0] = 1.00f; out[1] = 1.00f; out[2] = 0.00f; out[3] = 1.00f;
        break;
    case 4:  // Snow
        out[0] = 0.00f; out[1] = 0.00f; out[2] = 0.65f; out[3] = 0.35f;
        break;
    case 8:  // Snowstorm
        out[0] = 0.00f; out[1] = 0.00f; out[2] = 1.00f; out[3] = 1.00f;
        break;
    default: // Clear / Cloudy / Drought / Fog
        out[0] = 0.00f; out[1] = 0.00f; out[2] = 0.00f; out[3] = 0.00f;
        break;
    }
}
void remaster_scene_boot(void);
void remaster_scene_fill(RemasterFrame *f);
void remaster_config_fill(RemasterFrame *f, int area);

// Render thread. The source stays valid until the next frame.
bool remaster_frame(RemasterFrame *f);
bool remaster_shaders_enabled(void);
void remaster_shaders_debug(int mode);
const char *remaster_fragment(uint64_t fs_hash, const char *original);
const char *remaster_light_source(const char *name);  // "light_sun.frag", "light_look.frag"
bool remaster_scene_open(void);  // in one of the open areas: false in caves and rooms (ha_area03_s02...), menus before the game, while loading
uint64_t remaster_revision(void);
bool remaster_reload_due(uint64_t now_ms);
void remaster_reload(void *unused);  // shader worker
