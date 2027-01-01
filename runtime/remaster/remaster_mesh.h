#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#define REMASTER_TREE_NORMAL_BINDING 26

typedef struct RemasterTreeSource {
    uint64_t id;
    float world[16];
    char model[64];
} RemasterTreeSource;

typedef struct RemasterVegetation {
    float time[4], eye[4], body[4], sunDir[4], sun[4], sky[4], fog[4], wind[4], debug[4];
    float deep[8][4], middle[8][4], bright[8][4], wood[8][4], look[32][4];
} RemasterVegetation;

enum { CVM_LEVELS = 4, CVM_STRIDE = 64, CVM_MAX_WORLD = 1024, CVM_MAX_DETAIL = 4096 };
typedef struct {
    uint32_t vertices, wood, core, spray;
    const uint8_t *vertex, *index;  // unaligned, borrowed from file
} RemasterLevel;
typedef struct {
    uint32_t count;
    RemasterLevel lod[CVM_LEVELS];
} RemasterMesh;

bool remaster_mesh_read(RemasterMesh *out, const void *data, size_t size);

typedef struct {
    uint32_t first[CVM_LEVELS], count[CVM_LEVELS];
    float world[2 * CVM_MAX_WORLD][16];  // At most two levels per root in the blend band.
} RemasterBatch;
bool remaster_split(RemasterBatch *out, const void *matrices, uint32_t n, const float eye[3],
                    unsigned levels, bool shadow, const float steps[4]);
unsigned remaster_detail_lod(const float eye[3], const void *record, unsigned levels);

enum { REMASTER_TREE_DENSITY_MAX = 160 };

// Three roles per pass, in colour, shadow, main-depth order. The two
// camera passes must become ready together, including on a late shader miss.
typedef struct {
    unsigned known, seen, waiting, built, ready;
} RemasterWarmup;
void remaster_warm_frame(RemasterWarmup *w, bool active, bool tree);
bool remaster_warm_draw(RemasterWarmup *w, unsigned part, unsigned pass, bool compiled);
