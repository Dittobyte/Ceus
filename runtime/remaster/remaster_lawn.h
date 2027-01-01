#pragma once

#include "remaster_grass.h"

#include <stdbool.h>
#include <stdint.h>

enum {
    REMASTER_LAWN_CAP = 4096,
    REMASTER_LAWN_PIX = 1024 * 1024,
};

// 32-byte instanced vertex record bound at stream 0 for lawn.vert.glsl.
typedef struct {
    float pos_scale[4]; // world x, world y, world z, natural blade height scale
    float norm_edge[4]; // terrain unit normal nx, ny, nz, edge/density taper (0..1)
} RemasterLawnInstance;

typedef struct {
    uint32_t near_count; // 0..near_count-1: full 24-blade tufts
    uint32_t far_count;  // near_count..near_count+far_count-1: widened 13-blade tufts
    RemasterLawnInstance inst[REMASTER_LAWN_CAP];
} RemasterLawn;

// Published per-area 1024x1024 universal grass coverage density (0..255).
// Runtime area IDs: 1..5 fields, 6 Jubilife Village.
uint64_t remaster_tree_lawn(int area, uint64_t previous, uint8_t *density, float *extent);

// Runtime switch: honors CEUS_UNIVERSAL_GRASS=0/1 override, else remaster_grass && remaster_grass_universal.
bool remaster_lawn_enabled(void);

// Build world-anchored, frustum-culled near and far blade rings around grass->eye.
void remaster_lawn_build(RemasterLawn *out, const RemasterGrass *grass, const float vp[16]);

// Expand lawn.vert.glsl or lawn.frag.glsl with grass_common.glsl and clip defines.
char *remaster_lawn_source(bool vertex, bool depth_only, bool flip_x, bool flip_y, bool depth_minus_one);
