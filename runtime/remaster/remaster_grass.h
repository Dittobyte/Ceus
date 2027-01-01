#pragma once

#include "remaster.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define REMASTER_GRASS_BINDING 24  // set 0 in the vertex shader, 1 in the fragment shader
#define REMASTER_LEAF_BINDING 25   // set 1, ground only
#define REMASTER_UNDERGROWTH_BINDING 27  // grass block alongside the tree block
#define REMASTER_GRASS_BODIES 16
#define REMASTER_GRASS_TRAILS 16

// std140, kept in sync with shaders/grass_common.glsl.
typedef struct {
    float time[4];                           // seconds, frame step, area, valid
    float eye[4];                            // camera in metres, fade start
    float wind[4];                           // heading degrees, strength, speed cm/s, gust size cm
    float shape[4];                          // low cut cm, press cm, fade end metres, width scale
    float shade[4], sunny[4], blade_shade[4];  // w: short scale, original ground, wind phase in radians
    float tall_shade[4], tall_sunny[4], tall_blade[4];  // w: tall height scale, bend amplitude, translucency strength
    float body[REMASTER_GRASS_BODIES][4];    // feet xyz, radius (zero if unused)
    float trail[REMASTER_GRASS_BODIES][4];   // previous feet xyz, pressure
    float sun_dir[4];                        // normalized towards sun, w: direct sun strength (0..1)
    float trail_pos[REMASTER_GRASS_TRAILS][4];  // stamped footprint xyz (m), w: birth time s (0 unused)
    float trail_dir[REMASTER_GRASS_TRAILS][4];  // travel dir xz, y: radius m, w: base recovery duration s
    float variation[4];                      // patches, clumps, individual tufts, ground tex enable
    float debug[4];                          // mode, layer mask, quality, unscaled plant height
    float weather[4];                        // rain_wetness, puddle_fill, snow_dust, storm_intensity (0..1)
} RemasterGrass;

extern const char remaster_grass_ini[];
void remaster_grass_observe(uint64_t id, const float xyz[3]);
void remaster_grass_set_weather(int weather);
int remaster_grass_weather(void);
void remaster_grass_advance(const RemasterFrame *f, uint64_t frame_id, uint64_t player_id, uint64_t ride_id, bool inter, float blend);
void remaster_grass_boot(void);
void remaster_grass_scene_fill(RemasterGrass *g);
void remaster_grass_config_fill(RemasterGrass *g, int area);
bool remaster_grass_frame(RemasterGrass *g);
void *remaster_grass_leaf(size_t bytes);      // the caller frees it
void *remaster_grass_leaf_built_in(size_t bytes);

typedef struct {
    uint64_t vs, fs;
    int variant, kind, tufts;
    const char *colour;
} RemasterPlant;

const RemasterPlant *remaster_plant(uint64_t vs, uint64_t fs);
typedef struct {
    uint64_t full, base;
    int kind, tufts;
    float height;
} RemasterSpecies;
const RemasterSpecies *remaster_species(uint64_t hash);
bool remaster_flower_pair(uint64_t vs, uint64_t fs);
bool remaster_flower_texture(uint64_t hash, const RemasterSpecies *card);
char *remaster_grass_marker(const RemasterPlant *plant, int mode, const char *original);
uint64_t remaster_grass_revision(void);
char *remaster_grass_source(const RemasterPlant *plant, bool vertex, const char *original,
                            bool flip_x, bool flip_y, bool depth_minus_one, bool leaf, bool ground);
