#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define REMASTER_GROUND_COLOR_BINDING 28   // set 1, sampler2DArray (BC7 sRGB: RGB albedo, A height)
#define REMASTER_GROUND_NORMAL_BINDING 29  // set 1, sampler2DArray (BC5 UNORM: RG tangent normal)
#define REMASTER_GROUND_ROUGH_BINDING 30   // set 1, sampler2DArray (BC4 UNORM: R roughness)
#define REMASTER_GROUND_CARPET_BINDING 31  // set 1, sampler2D (R8_UNORM canopy fallen-leaves carpet)

#define REMASTER_GROUND_LAYERS 9           // shipped array layers (0..8)
#define REMASTER_GROUND_MAX_LAYERS 32      // hard loader upper bound

enum {
    REMASTER_GROUND_FMT_BC7_SRGB = 0,
    REMASTER_GROUND_FMT_BC5_UNORM = 1,
    REMASTER_GROUND_FMT_BC4_UNORM = 2,
};

typedef struct {
    char magic[4];      // "CGT1"
    uint32_t format;    // REMASTER_GROUND_FMT_*
    uint32_t width;
    uint32_t height;
    uint32_t layers;
    uint32_t levels;
} RemasterGroundHeader;

// Computes the exact expected payload size in bytes for a valid CGT1 header (0 if invalid).
size_t remaster_ground_expected_bytes(const RemasterGroundHeader *hdr);

// Loads a compressed ground texture array from CEUS_REMASTER_DIR/ground/<name>
// or the shipped/dev runtime/remaster/ground/<name>. Caller frees *out_data.
bool remaster_ground_load(const char *name, RemasterGroundHeader *hdr, void **out_data, size_t *out_bytes);

// Loose rock shader pair (ha_standard deferred variant) and albedo texture fingerprint.
bool remaster_rock_pair(uint64_t vs, uint64_t fs);
bool remaster_rock_texture(uint64_t hash);

// Wraps the live translated vertex or fragment shader for loose rocks.
char *remaster_rock_source(bool vertex, const char *original);

// Runtime toggle for canopy fallen-leaf carpet (CEUS_LEAF_CARPET=0/1, default 1).
bool remaster_leaf_carpet_enabled(void);

// Runtime toggle for sculpted cliffs, faceted boulders, and mossy boulder accents (CEUS_CLIFF_SCULPT=0/1).
bool remaster_cliff_sculpt_enabled(void);
float remaster_ground_shader_flag(bool ground_enabled);

// Ecological mossy boulder accent CVM1 models.
const char *remaster_boulder_moss_model(int variant);
bool remaster_boulder_moss_name(const char *name);
