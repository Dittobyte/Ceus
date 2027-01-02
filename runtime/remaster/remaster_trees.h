#pragma once
#include "remaster_mesh.h"
#include "remaster_grass.h"

enum { VEG_NONE, VEG_TREE, VEG_FLOWER };
enum { TREE_TRUNK, TREE_CROWN, TREE_ALL };
typedef struct {
    const char *model;
    int part, pass;
    bool secondary;  // an additional source crown covered by the first draw
    bool rigid;      // one object transform in the draw, no instance array
} RemasterPart;

int remaster_tree_density(void);
void remaster_tree_select(int id);
bool remaster_tree_candidate(uint64_t vs, uint64_t fs, uint32_t count);
RemasterPart remaster_tree_match(uint64_t vs, uint64_t fs, uint32_t count, uint64_t hash, uint64_t albedo);
void *remaster_asset(int kind, bool model, const char *name, size_t limit, size_t *size);
char *remaster_veg_source(int kind, int pass, bool vertex, bool flip_x, bool flip_y, bool minus_one);
bool remaster_veg_frame(RemasterVegetation *v, int kind, const RemasterFrame *scene, const RemasterGrass *grass);
void remaster_grass_chest(float body[4], float *riding);
float remaster_trees_weather_wind(int weather);
void remaster_trees_set_weather(int weather);
int remaster_trees_weather(void);
float remaster_tree_sway_scale(void);
// 0 (small, lively) to 1 (massive, the wood looks still) for a tree this high in the world. After remaster_veg_frame.
float remaster_tree_stiffness(float metres);

int remaster_falling_leaves(void);
const RemasterMesh *remaster_tree_mesh(const char *model);  // render thread, borrowed until shutdown

#include <stdio.h>
FILE *remaster_tree_bounds_file(void);
