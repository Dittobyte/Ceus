// Render-only woodland plants and painterly bushes. Never edit placement, navigation or actors.
#include "remaster_undergrowth.h"
#include "remaster_tree_density.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

enum {
    BRIER, BRIER_B, BRIER_C, LOW, CANE, FERN, DOCK, SEDGE,
    BUSH_0, BUSH_1, BUSH_2
};
const char *const remaster_plant_models[UNDERGROWTH_TYPES] = {
    "brier_0", "brier_1", "brier_2", "plants_shrub02", "plants_shrub03",
    "bracken", "dock", "sedge",
    "bush_lush_0", "bush_lush_1", "bush_lush_2"
};

static int bush_override = -1;

void remaster_undergrowth_bushes_override(int mode) {
    bush_override = mode < 0 ? -1 : (mode ? 1 : 0);
}

int remaster_undergrowth_bushes_enabled(void) {
    if (bush_override >= 0) return bush_override;
    const char *env = getenv("CEUS_UNDERGROWTH_BUSHES");
    if (env && (*env == '0' || *env == 'f' || *env == 'F' || *env == 'n' || *env == 'N' ||
                !strcmp(env, "off") || !strcmp(env, "OFF")))
        return 0;
    return 1;
}

typedef struct {
    float density, min_h, max_h, min_w, max_w;
} BiomeBush;

static const BiomeBush biome_bushes[6] = {
    // 1: Obsidian Fieldlands — lush summer emerald clusters
    {1.15f, 0.80f, 1.26f, 1.00f, 1.35f},
    // 2: Crimson Mirelands — autumn crimson, orange & amber clusters
    {1.12f, 0.76f, 1.22f, 0.98f, 1.34f},
    // 3: Cobalt Coastlands — coastal deep green & warm sage scrub
    {1.04f, 0.68f, 1.12f, 0.96f, 1.32f},
    // 4: Coronet Highlands — alpine russet & golden-olive scrub
    {1.00f, 0.64f, 1.08f, 0.95f, 1.30f},
    // 5: Alabaster Icelands — snow-frosted evergreen cushion shrubs
    {0.96f, 0.58f, 1.00f, 0.98f, 1.34f},
    // 6: Jubilife Village — neat summer village-edge bushes
    {0.88f, 0.64f, 1.06f, 0.94f, 1.26f},
};

static uint32_t mix_seed(uint32_t n) {
    n = (n ^ (n >> 16)) * 0x7feb352du;
    n = (n ^ (n >> 15)) * 0x846ca68bu;
    return n ^ (n >> 16);
}
static float unit(uint32_t n) { return (mix_seed(n) >> 8) * (1.f / 16777216.f); }
static float smooth(float a, float b, float x) {
    float t = fminf(1, fmaxf(0, (x - a) / (b - a)));
    return t * t * (3 - 2 * t);
}

// The original view matrix uses column vectors. Give the whole plant
// a margin for its spread and wind at the sides of the screen.
static bool visible(const float *vp, float x, float y, float z) {
    if (!vp) return true;
    float w = vp[3]*x + vp[7]*y + vp[11]*z + vp[15];
    for (int k = 0; k < 2; ++k) {
        float p = vp[k]*x + vp[k+4]*y + vp[k+8]*z + vp[k+12];
        float margin = fabsf(vp[k]) + fabsf(vp[k+4]) + fabsf(vp[k+8]) + 1;
        if (fabsf(p) > w + 1.4f*margin) return false;
    }
    return true;
}

typedef struct {
    float x, y, z, height, width, fade, nx, nz, tone;
    uint32_t seed, type;
} Plant;

enum { PLANE = 1024 * 1024 / 8 };
static uint8_t mask[2 * PLANE];
static uint64_t version;
static int mask_area;
static float height_extent;

static bool terrain_at(float x, float z, unsigned base) {
    if (!(x >= 0 && x < 1025 && z >= 0 && z < 1025)) return false;
    unsigned i = (unsigned)(x * (1024.f / 1025.f)) + 1024 * (unsigned)(z * (1024.f / 1025.f));
    return (mask[base + i / 8] >> (i % 8)) & 1;
}
static bool grass_at(float x, float z) {
    return terrain_at(x, z, 0);
}

