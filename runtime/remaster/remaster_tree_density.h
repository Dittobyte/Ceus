#pragma once
#include "remaster_mesh.h"

// Game thread. Copy one complete, resolved field. Heights are 1025x1025 metres,
// reject is 1024x1024 cells (+Z down). A missing reject map rejects all ground.
bool remaster_tree_publish(const RemasterTreeSource *trees, size_t count,
                           const float *scaled_heights, const uint8_t *reject);
void remaster_tree_clear(void);

// Rendering thread. Original matrices, no dither data. Radius is horizontal.
size_t remaster_tree_nearby(const float eye[3], float radius, RemasterTreeSource *out, size_t capacity);
bool remaster_tree_ground(float x, float z, float *height, float normal[3]);
// side in [1,1025]. Interleaved height/reject pairs. Border sample 1024 has
// height but no cell. On no field, fills rejected samples and returns false.
bool remaster_tree_patch(int grid_x, int grid_z, unsigned side, float *pairs);

// Field-load adapter. Supply only resolved ordinary tree members selected by
// the terrain and collision tables, after all authorized placement changes.
typedef struct {
    const char *path, *model; // full member path and basename without extension
    const void *data;
    size_t size;
} RemasterTreeMember;
bool remaster_tree_load(const RemasterTreeMember *members, size_t count,
                        const float *scaled_heights, const uint8_t *reject);
// Pass the setting once during field load. The caller must select matching
// placement and navigation data together, or leave the entire field original.
size_t remaster_tree_prefix(int percent, size_t original, size_t available);
typedef struct RemasterTreeFiles {
    void *ctx;
    bool (*read)(void *ctx,const char *pack,const char *path,const uint8_t **data,size_t *n);
    void (*release)(void *ctx,const uint8_t *data);
} RemasterTreeFiles;

#define REMASTER_TREE_HAS_PROPS 1
typedef struct RemasterTreeField {
    RemasterTreeMember *members;
    size_t count;
    float *heights;
    uint8_t *reject;
    size_t original, available, added;
    uint8_t *props;
    size_t props_size;
    float (*special)[4];  // trees the game gave a purpose: x, y, z and 1 for a king tree
    size_t specials;
} RemasterTreeField;

bool remaster_tree_generate(const RemasterTreeFiles *files, int area, int percent, int scenery, RemasterTreeField *out);
void remaster_tree_free(RemasterTreeField *f);

void remaster_debris_select(int area);
void remaster_debris_clear(void);
size_t remaster_debris_nearby(const float eye[3], float radius, RemasterTreeSource *out, size_t capacity, int percent);

enum {
    REMASTER_LEAF_CARPET_SIDE = 512,
    REMASTER_LEAF_CARPET_PIX = 512 * 512,
};
// Published per-area 512x512 canopy-litter density (0..255, 256 KiB R8_UNORM).
// Accepts runtime area IDs (1..5 fields, 6 Village) as well as internal 0..5.
uint64_t remaster_tree_leaf_carpet(int area, uint64_t previous, uint8_t *out_512x512);
