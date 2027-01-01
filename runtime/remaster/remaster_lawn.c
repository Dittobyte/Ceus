// Universal painted grass blade placement across every grass-textured terrain surface.
// Render-only: never modifies placement, collision, navigation, stealth patches or saves.
#include "remaster_lawn.h"
#include "remaster_tree_density.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static uint32_t mix_seed(uint32_t n) {
    n = (n ^ (n >> 16)) * 0x7feb352du;
    n = (n ^ (n >> 15)) * 0x846ca68bu;
    return n ^ (n >> 16);
}

static float unit(uint32_t n) {
    return (mix_seed(n) >> 8) * (1.f / 16777216.f);
}

static float env_density(void) {
    const char *s = getenv("CEUS_UNIVERSAL_GRASS_DENSITY");
    if (!s || !*s) return 1.0f;
    char *end;
    float v = strtof(s, &end);
    if (end == s || *end || !isfinite(v)) return 1.0f;
    return fminf(1.5f, fmaxf(0.25f, v));
}

static bool env_leaf_carpet_enabled(void) {
    const char *s = getenv("CEUS_LEAF_CARPET");
    if (!s || !*s) return true;
    if (!strcmp(s, "0") || !strcmp(s, "false") || !strcmp(s, "FALSE") ||
        !strcmp(s, "off") || !strcmp(s, "OFF")) return false;
    return true;
}

// Reject a 4x4 cell block against the camera's left/right/near frustum planes.
static bool block_visible(const float *vp, float cx, float cz, float radius, float h_extent) {
    if (!vp) return true;
    float x = vp[0] * cx + vp[8] * cz + vp[12];
    float w = vp[3] * cx + vp[11] * cz + vp[15];
    float pad = 1.6f * (fabsf(vp[0]) + fabsf(vp[4]) + fabsf(vp[8]) + 1.f);
    for (int sign = -1; sign <= 1; sign += 2) {
        float dx = vp[3] + sign * vp[0];
        float dz = vp[11] + sign * vp[8];
        float h = h_extent * fabsf(vp[7] + sign * vp[4]);
        if (w + sign * x + pad + h + radius * sqrtf(dx * dx + dz * dz) < 0.f)
            return false;
    }
    return true;
}

static bool point_visible(const float *vp, float x, float y, float z) {
    if (!vp) return true;
    float w = vp[3] * x + vp[7] * y + vp[11] * z + vp[15];
    if (w < -1.5f) return false;
    for (int k = 0; k < 2; ++k) {
        float p = vp[k] * x + vp[k + 4] * y + vp[k + 8] * z + vp[k + 12];
        float margin = fabsf(vp[k]) + fabsf(vp[k + 4]) + fabsf(vp[k + 8]) + 1.25f;
        if (fabsf(p) > w + 1.35f * margin) return false;
    }
    return true;
}

// Bilinearly sample the 1024x1024 grass coverage map so blade height tapers smoothly
// across cell borders next to dirt paths, rock faces and shorelines.
static float sample_density(const uint8_t *map, float x, float z) {
    if (!(x >= 0.f && x < 1025.f && z >= 0.f && z < 1025.f)) return 0.f;
    float u = x * (1024.f / 1025.f) - 0.5f;
    float v = z * (1024.f / 1025.f) - 0.5f;
    int x0 = (int)floorf(u), z0 = (int)floorf(v);
    float fx = u - (float)x0, fv = v - (float)z0;
    int x1 = x0 + 1, z1 = z0 + 1;
    if (x0 < 0) x0 = 0; else if (x0 > 1023) x0 = 1023;
    if (x1 < 0) x1 = 0; else if (x1 > 1023) x1 = 1023;
    if (z0 < 0) z0 = 0; else if (z0 > 1023) z0 = 1023;
    if (z1 < 0) z1 = 0; else if (z1 > 1023) z1 = 1023;
    // Never bleed blades into a hard-rejected / hiding-grass cell (value == 0).
    uint8_t c00 = map[z0 * 1024 + x0];
    uint8_t c10 = map[z0 * 1024 + x1];
    uint8_t c01 = map[z1 * 1024 + x0];
    uint8_t c11 = map[z1 * 1024 + x1];
    int cx = (int)(x * (1024.f / 1025.f));
    int cz = (int)(z * (1024.f / 1025.f));
    if (cx < 0 || cx > 1023 || cz < 0 || cz > 1023 || map[cz * 1024 + cx] == 0)
        return 0.f;
    float a = (float)c00 + fx * ((float)c10 - (float)c00);
    float b = (float)c01 + fx * ((float)c11 - (float)c01);
    return (a + fv * (b - a)) * (1.f / 255.f);
}