static bool bush_ground_clear(float x, float z, float y, bool has_mask) {
    static const float offsets[4][2] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}};
    const float mask_margin = .42f;
    const float hiding_margin = .35f;
    if (has_mask) {
        // Center is already strictly verified on grass_at(x, z). Allow outer
        // perimeter samples to graze a boulder/trunk/verge edge, but require
        // at least half of the perimeter on valid grass and never overhang into
        // stealth hiding grass (PLANE).
        int grass_ok = 0;
        for (int i = 0; i < 4; ++i) {
            float sx = x + offsets[i][0] * mask_margin;
            float sz = z + offsets[i][1] * mask_margin;
            if (grass_at(sx, sz)) ++grass_ok;
            float hx = x + offsets[i][0] * hiding_margin;
            float hz = z + offsets[i][1] * hiding_margin;
            if (terrain_at(hx, hz, PLANE)) return false;
        }
        if (grass_ok < 2) return false;
    }
    const float slope_margin = has_mask ? .46f : .50f;
    const float min_ny = has_mask ? .72f : .76f;
    int slope_ok = 0;
    for (int i = 0; i < 4; ++i) {
        float ny_y, nn[3];
        if (!remaster_tree_ground(x + offsets[i][0] * slope_margin, z + offsets[i][1] * slope_margin, &ny_y, nn))
            return false;
        float step = fabsf(ny_y - y);
        if (step > .85f) return false;
        if (nn[1] >= min_ny && step <= .55f) ++slope_ok;
    }
    return slope_ok >= 3;
}

