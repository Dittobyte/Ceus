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
// Freeze remaster animation time cleanly at t = 0 when CEUS_REMASTER_STILL=1 (off by default).
static inline bool remaster_still(void) {
    const char *s = getenv("CEUS_REMASTER_STILL");
    return s && !strcmp(s, "1");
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
