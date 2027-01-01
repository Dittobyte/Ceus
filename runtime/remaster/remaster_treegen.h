// Ordinary trees grown from a seed: recipe + seed -> wood and leaf cards in the CVM1 layout.
// Pure functions without files, clocks or shared state. See docs/remaster/tree-generator.md.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    TREEGEN_OAK, TREEGEN_SLIM, TREEGEN_BIRCH, TREEGEN_ROUND, TREEGEN_SPIRE,
    TREEGEN_PINE, TREEGEN_SNOWFIR, TREEGEN_ROWAN, TREEGEN_SNOWCROWN,
    TREEGEN_BARE, TREEGEN_POLE, TREEGEN_STUMP, TREEGEN_KINDS
} TreegenKind;
enum { TREEGEN_CROWNS = 24, TREEGEN_ANCHORS = 8 };
typedef struct {
    void *model, *shadow;            // CVM1 files in memory, freed by the caller
    size_t model_size, shadow_size;
    double age, reach, top;          // 0..1, furthest leaf or twig from the foot, highest point
    unsigned crowns;                 // the largest leaf groups, for falling leaves
    float crown[TREEGEN_CROWNS][4];  // centre and radius
    float anchor[TREEGEN_ANCHORS][3];  // low outer leaves in eight directions, for particles
    int anchors;
    int leaf_kind;
} TreegenResult;
extern const char *const treegen_names[TREEGEN_KINDS];

bool treegen_wood_only(TreegenKind kind);
bool treegen_make(TreegenKind kind, uint32_t seed, TreegenResult *out);
void treegen_free(TreegenResult *r);