static bool place(Plant *p, const RemasterGrass *g, const float *vp, float x, float z,
                  unsigned type, uint32_t seed, int area, bool has_mask,
                  float scale_mul, float custom_tone) {
    float dx = x - g->eye[0], dz = z - g->eye[2], end = g->shape[2];
    if (dx*dx + dz*dz >= end*end) return false;
    bool bush = type >= BUSH_0;
    bool hiding = false;
    if (has_mask) {
        hiding = !grass_at(x, z);
        if (hiding) {
            // Bushes never overlap hiding grass, paths or protected cells.
            if (bush) return false;
            // Retain a few tall clumps at the edge of hiding grass. These
            // have no gameplay effect. The event and path veto still applies.
            if (!terrain_at(x, z, PLANE) || unit(seed + 19) >= .27f) return false;
            type = (seed & 1) ? CANE : SEDGE;
        }
    } else if (!bush) {
        return false;
    }
    float y, n[3];
    float min_ny = bush ? .78f : .90f;
    if (!remaster_tree_ground(x, z, &y, n) || n[1] < min_ny ||
        !visible(vp, x, y + (bush ? .45f : .32f), z))
        return false;
    if (bush && !bush_ground_clear(x, z, y, has_mask))
        return false;
    float dy = y - g->eye[1];
    float d = sqrtf(dx*dx + dy*dy + dz*dz);
    float near_fade = bush ? smooth(.95f, 2.40f, d) : smooth(.8f, 2.25f, d);
    float fade = near_fade * (1 - smooth(g->eye[3], end, d + 2*unit(seed + 1)));
    if (fade < .002f) return false;
    if (type <= BRIER_C && (!grass_at(x - .48f, z) || !grass_at(x + .48f, z) ||
                            !grass_at(x, z - .48f) || !grass_at(x, z + .48f)))
        return false;

    static const float meters[UNDERGROWTH_TYPES] = {
        1, 1, 1, .93f, .98f, .495f, .502f, .657f,
        1.f, 1.f, 1.f
    };
    static const float low[8]  = {.72f, .72f, .72f, .36f, .51f, .49f, .35f, .22f};
    static const float high[8] = {1.f,  1.f,  1.f,  .52f, .73f, .61f, .54f, .36f};
    float t = unit(seed + 2);
    float height, width;
    if (bush) {
        const BiomeBush *b = &biome_bushes[area - 1];
        height = (b->min_h + t * (b->max_h - b->min_h)) * scale_mul;
        width  = b->min_w + unit(seed + 3) * (b->max_w - b->min_w);
        if (type == BUSH_1) {
            height *= 1.08f;
            width  *= 0.96f;
        } else if (type == BUSH_2) {
            height *= 0.72f;
            width  *= 1.12f;
        }
    } else {
        height = low[type] + t * (high[type] - low[type]);
        width = .86f + .28f * unit(seed + 3);
        if (type <= BRIER_C) width *= .81f;
        if (type == FERN) width *= .90f;
        if (type == SEDGE) {
            if (unit(seed + 4) < .63f) height = .65f + .18f * t;
            width *= 1.22f;
        }
        if (hiding) {
            // A few tufts emerge above the hiding grass instead of vanishing
            // below it. Actor clearance still uses the actual leaf height.
            height = 1.06f + .24f * t;
            if (type == SEDGE) width *= .66f;
        }
    }

    // Keep the grass pressure response and soften plants in front of nearby
    // actors so bushes never block gameplay, stealth patches or cameras.
    for (int i = 0; i < REMASTER_GRASS_BODIES && g->body[i][3] > 0; ++i) {
        const float *b = g->body[i];
        float a = x - b[0], h = y - b[1], c = z - b[2], gap = a*a + c*c;
        if (gap >= 25.f) continue;
        float r = b[3] + (bush ? .48f : (type < FERN ? .38f : .05f));
        fade *= smooth(.12f*r*r, 1.4f*r*r, gap + h*h);
        float rx = b[0] - g->eye[0], rz = b[2] - g->eye[2];
        float len2 = rx*rx + rz*rz;
        if (len2 < 1.f) continue;
        float proj = fminf(1.f, fmaxf(0.f, (dx*rx + dz*rz) / len2));
        float u = dx - proj*rx, v = dz - proj*rz;
        float line = proj*(b[1] + .36f - g->eye[1]) - dy;
        float span = bush ? 1.15f : (type <= BRIER_C ? 1.f : .61f);
        float overlap = (1 - smooth(.12f, 1.f, (u*u + v*v) / (span*span))) *
                        (1 - smooth(height*.68f, height + .14f, line)) * smooth(-.32f, 0.f, line);
        fade *= 1 - overlap * (1 - smooth(12.f, 25.f, gap));
    }
    if (fade < .002f) return false;
    float tone = custom_tone >= 0.f ? custom_tone : unit(seed + 6);
    *p = (Plant){
        x, y - (bush ? .035f : .025f), z,
        height / meters[type], width, fade,
        -n[0] / n[1], -n[2] / n[1], tone,
        seed, type
    };
    return true;
}

static void matrix(float *m, const Plant *p) {
    float angle = unit(p->seed + 5) * 6.2831853f;
    float c = cosf(angle) * p->width * p->height, s = sinf(angle) * p->width * p->height;
    // Follow the slope but keep stems upright. Spare W components hold
    // visibility and tint.
    float world[16] = {c, c*p->nx + s*p->nz, s, p->fade,
                       0, p->height, 0, p->tone,
                       -s, c*p->nz - s*p->nx, c, 0,
                       p->x, p->y, p->z, 1};
    memcpy(m, world, sizeof world);
}

// One bucket spans half the selected radius. Hash collisions only add
// distance checks, never holes in the grass. Index 0 ends a chain.
enum { TREE_LIMIT = 512, DEBRIS_ANCHOR_LIMIT = 256, BUCKETS = 1024 };
typedef struct {
    uint16_t first[BUCKETS], next[TREE_LIMIT];
} TreeGrid;

static unsigned cell(int x, int z) {
    return ((unsigned)x & 31u) | (((unsigned)z & 31u) << 5);
}

static bool in_grove(const TreeGrid *grid, const RemasterTreeSource *trees,
                     float x, float z, float inner) {
    int u = (int)floorf(x / inner), v = (int)floorf(z / inner);
    for (int i = v - 1; i <= v + 1; ++i) {
        for (int j = u - 1; j <= u + 1; ++j) {
            for (unsigned k = grid->first[cell(j, i)]; k; k = grid->next[k - 1]) {
                const float *root = trees[k - 1].world + 12;
                float dx = x - root[0], dz = z - root[2];
                if (dx*dx + dz*dz <= inner*inner) return true;
            }
        }
    }
    return false;
}

