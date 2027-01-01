#pragma once
#include "remaster_mesh.h"
#include "remaster_grass.h"

bool remaster_flower_candidate(uint64_t vs, uint64_t fs, uint32_t indices, bool *shadow);
const char *remaster_flower_match(uint64_t vs, uint64_t fs, uint64_t albedo, uint32_t indices, bool shadow,
                                  uint64_t vertices);
void remaster_flower_frame(RemasterVegetation *v);
void remaster_flower_wind(RemasterVegetation *v, const RemasterGrass *g);
