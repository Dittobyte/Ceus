#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Decorative flower families matching the catalog in remaster_flowers.c.
// Interactive/pickupable plants are never mapped here.
typedef enum {
    FLOWER_KIND_MEADOW = 0, // Low meadow daisies & wildflowers
    FLOWER_KIND_GARDEN = 1, // Lush layered garden blossoms
    FLOWER_KIND_STALK  = 2, // Tall flowering meadow stalks
    FLOWER_KIND_ALPINE = 3, // Compact mountain / alpine blooms
    FLOWER_KIND_COUNT  = 4
} FlowerKind;

enum {
    FLOWER_LOD_COUNT = 2,
    FLOWER_MAX_PALETTES = 5,
    FLOWER_ATLAS_SIZE = 128,
    FLOWER_MAX_TRIS_LOD0 = 160,
    FLOWER_MAX_TRIS_LOD1 = 64,
};

// 64-byte vertex matching Ceus CVM_STRIDE layout:
//   loc 0: local_pos[3]   metres, Y up, y = 0 at stem base
//   loc 1: local_root[3]  stem base in local space (wind anchor)
//   loc 2: card[4]        u, v, tip (0 at root .. 1 at petal tip), sub_part (0=stem/leaf, 1=petal, 2=center)
//   loc 3: outward[3]     smooth unit normal
//   loc 4: random_role[3] petal_shade, local_seed, role (0=stem/leaf, 2=blossom)
typedef struct {
    float local_pos[3];
    float local_root[3];
    float card[4];
    float outward[3];
    float random_role[3];
} FlowerVertex;

_Static_assert(sizeof(FlowerVertex) == 64, "FlowerVertex must match CVM_STRIDE (64 bytes)");

// 64-byte per-instance data for Vulkan binding 1 (divisor 1).
typedef struct {
    float pos_scale[4];   // world xyz, uniform scale
    float rot_tilt[4];    // cos(yaw), sin(yaw), tilt_x, tilt_z
    float petal_base[4];  // linear RGB petal base, color_jitter
    float petal_tip[4];   // linear RGB petal tip, packed (center_id + kind * 4)
} FlowerInstance;

_Static_assert(sizeof(FlowerInstance) == 64, "FlowerInstance must be 64 bytes");

typedef struct {
    const FlowerVertex *vertices;
    const uint16_t *indices;
    uint32_t vertex_count;
    uint32_t index_count;
    float bound_radius;
    float bound_height;
} FlowerMesh;

typedef struct {
    float petal_base[3];     // Linear RGB near petal center
    float petal_tip[3];      // Linear RGB at outer petal edge
    float center[3];         // Linear RGB pollen / disk center
    uint8_t particle_color;  // 0=cream, 1=pink, 2=yellow, 3=lavender (matches particles.vert.glsl)
    uint8_t center_id;       // 0=warm gold, 1=amber, 2=cream, 3=soft ochre
} FlowerPalette;

typedef struct {
    float scale;
    float yaw;
    float tilt_x;
    float tilt_z;
    float color_jitter;
    uint8_t palette_index;
    uint8_t particle_color;
    uint8_t center_id;
    FlowerPalette palette;
} FlowerVariant;

// Map a decorative model name from remaster_flowers.c to a FlowerKind.
FlowerKind remaster_flower_kind_for_model(const char *model);

// Return the procedural mesh for a flower kind and LOD (0=near, 1=far).
// Lazily generated once and cached in static storage; never returns NULL for valid args.
const FlowerMesh *remaster_flower_mesh_get(FlowerKind kind, unsigned lod);

// Total CPU memory (bytes) used by all generated procedural flower meshes.
size_t remaster_flower_mesh_memory_bytes(void);

// Palette count and lookup for a flower kind.
unsigned remaster_flower_palette_count(FlowerKind kind);
const FlowerPalette *remaster_flower_palette_get(FlowerKind kind, unsigned index);

// Deterministic per-world-position variation (size, yaw, tilt, color palette).
void remaster_flower_variant(FlowerKind kind, float wx, float wz, int area, FlowerVariant *out);

// Pack a world-space FlowerInstance ready for GPU upload.
void remaster_flower_pack_instance(FlowerKind kind, float wx, float wy, float wz,
                                   float source_scale, int area, FlowerInstance *out,
                                   uint8_t *out_particle_color);

// Generate a procedural 128x128 linear RGBA8 painted petal/leaf atlas (straight alpha).
// Buffer must hold FLOWER_ATLAS_SIZE * FLOWER_ATLAS_SIZE * 4 bytes.
void remaster_flower_atlas_generate(uint8_t *rgba_out, unsigned size);