// Most views fit in the draw buffer. On overflow, keep a max heap with
// the farthest root at the top so a nearby plant always takes precedence.
static float distance2(const Plant *p, const float *eye) {
    float x = p->x - eye[0], z = p->z - eye[2];
    return x*x + z*z;
}
static void sift(Plant *plants, unsigned i, const float *eye) {
    Plant p = plants[i];
    unsigned child;
    while ((child = i*2 + 1) < UNDERGROWTH_CAP) {
        if (child + 1 < UNDERGROWTH_CAP &&
            distance2(plants + child, eye) < distance2(plants + child + 1, eye))
            ++child;
        if (distance2(&p, eye) >= distance2(plants + child, eye)) break;
        plants[i] = plants[child];
        i = child;
    }
    plants[i] = p;
}

static void offer_ex(RemasterUndergrowth *out, Plant *plants, const RemasterGrass *g,
                     const float *vp, float x, float z, unsigned type, uint32_t seed,
                     int area, bool has_mask, float scale_mul, float custom_tone) {
    Plant p;
    if (!place(&p, g, vp, x, z, type, seed, area, has_mask, scale_mul, custom_tone)) return;
    if (out->count < UNDERGROWTH_CAP) {
        plants[out->count++] = p;
        if (out->count == UNDERGROWTH_CAP)
            for (unsigned i = UNDERGROWTH_CAP / 2; i; --i) sift(plants, i - 1, g->eye);
    } else {
        if (distance2(&p, g->eye) >= distance2(plants, g->eye)) return;
        --out->first[plants[0].type + 1];
        plants[0] = p;
        sift(plants, 0, g->eye);
    }
    ++out->first[p.type + 1];
}

static void offer(RemasterUndergrowth *out, Plant *plants, const RemasterGrass *g,
                  const float *vp, float x, float z, unsigned type, uint32_t seed,
                  int area, bool has_mask) {
    offer_ex(out, plants, g, vp, x, z, type, seed, area, has_mask, 1.f, -1.f);
}

static void scatter(RemasterUndergrowth *out, Plant *plants, const RemasterGrass *g,
                    const float *vp, const TreeGrid *grid, const RemasterTreeSource *trees,
                    const float *origin, uint32_t key, int groups, int amount, float inner,
                    int area, bool has_mask) {
    // Use squared radius for uniform area, then bias the group centres
    // toward the inner edge. The local density starts at about 38% and
    // falls to zero. A different seed leaves the existing roots alone.
    int samples = (int)(groups * 1.27f + unit(key + 23));
    for (int j = 0; j < samples; ++j) {
        uint32_t group = mix_seed((key ^ 0x73a16b29u) + 131u*j);
        if (unit(group) * 200 >= amount) continue;
        float angle = unit(group + 1) * 6.2831853f;
        float reach = inner * sqrtf(4.f - 3.f*sqrtf(unit(group + 2)));
        float x = origin[0] + reach*cosf(angle), z = origin[2] + reach*sinf(angle);
        if (!grass_at(x, z) && !terrain_at(x, z, PLANE)) continue;
        int members = 2 + (int)(3 * unit(group + 3));
        for (int k = 0; k < members; ++k) {
            uint32_t seed = mix_seed(group + 17u*k + 4);
            float px = x, pz = z;
            if (k) {
                float a = unit(seed + 7) * 6.2831853f, r = .26f + .43f*unit(seed + 8);
                px += r*cosf(a);
                pz += r*sinf(a);
                float dx = px - origin[0], dz = pz - origin[2];
                float d2 = dx*dx + dz*dz;
                if (d2 < inner*inner) {
                    float adjust = (2*inner - sqrtf(d2)) / sqrtf(d2);
                    px = origin[0] + dx*adjust;
                    pz = origin[2] + dz*adjust;
                } else if (d2 >= 4*inner*inner) continue;
            }
            float dx = px - g->eye[0], dz = pz - g->eye[2];
            if (dx*dx + dz*dz >= g->shape[2]*g->shape[2] ||
                in_grove(grid, trees, px, pz, inner)) continue;
            unsigned type = !k && unit(seed) < .29f ? LOW : FERN + mix_seed(seed + 13) % 3;
            offer(out, plants, g, vp, px, pz, type, seed, area, has_mask);
        }
    }
}