// Bilinearly sample the 512x512 canopy leaf-carpet density map (0..1).
static float sample_leaf_carpet(const uint8_t *carpet, float x, float z) {
    if (!carpet || !(x >= 0.f && x < 1025.f && z >= 0.f && z < 1025.f)) return 0.f;
    const int SIDE = REMASTER_LEAF_CARPET_SIDE;
    float u = x * ((float)SIDE / 1025.f) - 0.5f;
    float v = z * ((float)SIDE / 1025.f) - 0.5f;
    int x0 = (int)floorf(u), z0 = (int)floorf(v);
    float fx = u - (float)x0, fv = v - (float)z0;
    int x1 = x0 + 1, z1 = z0 + 1;
    if (x0 < 0) x0 = 0; else if (x0 >= SIDE) x0 = SIDE - 1;
    if (x1 < 0) x1 = 0; else if (x1 >= SIDE) x1 = SIDE - 1;
    if (z0 < 0) z0 = 0; else if (z0 >= SIDE) z0 = SIDE - 1;
    if (z1 < 0) z1 = 0; else if (z1 >= SIDE) z1 = SIDE - 1;
    float c00 = (float)carpet[z0 * SIDE + x0];
    float c10 = (float)carpet[z0 * SIDE + x1];
    float c01 = (float)carpet[z1 * SIDE + x0];
    float c11 = (float)carpet[z1 * SIDE + x1];
    float a = c00 + fx * (c10 - c00);
    float b = c01 + fx * (c11 - c01);
    return (a + fv * (b - a)) * (1.f / 255.f);
}

typedef struct {
    RemasterLawnInstance inst;
    float dist2;
    bool far_ring;
} Candidate;

static void sift_down(Candidate *heap, uint32_t cap, uint32_t i) {
    Candidate item = heap[i];
    uint32_t child;
    while ((child = i * 2u + 1u) < cap) {
        if (child + 1u < cap && heap[child].dist2 < heap[child + 1u].dist2)
            ++child;
        if (item.dist2 >= heap[child].dist2) break;
        heap[i] = heap[child];
        i = child;
    }
    heap[i] = item;
}

static void push_candidate(Candidate *heap, uint32_t *count, const Candidate *c) {
    if (*count < REMASTER_LAWN_CAP) {
        heap[(*count)++] = *c;
        if (*count == REMASTER_LAWN_CAP) {
            for (uint32_t i = REMASTER_LAWN_CAP / 2u; i > 0; --i)
                sift_down(heap, REMASTER_LAWN_CAP, i - 1u);
        }
    } else if (c->dist2 < heap[0].dist2) {
        heap[0] = *c;
        sift_down(heap, REMASTER_LAWN_CAP, 0);
    }
}

static void scan_ring(const uint8_t *map, const uint8_t *carpet, const RemasterGrass *g, const float *vp,
                      float h_extent, float stride, float r_min, float r_max,
                      bool far_ring, Candidate *heap, uint32_t *count) {
    if (r_max <= r_min || stride <= 0.05f) return;
    const float ex = g->eye[0], ey = g->eye[1], ez = g->eye[2];
    const float r_min2 = r_min * r_min;
    const float r_max2 = r_max * r_max;
    const float jitter = stride * 0.44f;

    int gx0 = (int)floorf((ex - r_max) / stride);
    int gx1 = (int)ceilf((ex + r_max) / stride);
    int gz0 = (int)floorf((ez - r_max) / stride);
    int gz1 = (int)ceilf((ez + r_max) / stride);

    // Clamp to valid terrain domain [0, 1025].
    int lo_x = (int)floorf(0.f / stride), hi_x = (int)ceilf(1025.f / stride);
    int lo_z = (int)floorf(0.f / stride), hi_z = (int)ceilf(1025.f / stride);
    if (gx0 < lo_x) gx0 = lo_x;
    if (gx1 > hi_x) gx1 = hi_x;
    if (gz0 < lo_z) gz0 = lo_z;
    if (gz1 > hi_z) gz1 = hi_z;

    const int BLK = 4;
    const float blk_r = stride * (float)BLK * 0.78f;

    for (int bz = gz0; bz <= gz1; bz += BLK) {
        int z_end = bz + BLK - 1;
        if (z_end > gz1) z_end = gz1;
        float cz = ((float)(bz + z_end) * 0.5f + 0.5f) * stride;
        for (int bx = gx0; bx <= gx1; bx += BLK) {
            int x_end = bx + BLK - 1;
            if (x_end > gx1) x_end = gx1;
            float cx = ((float)(bx + x_end) * 0.5f + 0.5f) * stride;

            // Quick radial + frustum block reject.
            float bdx = cx - ex, bdz = cz - ez;
            float bd = sqrtf(bdx * bdx + bdz * bdz);
            if (bd - blk_r > r_max || bd + blk_r < r_min) continue;
            if (!block_visible(vp, cx, cz, blk_r, h_extent)) continue;

            for (int gz = bz; gz <= z_end; ++gz) {
                for (int gx = bx; gx <= x_end; ++gx) {
                    uint32_t seed = ((uint32_t)gx * 73856093u) ^ ((uint32_t)gz * 19349663u) ^
                                    (far_ring ? 0x9e3779b9u : 0x517cc1b7u);
                    float wx = ((float)gx + 0.5f) * stride + (unit(seed + 1u) - 0.5f) * 2.f * jitter;
                    float wz = ((float)gz + 0.5f) * stride + (unit(seed + 2u) - 0.5f) * 2.f * jitter;

                    float dx = wx - ex, dz = wz - ez;
                    float h2 = dx * dx + dz * dz;
                    if (h2 < r_min2 || h2 >= r_max2) continue;

                    float dens = sample_density(map, wx, wz);
                    if (dens < 0.08f) continue;

                    float wy = 0.f, norm[3] = {0.f, 1.f, 0.f};
                    if (!remaster_tree_ground(wx, wz, &wy, norm) || norm[1] < 0.58f) continue;

                    float dy = wy - ey;
                    float d2 = h2 + dy * dy;
                    if (d2 >= r_max2 || d2 < 0.45f * 0.45f) continue;
                    if (!point_visible(vp, wx, wy + 0.25f, wz)) continue;

                    // Natural meadow height variation matching normal short grass, tapering smoothly
                    // near roads/dirt/rocks where dens drops below 0.70.
                    float edge = fminf(1.f, dens / 0.70f);
                    float scale = (0.42f + 0.58f * edge) * (0.86f + 0.28f * unit(seed + 3u));

                    // Strongly clear & thin universal grass blades beneath dense tree canopies
                    // so shady forest floors naturally open up to reveal the fallen leaf bed.
                    if (carpet) {
                        float litter = sample_leaf_carpet(carpet, wx, wz);
                        if (litter > 0.18f) {
                            float ct = fminf(1.f, (litter - 0.18f) / 0.34f);
                            float csm = ct * ct * (3.f - 2.f * ct);
                            if (unit(seed + 5u) < 0.94f * csm) continue;
                        }
                        if (litter > 0.10f) {
                            float t = fminf(1.f, (litter - 0.10f) / 0.45f);
                            float sm = t * t * (3.f - 2.f * t);
                            float heavy_scale = 0.25f + 0.30f * unit(seed + 4u);
                            scale *= 1.f - sm * (1.f - heavy_scale);
                        }
                    }

                    Candidate c;
                    c.inst.pos_scale[0] = wx;
                    c.inst.pos_scale[1] = wy;
                    c.inst.pos_scale[2] = wz;
                    c.inst.pos_scale[3] = scale;
                    c.inst.norm_edge[0] = norm[0];
                    c.inst.norm_edge[1] = norm[1];
                    c.inst.norm_edge[2] = norm[2];
                    c.inst.norm_edge[3] = edge;
                    c.dist2 = d2;
                    c.far_ring = far_ring;
                    push_candidate(heap, count, &c);
                }
            }
        }
    }
}

