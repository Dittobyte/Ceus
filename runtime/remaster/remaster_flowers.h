#pragma once
#include "remaster_mesh.h"
#include "remaster_grass.h"

enum {
    REMASTER_FLOWER_SPOTS_MAX = 256,
};

bool remaster_flower_candidate(uint64_t vs, uint64_t fs, uint32_t indices, bool *shadow);
const char *remaster_flower_match(uint64_t vs, uint64_t fs, uint64_t albedo, uint32_t indices, bool shadow,
                                  uint64_t vertices);
void remaster_flower_frame(RemasterVegetation *v);
void remaster_flower_wind(RemasterVegetation *v, const RemasterGrass *g);

// Decorative-only verification helpers (interactive/pickupable plants never match).
bool remaster_flower_is_decorative_model(const char *model);
size_t remaster_flower_catalog_count(void);
const char *remaster_flower_catalog_model(size_t index);

// Render-thread spatial pool of active decorative flower world positions.
// Populated during flower rendering and consumed by remaster_particles.c for petal spawning.
void remaster_flowers_spots_clear(void);
void remaster_flowers_spots_begin_frame(int area, uint32_t frame_id);
void remaster_flowers_record_spot(int area, uint32_t frame_id,
                                  float x, float y, float z,
                                  uint8_t color_id, uint8_t kind);
unsigned remaster_flowers_pick_spots(int area, const float eye[3],
                                     float out_flowers[][4], unsigned max_flowers);
unsigned remaster_flowers_spot_count(void);