// Spawn a cohesive cluster of 3..5 painterly rounded bushes around (cx, cz),
// clamped to [min_r, max_r] from (anchor_x, anchor_z) when max_r > 0.
static void bush_cluster(RemasterUndergrowth *out, Plant *plants, const RemasterGrass *g,
                         const float *vp, float anchor_x, float anchor_z,
                         float cx, float cz, float min_r, float max_r,
                         uint32_t ckey, int area, bool has_mask) {
    int members = 3 + (int)(unit(ckey + 3) * 3.f); // 3, 4, or 5 bushes together
    if (members > 5) members = 5;
    // Cluster-wide base hue/tone keeps adjacent shrubs harmonious (e.g. a crimson
    // cluster beside an amber cluster in Mirelands) while varying each mound.
    float base_tone = .08f + .84f * unit(ckey + 4);
    float hero_angle = unit(ckey + 5) * 6.2831853f;
    for (int k = 0; k < members; ++k) {
        uint32_t seed = mix_seed(ckey + 29u * (unsigned)k + 11u);
        float px = cx, pz = cz;
        if (k) {
            // Fan companions snugly around the hero mound without stacking identically.
            float a = hero_angle + (float)k * 1.58f + (unit(seed + 7) - .5f) * .58f;
            float r = .58f + .72f * unit(seed + 8);
            px += r * cosf(a);
            pz += r * sinf(a);
        }
        if (max_r > 0.f) {
            float dx = px - anchor_x, dz = pz - anchor_z;
            float d = hypotf(dx, dz);
            if (d < min_r) {
                float a = d > 1e-4f ? atan2f(dz, dx) : hero_angle + (float)k * 1.6f;
                px = anchor_x + min_r * cosf(a);
                pz = anchor_z + min_r * sinf(a);
            } else if (d > max_r) {
                float pull = max_r / d;
                px = anchor_x + dx * pull;
                pz = anchor_z + dz * pull;
            }
        }
        unsigned type;
        float scale_mul;
        if (!k) {
            type = (seed & 1u) ? BUSH_0 : BUSH_1;
            scale_mul = .95f + .16f * unit(seed + 16);
        } else {
            unsigned r3 = mix_seed(seed + 15) % 3u;
            type = r3 == 0 ? BUSH_2 : (r3 == 1 ? BUSH_0 : BUSH_1);
            scale_mul = .76f + .26f * unit(seed + 16);
        }
        float tone = fminf(.98f, fmaxf(.02f, base_tone + .14f * (unit(seed + 6) - .5f)));
        offer_ex(out, plants, g, vp, px, pz, type, seed, area, has_mask, scale_mul, tone);
    }
}

// Reject a whole stand against the two side planes before doing the
// scatter. Include the full height range of the field, so steep
// slopes cannot lose plants at screen edges.
static bool stand_visible(const float *vp, const float *o, float radius) {
    if (!vp) return true;
    float x = vp[0]*o[0] + vp[8]*o[2] + vp[12];
    float w = vp[3]*o[0] + vp[11]*o[2] + vp[15];
    float pad = 1.4f * (fabsf(vp[0]) + fabsf(vp[4]) + fabsf(vp[8]) + 1);
    for (int sign = -1; sign <= 1; sign += 2) {
        float dx = vp[3] + sign*vp[0], dz = vp[11] + sign*vp[8];
        float h = height_extent * fabsf(vp[7] + sign*vp[4]);
        if (w + sign*x + pad + h + radius*sqrtf(dx*dx + dz*dz) < 0) return false;
    }
    return true;
}