void remaster_lawn_build(RemasterLawn *out, const RemasterGrass *g, const float vp[16]) {
    static uint8_t density_map[REMASTER_LAWN_PIX];
    static int cached_area = -1;
    static uint64_t cached_version = 0;
    static float cached_extent = 128.f;
    static uint8_t carpet_map[REMASTER_LEAF_CARPET_PIX];
    static int cached_carpet_area = -1;
    static uint64_t cached_carpet_version = 0;
    static Candidate heap[REMASTER_LAWN_CAP];

    out->near_count = 0;
    out->far_count = 0;
    if (!g || g->time[3] <= 0.5f || g->shape[2] <= 1.f) return;

    int area = (int)g->time[2];
    if (area < 1 || area > 6) return;
    if (area != cached_area) {
        cached_version = 0;
        cached_area = area;
    }
    uint64_t ver = remaster_tree_lawn(area, cached_version, density_map, &cached_extent);
    if (!ver) return;
    cached_version = ver;

    const uint8_t *carpet = NULL;
    if (env_leaf_carpet_enabled()) {
        if (area != cached_carpet_area) {
            cached_carpet_version = 0;
            cached_carpet_area = area;
        }
        uint64_t cver = remaster_tree_leaf_carpet(area, cached_carpet_version, carpet_map);
        if (cver) {
            cached_carpet_version = cver;
            carpet = carpet_map;
        }
    }

    float fade_end = g->shape[2] + 3.0f; // cover per-tuft fade stagger cleanly
    if (fade_end > 44.f) fade_end = 44.f;
    float dens_scale = env_density();
    float inv_sqrt = 1.f / sqrtf(dens_scale);
    float near_stride = 0.52f * inv_sqrt;
    float far_stride = 0.86f * inv_sqrt;
    float split = g->debug[2] < 0.5f ? 0.f : fminf(13.5f, fade_end);

    uint32_t total = 0;
    if (split > 0.5f)
        scan_ring(density_map, carpet, g, vp, cached_extent, near_stride, 0.f, split, false, heap, &total);
    if (fade_end > split)
        scan_ring(density_map, carpet, g, vp, cached_extent, far_stride, split, fade_end, true, heap, &total);

    uint32_t near_n = 0, far_n = 0;
    for (uint32_t i = 0; i < total; ++i) {
        if (heap[i].far_ring) ++far_n;
        else ++near_n;
    }
    uint32_t n_cur = 0, f_cur = near_n;
    for (uint32_t i = 0; i < total; ++i) {
        if (heap[i].far_ring) out->inst[f_cur++] = heap[i].inst;
        else out->inst[n_cur++] = heap[i].inst;
    }
    out->near_count = near_n;
    out->far_count = far_n;
}
