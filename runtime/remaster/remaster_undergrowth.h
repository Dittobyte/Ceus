#pragma once
#include "remaster_grass.h"

enum { UNDERGROWTH_TYPES = 8, UNDERGROWTH_CAP = 4096 };
typedef struct {
    uint32_t count, first[UNDERGROWTH_TYPES + 1];
    float world[UNDERGROWTH_CAP][16];
} RemasterUndergrowth;

extern const char *const remaster_plant_models[UNDERGROWTH_TYPES];
// Two 1024 by 1024 bit planes, short grass followed by hiding grass and its border.
uint64_t remaster_tree_grass(int area, uint64_t previous, uint8_t *bits, float *extent);
int remaster_undergrowth_amount(void);
int remaster_undergrowth_distance(void);
void remaster_undergrowth(RemasterUndergrowth *out, const RemasterGrass *grass,
                           const float vp[16], int amount, int radius);
char *remaster_undergrowth_vertex(char *tree);