// Scatter rounded bush clusters around tree bases and along forest edges.
static void scatter_tree_bushes(RemasterUndergrowth *out, Plant *plants, const RemasterGrass *g,
                                const float *vp, const TreeGrid *grid,
                                const RemasterTreeSource *trees, size_t count,
                                int amount, int radius, int area, bool has_mask) {
    const BiomeBush *b = &biome_bushes[area - 1];
    float inner = radius * .5f;
    float edge_r = fmaxf(7.5f, inner * 1.35f);
    float max_r = (float)radius;
    int cell_span = (int)ceilf(edge_r / inner);
    if (cell_span < 1) cell_span = 1;
    if (cell_span > 4) cell_span = 4;

    for (size_t i = 0; i < count; ++i) {
        const float *origin = trees[i].world + 12;
        if (!stand_visible(vp, origin, max_r)) continue;
        float odx = origin[0] - g->eye[0], odz = origin[2] - g->eye[2];
        if (odx*odx + odz*odz > (g->shape[2] + max_r) * (g->shape[2] + max_r)) continue;
        uint32_t key = mix_seed(((uint32_t)trees[i].id ^ (uint32_t)(trees[i].id >> 32)) ^ 0x5c3e9a1du);

        // Estimate local tree neighborhood to find forest edges pointing into clearings.
        int neighbors = 0;
        float sum_dx = 0.f, sum_dz = 0.f;
        int cu = (int)floorf(origin[0] / inner), cv = (int)floorf(origin[2] / inner);
        for (int v = cv - cell_span; v <= cv + cell_span; ++v) {
            for (int u = cu - cell_span; u <= cu + cell_span; ++u) {
                for (unsigned k = grid->first[cell(u, v)]; k; k = grid->next[k - 1]) {
                    if (k - 1 == i) continue;
                    const float *nb = trees[k - 1].world + 12;
                    float dx = nb[0] - origin[0], dz = nb[2] - origin[2];
                    float d2 = dx*dx + dz*dz;
                    if (d2 > 1e-3f && d2 <= edge_r * edge_r) {
                        float inv = 1.f / sqrtf(d2);
                        sum_dx += dx * inv;
                        sum_dz += dz * inv;
                        ++neighbors;
                    }
                }
            }
        }

        // Cluster 0: trunk-hugging bush cluster nestled beside the tree base.
        uint32_t base_key = mix_seed(key + 31u);
        if (unit(base_key) * 200.f < (float)amount * b->density * 1.45f) {
            float a = unit(base_key + 1) * 6.2831853f;
            float reach_hi = fminf(2.35f, fmaxf(.92f, max_r - .45f));
            float reach = .88f + (reach_hi - .88f) * unit(base_key + 2);
            float cx = origin[0] + reach * cosf(a), cz = origin[2] + reach * sinf(a);
            if (has_mask && !grass_at(cx, cz)) {
                for (int turn = 1; turn < 8; ++turn) {
                    float ta = a + (float)turn * 2.3999632f;
                    float ux = origin[0] + reach * cosf(ta), uz = origin[2] + reach * sinf(ta);
                    if (grass_at(ux, uz)) { cx = ux; cz = uz; break; }
                }
            }
            bush_cluster(out, plants, g, vp, origin[0], origin[2],
                         cx, cz, .62f, max_r, base_key, area, has_mask);
        }

        // Clusters 1..2: forest-edge / clearing-skirt clusters outward from the grove.
        float dir_len = hypotf(sum_dx, sum_dz);
        bool forest_edge = neighbors <= 6 || (neighbors > 0 && dir_len / (float)neighbors > .26f);
        if (forest_edge && radius >= 4) {
            int edge_clusters = neighbors <= 3 ? 2 : 1;
            float out_angle = dir_len > .15f ? atan2f(-sum_dz, -sum_dx) : unit(key + 9) * 6.2831853f;
            for (int c = 0; c < edge_clusters; ++c) {
                uint32_t ekey = mix_seed(key + 97u * (unsigned)(c + 1));
                if (unit(ekey) * 200.f >= (float)amount * b->density * 1.25f) continue;
                float spread = dir_len > .15f ? 1.85f : 6.2831853f;
                float a = out_angle + (unit(ekey + 1) - .5f) * spread + (float)c * 2.2f;
                float lo = fminf(1.85f, max_r - .65f);
                float hi = fminf(max_r - .55f, fmaxf(lo + .4f, fminf(5.8f, inner * .92f)));
                float reach = lo + (hi - lo) * unit(ekey + 2);
                float cx = origin[0] + reach * cosf(a), cz = origin[2] + reach * sinf(a);
                bush_cluster(out, plants, g, vp, origin[0], origin[2],
                             cx, cz, 1.05f, max_r, ekey, area, has_mask);
            }
        }
    }
}

