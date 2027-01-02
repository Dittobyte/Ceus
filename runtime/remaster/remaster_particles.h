#pragma once
#include "remaster_mesh.h"

enum {
    PARTICLE_TREES = 64,
    PARTICLE_GRID = 97,
    PARTICLE_LEAF_SLOTS = 192,
    PARTICLE_SPLASH_MAX = 32,
    PARTICLE_SPLASH_QUADS = 72, // 40 teardrop fan drops + 24 water-only landing rings + 8 foot drips per splash
    PARTICLE_STEP_MAX = 24,
    PARTICLE_STEP_QUADS = 8,    // 8 kicked-up bits per step burst
    PARTICLE_FLOWERS = 32,
    PARTICLE_WATERFALLS = 8,
    PARTICLE_STORM_SLOTS = 512,
};

// Ground material classes for kicked-up bits and ambient emitters.
typedef enum {
    PMAT_ROCK = 0,
    PMAT_GRASS = 1,
    PMAT_DIRT = 2,
    PMAT_SAND = 3,
    PMAT_MUD = 4,
    PMAT_SNOW = 5,
    PMAT_LEAVES = 6,
} ParticleMaterial;

typedef enum {
    PWEATHER_UNKNOWN = 0,
    PWEATHER_SUNNY = 1,
    PWEATHER_CLOUDY = 2,
    PWEATHER_RAIN = 3,
    PWEATHER_SNOW = 4,
    PWEATHER_DROUGHT = 5,
    PWEATHER_FOG = 6,
    PWEATHER_RAINSTORM = 7,
    PWEATHER_SNOWSTORM = 8,
} ParticleWeather;

// Per-frame view and gameplay state provided by the renderer / scene observer.
typedef struct {
    bool outdoor_play;      // True only in active outdoor field play (no loads, menus, caves, cutscenes).
    ParticleWeather weather;
    int time_zone;          // 0=morning(5-11), 1=day(12-18), 2=dusk(19-20), 3=night(21-4)
    uint64_t revision;      // Increment on area change, warp, or terrain/mask reload.
    float vp[16];           // Main world-to-clip matrix with Vulkan flips and depth conversion.
    float fog[4], limits[4];
    float depth_params[4];  // near, far, inv_width, inv_height (inv_width==0 disables soft depth fade)
    // Player / ride movement state (interpolated world feet position).
    bool player_valid;
    bool player_submerged;
    bool player_entered_water;
    bool riding;
    float player_pos[3];
    float player_water_y;
    float player_speed;     // Horizontal speed in m/s.
    float player_dir[2];    // Normalized horizontal movement direction (xz).
    ParticleMaterial player_mat;
} ParticleView;

// std140 UBO, binding 0 (VS + FS). 145 vec4s = 2320 bytes.
typedef struct {
    float vp[16];
    float eye_time[4];      // eye.xyz, time_sec
    float wind[4];          // heading_deg, strength, phase_rad, gust_size_cm
    float options[4];       // amount 0..2, fade_start, fade_end, clock_fade
    float env[4];           // area, time_zone, weather, default_water_y
    float depth_params[4];  // near, far, inv_w, inv_h
    float crown[PARTICLE_TREES][4];
    float base[PARTICLE_TREES][4];
    float key[4];           // sunDir.xyz, night_blend 0..1
    float sun[4], sky[4], fog[4], limits[4], grid[4]; // grid: gx, gz, gust_omega, tree_count
    float ambient[4];       // tree_instances, ambient_slots, splash_slots, step_slots
    float counts[4];        // flower_count, waterfall_count, player_speed, riding
} ParticleFrame;

// std140 UBO, binding 1 (VS). 728 vec4s = 11648 bytes.
typedef struct {
    float anchor[PARTICLE_TREES][8][4];
    float palette[PARTICLE_TREES][4];
    float splash_pos[PARTICLE_SPLASH_MAX][4]; // x, water_y, z, birth_time
    float splash_vel[PARTICLE_SPLASH_MAX][4]; // vx, strength, vz, radius
    float step_pos[PARTICLE_STEP_MAX][4];     // x, y, z, birth_time
    float step_dir[PARTICLE_STEP_MAX][4];     // vx, speed, vz, material_id
    float flower[PARTICLE_FLOWERS][4];        // x, y, z, color_id + 0.9 * fade (place_flowers)
    float waterfall[PARTICLE_WATERFALLS][4];  // x, y, z, width
} ParticleSources;

typedef struct {
    ParticleFrame frame;
    ParticleSources sources;
    float patch[PARTICLE_GRID * PARTICLE_GRID * 2];
    uint64_t id[PARTICLE_TREES], revision, patch_serial;
    bool active[PARTICLE_TREES];
    int area;
    // Reactive event ring buffers (CPU-side, tiny).
    unsigned splash_head;
    float splash_dist, splash_last_time, splash_active_until;
    unsigned step_head;
    float step_dist, step_last_time, step_active_until;
    float last_player_pos[3];
    bool has_last_player;
    unsigned flower_slots;
} ParticleState;

// Flower source provider hook (easy to swap when new flower models arrive).
typedef unsigned (*ParticleFlowerProvider)(int area, const float eye[3],
                                           float out_flowers[][4], unsigned max_flowers);
void remaster_particles_set_flower_provider(ParticleFlowerProvider fn);

// Resolve petal spawn origins: prefers custom provider, then real recorded decorative
// flower spots from remaster_flowers, falling back to meadow heuristic when none recorded.
unsigned remaster_particles_resolve_flowers(int area, const float eye[3], bool has_patch,
                                            float out_flowers[][4], unsigned max_flowers,
                                            bool *used_recorded);

// Keep each petal source in its slot while the camera moves (the pick is sorted by distance, so a slot taken from it
// directly changes flowers in mid-air). A slot changes its flower only while faded out. Returns the slots in use.
unsigned remaster_particles_place_flowers(float slot[][4], unsigned used, const float pick[][4], unsigned n, float step);

// 1, but 0 where the 8192 s field clock starts again: sin(time) and the ages all jump there.
float remaster_particles_clock_fade(float time);

// Setting getter: 0..200 (0 when remaster or particles are off).
int remaster_particles_amount(void);

// Storm precipitation toggle (CEUS_STORM_PARTICLES=0/1; default true when particles are on).
bool remaster_particles_storm_enabled(void);

// Render-thread owned, zero initialize. Returns total instanced quad count, or 0 to skip.
unsigned remaster_particles_prepare(ParticleState *s, const RemasterVegetation *v,
                                    const ParticleView *view);