static bool is_boulder_anchor(const char *model) {
    return !strncmp(model, "rock_", 5) || !strncmp(model, "stones_", 7) ||
           !strncmp(model, "log_", 4);
}

// Scatter rounded bush clusters hugging boulders, rock outcrops and fallen logs.
static void scatter_boulder_bushes(RemasterUndergrowth *out, Plant *plants, const RemasterGrass *g,
                                   const float *vp, const RemasterTreeSource *anchors,
                                   size_t anchor_count, int amount, int area, bool has_mask) {
    const BiomeBush *b = &biome_bushes[area - 1];
    for (size_t i = 0; i < anchor_count; ++i) {
        if (!is_boulder_anchor(anchors[i].model)) continue;
        const float *origin = anchors[i].world + 12;
        if (!stand_visible(vp, origin, 2.5f)) continue;
        uint32_t key = mix_seed(((uint32_t)anchors[i].id ^ (uint32_t)(anchors[i].id >> 32)) ^ 0x3b71d4e5u);
        if (unit(key) * 200.f >= (float)amount * b->density * 1.40f) continue;
        float a = unit(key + 1) * 6.2831853f;
        float reach = .80f + .90f * unit(key + 2);
        float cx = origin[0] + reach * cosf(a), cz = origin[2] + reach * sinf(a);
        if (has_mask && !grass_at(cx, cz)) {
            for (int turn = 1; turn < 8; ++turn) {
                float ta = a + (float)turn * 2.3999632f;
                float ux = origin[0] + reach * cosf(ta), uz = origin[2] + reach * sinf(ta);
                if (grass_at(ux, uz)) { cx = ux; cz = uz; break; }
            }
        }
        bush_cluster(out, plants, g, vp, origin[0], origin[2],
                     cx, cz, .58f, 2.25f, key, area, has_mask);
    }
}

void remaster_undergrowth(RemasterUndergrowth *out, const RemasterGrass *g,
                           const float vp[16], int amount, int radius) {
    static RemasterTreeSource trees[TREE_LIMIT];
    static RemasterTreeSource anchors[DEBRIS_ANCHOR_LIMIT];
    static Plant plants[UNDERGROWTH_CAP];
    out->count = 0;
    memset(out->first, 0, sizeof out->first);
    if (!g->time[3] || amount <= 0 || radius < 2 || radius > 20 || g->shape[2] <= 0) return;
    int area = (int)g->time[2];
    if (area < 1 || area > 6) return;

    bool bushes_on = remaster_undergrowth_bushes_enabled() != 0;
    if (area > 3 && !bushes_on) return;

    size_t count = remaster_tree_nearby(g->eye, g->shape[2] + radius, trees, TREE_LIMIT);
    size_t anchor_count = bushes_on
        ? remaster_debris_nearby(g->eye, g->shape[2] + 4.f, anchors, DEBRIS_ANCHOR_LIMIT, 100)
        : 0;
    if (!count && !anchor_count) return;

    uint64_t next_version = remaster_tree_grass(area, area == mask_area ? version : 0, mask, &height_extent);
    bool has_mask = next_version != 0;
    if (has_mask) {
        version = next_version;
        mask_area = area;
    } else {
        if (area <= 3) return;
        // Areas 4-6 fall back to terrain-reject + footprint slope validation when
        // no dedicated short-grass bit mask was published for the area.
        height_extent = 500.f;
    }

    float inner = radius * .5f;
    TreeGrid grid = {0};
    for (size_t i = 0; i < count; ++i) {
        const float *root = trees[i].world + 12;
        unsigned slot = cell((int)floorf(root[0] / inner), (int)floorf(root[2] / inner));
        grid.next[i] = grid.first[slot];
        grid.first[slot] = (uint16_t)(i + 1);
    }

    // Woodland herbs, ferns, sedges and briers (areas 1-3 with short-grass mask).
    if (area <= 3 && has_mask && count) {
        for (size_t i = 0; i < count; ++i) {
            const float *origin = trees[i].world + 12;
            if (!stand_visible(vp, origin, (float)radius)) continue;
            uint32_t key = mix_seed((uint32_t)trees[i].id ^ (uint32_t)(trees[i].id >> 32));
            // Nearly bare trees break up the rhythm. The first group hugs
            // the trunk. Other groups scatter outward with fewer companions.
            int groups = unit(key) < .16f ? 2 : 9 + (int)(unit(key + 1) * 6);
            int original = groups;
            // Preserve the first six metres. A larger inner area adds groups
            // in its extra annulus instead of stretching an unchanged count.
            groups = (int)fmaxf(1.f, groups * (inner*inner / 36.f) + unit(key + 21));
            float base = fminf(6.f, inner);
            for (int j = 0; j < groups; ++j) {
                uint32_t group = mix_seed(key + 101u*j);
                if (unit(group) * 200 >= amount && (j || amount < 100)) continue;
                float a = unit(group + 1) * 6.2831853f, t = unit(group + 2);
                float reach = j ? .91f + (base - 1.25f)*t*t : .64f;
                if (j >= original) reach = sqrtf(36.f + (inner*inner - 36.f)*t);
                float x = origin[0] + reach*cosf(a), z = origin[2] + reach*sinf(a);
                // A tree on the edge of a clearing may have grass on only one side.
                // Turn its first group toward that side without relaxing the mask.
                bool edge = !j && !grass_at(origin[0], origin[2]);
                if (!j && !grass_at(x, z)) {
                    edge = true;
                    for (int turn = 1; turn < 8; ++turn) {
                        float angle = a + turn*2.3999632f;
                        float u = origin[0] + reach*cosf(angle), v = origin[2] + reach*sinf(angle);
                        if (grass_at(u, v)) { x = u; z = v; break; }
                    }
                }
                int members = j ? 7 - (int)(3*t) : 6;
                for (int k = 0; k < members; ++k) {
                    uint32_t seed = mix_seed(group + 13u*k + 7);
                    float theta = unit(seed + 7) * 6.2831853f;
                    float offset = k ? .27f + .79f*unit(seed + 8) : 0;
                    float px = x + offset*cosf(theta), pz = z + offset*sinf(theta);
                    float dx = px - origin[0], dz = pz - origin[2], dist2 = dx*dx + dz*dz;
                    if (dist2 < .19f || dist2 > inner*inner) continue;
                    if (inner > 6.f && (j < original) != (dist2 <= 36.f)) continue;
                    unsigned type = k == 1 ? FERN : k == 2 ? SEDGE : FERN + mix_seed(seed) % 3;
                    if (!k && j && t < .80f)
                        type = unit(group + 3) < .63f ? (key + (unsigned)j) % 3 : LOW + (seed & 1);
                    if (!k && !j) type = !edge && unit(key + 2) < .42f ? LOW : CANE;
                    offer(out, plants, g, vp, px, pz, type, seed, area, has_mask);
                }
            }
            scatter(out, plants, g, vp, &grid, trees, origin, key, groups, amount, inner, area, has_mask);
        }
    }

    // Procedural painterly rounded bushes around trees, forest edges and boulders (all 6 areas).
    if (bushes_on) {
        if (count)
            scatter_tree_bushes(out, plants, g, vp, &grid, trees, count, amount, radius, area, has_mask);
        if (anchor_count)
            scatter_boulder_bushes(out, plants, g, vp, anchors, anchor_count, amount, area, has_mask);
    }

    unsigned cursor[UNDERGROWTH_TYPES];
    for (int i = 0; i < UNDERGROWTH_TYPES; ++i) {
        cursor[i] = out->first[i];
        out->first[i + 1] += out->first[i];
    }
    for (unsigned i = 0; i < out->count; ++i)
        matrix(out->world[cursor[plants[i].type]++], plants + i);
}
