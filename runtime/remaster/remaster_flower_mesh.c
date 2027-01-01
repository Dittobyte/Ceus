#include "remaster_flower_mesh.h"
#include <math.h>
#include <string.h>

#define PI_F 3.14159265358979323846f
#define TAU_F 6.28318530717958647692f

// ---------------------------------------------------------------------------
// Curated harmonious linear-RGB palettes per decorative flower kind.
// Kept in the painted meadow luminance range so blooms never clip at noon
// and never glow at dusk/night.
// ---------------------------------------------------------------------------

static const FlowerPalette k_meadow_palettes[] = {
    // 0: Warm cream daisy
    {{0.58f, 0.54f, 0.42f}, {0.72f, 0.69f, 0.59f}, {0.66f, 0.46f, 0.08f}, 0, 0},
    // 1: Wild rose pink
    {{0.54f, 0.21f, 0.28f}, {0.71f, 0.40f, 0.47f}, {0.64f, 0.49f, 0.14f}, 1, 0},
    // 2: Buttercup gold
    {{0.60f, 0.39f, 0.06f}, {0.74f, 0.59f, 0.14f}, {0.42f, 0.24f, 0.04f}, 2, 1},
    // 3: Meadow lavender
    {{0.31f, 0.25f, 0.52f}, {0.50f, 0.43f, 0.68f}, {0.62f, 0.54f, 0.24f}, 3, 2},
    // 4: Forget-me-not sky
    {{0.20f, 0.34f, 0.56f}, {0.40f, 0.56f, 0.74f}, {0.68f, 0.55f, 0.14f}, 3, 0},
};

static const FlowerPalette k_garden_palettes[] = {
    // 0: Peony blush
    {{0.58f, 0.18f, 0.26f}, {0.74f, 0.42f, 0.50f}, {0.68f, 0.58f, 0.32f}, 1, 2},
    // 1: Marigold apricot
    {{0.62f, 0.26f, 0.05f}, {0.75f, 0.47f, 0.12f}, {0.40f, 0.18f, 0.04f}, 2, 1},
    // 2: Cream camellia
    {{0.54f, 0.49f, 0.38f}, {0.72f, 0.68f, 0.58f}, {0.64f, 0.50f, 0.16f}, 0, 0},
    // 3: Wisteria violet
    {{0.36f, 0.20f, 0.50f}, {0.56f, 0.38f, 0.68f}, {0.65f, 0.58f, 0.36f}, 3, 2},
};

static const FlowerPalette k_stalk_palettes[] = {
    // 0: Foxglove rose
    {{0.50f, 0.17f, 0.29f}, {0.67f, 0.36f, 0.48f}, {0.66f, 0.58f, 0.40f}, 1, 2},
    // 1: Wild lupine
    {{0.22f, 0.21f, 0.50f}, {0.44f, 0.40f, 0.69f}, {0.64f, 0.60f, 0.46f}, 3, 2},
    // 2: Meadowsweet cream
    {{0.50f, 0.48f, 0.36f}, {0.68f, 0.66f, 0.54f}, {0.58f, 0.46f, 0.16f}, 0, 0},
    // 3: Goldenrod
    {{0.56f, 0.37f, 0.05f}, {0.72f, 0.56f, 0.13f}, {0.46f, 0.30f, 0.05f}, 2, 1},
};

static const FlowerPalette k_alpine_palettes[] = {
    // 0: Edelweiss ivory
    {{0.52f, 0.51f, 0.44f}, {0.70f, 0.69f, 0.63f}, {0.60f, 0.47f, 0.14f}, 0, 0},
    // 1: Alpine gentian blue
    {{0.14f, 0.24f, 0.54f}, {0.32f, 0.46f, 0.72f}, {0.64f, 0.56f, 0.20f}, 3, 0},
    // 2: Mountain heather pink
    {{0.48f, 0.20f, 0.32f}, {0.65f, 0.39f, 0.50f}, {0.58f, 0.46f, 0.18f}, 1, 3},
    // 3: Mountain avens gold
    {{0.56f, 0.44f, 0.12f}, {0.72f, 0.62f, 0.26f}, {0.52f, 0.34f, 0.06f}, 2, 1},
};

unsigned remaster_flower_palette_count(FlowerKind kind) {
    switch (kind) {
    case FLOWER_KIND_MEADOW: return (unsigned)(sizeof k_meadow_palettes / sizeof k_meadow_palettes[0]);
    case FLOWER_KIND_GARDEN: return (unsigned)(sizeof k_garden_palettes / sizeof k_garden_palettes[0]);
    case FLOWER_KIND_STALK:  return (unsigned)(sizeof k_stalk_palettes / sizeof k_stalk_palettes[0]);
    case FLOWER_KIND_ALPINE: return (unsigned)(sizeof k_alpine_palettes / sizeof k_alpine_palettes[0]);
    default: return 0;
    }
}

const FlowerPalette *remaster_flower_palette_get(FlowerKind kind, unsigned index) {
    unsigned n = remaster_flower_palette_count(kind);
    if (!n) return &k_meadow_palettes[0];
    index %= n;
    switch (kind) {
    case FLOWER_KIND_MEADOW: return &k_meadow_palettes[index];
    case FLOWER_KIND_GARDEN: return &k_garden_palettes[index];
    case FLOWER_KIND_STALK:  return &k_stalk_palettes[index];
    case FLOWER_KIND_ALPINE: return &k_alpine_palettes[index];
    default: return &k_meadow_palettes[0];
    }
}

FlowerKind remaster_flower_kind_for_model(const char *model) {
    if (!model || !*model) return FLOWER_KIND_MEADOW;
    if (strstr(model, "garden")) return FLOWER_KIND_GARDEN;
    if (strstr(model, "area04") || strstr(model, "area05")) return FLOWER_KIND_ALPINE;
    if (strstr(model, "grass")) return FLOWER_KIND_STALK;
    return FLOWER_KIND_MEADOW;
}

// ---------------------------------------------------------------------------
// Deterministic integer hashing for world-space variety
// ---------------------------------------------------------------------------

static uint32_t mix32(uint32_t x) {
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    return x ^ (x >> 16);
}

static float hash01(uint32_t h) {
    return (float)(mix32(h) >> 8) * (1.0f / 16777216.0f);
}

void remaster_flower_variant(FlowerKind kind, float wx, float wz, int area, FlowerVariant *out) {
    if (!out) return;
    if (kind < 0 || kind >= FLOWER_KIND_COUNT) kind = FLOWER_KIND_MEADOW;

    // Fine cell (25 cm) for per-cluster scale, rotation, tilt.
    int32_t qx = (int32_t)floorf(wx * 4.0f);
    int32_t qz = (int32_t)floorf(wz * 4.0f);
    uint32_t seed = mix32((uint32_t)qx * 73856093u ^ (uint32_t)qz * 19349663u ^
                          (uint32_t)(area * 83492791u) ^ (uint32_t)(kind * 2654435761u));

    // Broad patch cell (~3.5 m) so color groups naturally across meadows,
    // with occasional individual accent variation.
    int32_t px = (int32_t)floorf(wx * 0.28f);
    int32_t pz = (int32_t)floorf(wz * 0.28f);
    uint32_t patch_seed = mix32((uint32_t)px * 374761393u ^ (uint32_t)pz * 668265263u ^
                                (uint32_t)(area * 1274126177u) ^ (uint32_t)(kind * 2246822519u));

    unsigned pal_n = remaster_flower_palette_count(kind);
    uint32_t pal_pick = (hash01(seed + 19u) < 0.78f) ? (patch_seed % pal_n) : (mix32(seed + 23u) % pal_n);

    out->scale = 0.78f + 0.50f * hash01(seed + 1u);
    out->yaw = TAU_F * hash01(seed + 2u);
    out->tilt_x = (hash01(seed + 3u) * 2.0f - 1.0f) * 0.14f;
    out->tilt_z = (hash01(seed + 4u) * 2.0f - 1.0f) * 0.14f;
    out->color_jitter = 0.90f + 0.20f * hash01(seed + 5u);
    out->palette_index = (uint8_t)pal_pick;
    out->palette = *remaster_flower_palette_get(kind, pal_pick);
    out->particle_color = out->palette.particle_color;
    out->center_id = out->palette.center_id;
}

void remaster_flower_pack_instance(FlowerKind kind, float wx, float wy, float wz,
                                   float source_scale, int area, FlowerInstance *out,
                                   uint8_t *out_particle_color) {
    FlowerVariant v;
    remaster_flower_variant(kind, wx, wz, area, &v);
    float s = (source_scale > 0.05f && source_scale < 5.0f) ? source_scale : 1.0f;
    out->pos_scale[0] = wx;
    out->pos_scale[1] = wy;
    out->pos_scale[2] = wz;
    out->pos_scale[3] = v.scale * s;
    out->rot_tilt[0] = cosf(v.yaw);
    out->rot_tilt[1] = sinf(v.yaw);
    out->rot_tilt[2] = v.tilt_x;
    out->rot_tilt[3] = v.tilt_z;
    out->petal_base[0] = v.palette.petal_base[0];
    out->petal_base[1] = v.palette.petal_base[1];
    out->petal_base[2] = v.palette.petal_base[2];
    out->petal_base[3] = v.color_jitter;
    out->petal_tip[0] = v.palette.petal_tip[0];
    out->petal_tip[1] = v.palette.petal_tip[1];
    out->petal_tip[2] = v.palette.petal_tip[2];
    out->petal_tip[3] = (float)(v.center_id + (uint8_t)kind * 4u);
    if (out_particle_color) *out_particle_color = v.particle_color;
}

// ---------------------------------------------------------------------------
// Procedural low-poly stylized painted flower geometry builder
// ---------------------------------------------------------------------------

enum {
    BUILD_MAX_VERTS = 280,
    BUILD_MAX_INDICES = 480, // 160 tris max
};

typedef struct {
    FlowerVertex verts[BUILD_MAX_VERTS];
    uint16_t indices[BUILD_MAX_INDICES];
    uint32_t vcount;
    uint32_t icount;
    float max_r;
    float max_y;
} MeshBuilder;

static void vec3_norm(float v[3]) {
    float l = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (l > 1e-6f) {
        v[0] /= l; v[1] /= l; v[2] /= l;
    } else {
        v[0] = 0.0f; v[1] = 1.0f; v[2] = 0.0f;
    }
}

static uint16_t add_vert(MeshBuilder *b, const float pos[3], const float root[3],
                         float u, float v, float tip, float sub_part,
                         const float nrm[3], float shade, float seed, float role) {
    if (b->vcount >= BUILD_MAX_VERTS) return 0;
    uint16_t idx = (uint16_t)b->vcount++;
    FlowerVertex *vt = &b->verts[idx];
    vt->local_pos[0] = pos[0];
    vt->local_pos[1] = pos[1];
    vt->local_pos[2] = pos[2];
    vt->local_root[0] = root[0];
    vt->local_root[1] = root[1];
    vt->local_root[2] = root[2];
    vt->card[0] = u;
    vt->card[1] = v;
    vt->card[2] = fminf(1.0f, fmaxf(0.0f, tip));
    vt->card[3] = sub_part;
    vt->outward[0] = nrm[0];
    vt->outward[1] = nrm[1];
    vt->outward[2] = nrm[2];
    vec3_norm(vt->outward);
    vt->random_role[0] = shade;
    vt->random_role[1] = seed;
    vt->random_role[2] = role;

    float r = sqrtf(pos[0] * pos[0] + pos[2] * pos[2]);
    if (r > b->max_r) b->max_r = r;
    if (pos[1] > b->max_y) b->max_y = pos[1];
    return idx;
}

static void add_tri(MeshBuilder *b, uint16_t a, uint16_t c, uint16_t d) {
    if (b->icount + 3 > BUILD_MAX_INDICES) return;
    b->indices[b->icount++] = a;
    b->indices[b->icount++] = c;
    b->indices[b->icount++] = d;
}

// Add a curved 2-triangle ribbon stem anchored at (rx, 0, rz) rising to top.
static void add_stem(MeshBuilder *b, const float root[3], const float top[3],
                     float half_w, float yaw, float seed) {
    float sx = -sinf(yaw), sz = cosf(yaw);
    float mid[3] = {
        0.5f * (root[0] + top[0]) + (top[0] - root[0]) * 0.12f,
        0.52f * top[1],
        0.5f * (root[2] + top[2]) + (top[2] - root[2]) * 0.12f
    };
    float nrm[3] = {cosf(yaw) * 0.45f, 0.89f, sinf(yaw) * 0.45f};
    float p0[3] = {root[0] - sx * half_w, -0.015f, root[2] - sz * half_w};
    float p1[3] = {root[0] + sx * half_w, -0.015f, root[2] + sz * half_w};
    float p2[3] = {mid[0] - sx * half_w * 0.85f, mid[1], mid[2] - sz * half_w * 0.85f};
    float p3[3] = {mid[0] + sx * half_w * 0.85f, mid[1], mid[2] + sz * half_w * 0.85f};
    float p4[3] = {top[0], top[1], top[2]};

    uint16_t v0 = add_vert(b, p0, root, 0.15f, 0.0f, 0.0f, 0.0f, nrm, 0.72f, seed, 0.0f);
    uint16_t v1 = add_vert(b, p1, root, 0.85f, 0.0f, 0.0f, 0.0f, nrm, 0.72f, seed, 0.0f);
    uint16_t v2 = add_vert(b, p2, root, 0.15f, 0.5f, 0.48f, 0.0f, nrm, 0.88f, seed, 0.0f);
    uint16_t v3 = add_vert(b, p3, root, 0.85f, 0.5f, 0.48f, 0.0f, nrm, 0.88f, seed, 0.0f);
    uint16_t v4 = add_vert(b, p4, root, 0.50f, 1.0f, 0.92f, 0.0f, nrm, 1.00f, seed, 0.0f);

    add_tri(b, v0, v1, v3);
    add_tri(b, v0, v3, v2);
    add_tri(b, v2, v3, v4);
}

// Add a graceful basal leaf blade (2 triangles, diamond-curved).
static void add_leaf(MeshBuilder *b, const float root[3], float yaw,
                     float length, float width, float arch_h, float seed) {
    float dx = cosf(yaw), dz = sinf(yaw);
    float sx = -dz, sz = dx;
    float p0[3] = {root[0], 0.005f, root[2]};
    float p1[3] = {root[0] + dx * length * 0.48f - sx * width, arch_h, root[2] + dz * length * 0.48f - sz * width};
    float p2[3] = {root[0] + dx * length * 0.48f + sx * width, arch_h, root[2] + dz * length * 0.48f + sz * width};
    float p3[3] = {root[0] + dx * length, arch_h * 0.65f, root[2] + dz * length};

    float n_base[3] = {dx * 0.25f, 0.97f, dz * 0.25f};
    float n_tip[3]  = {dx * 0.55f, 0.83f, dz * 0.55f};

    uint16_t v0 = add_vert(b, p0, root, 0.50f, 0.05f, 0.05f, 0.0f, n_base, 0.68f, seed, 0.0f);
    uint16_t v1 = add_vert(b, p1, root, 0.10f, 0.52f, 0.35f, 0.0f, n_base, 0.92f, seed, 0.0f);
    uint16_t v2 = add_vert(b, p2, root, 0.90f, 0.52f, 0.35f, 0.0f, n_base, 0.92f, seed, 0.0f);
    uint16_t v3 = add_vert(b, p3, root, 0.50f, 0.95f, 0.62f, 0.0f, n_tip,  1.05f, seed, 0.0f);

    add_tri(b, v0, v1, v2);
    add_tri(b, v1, v3, v2);
}

// Add a cupped multi-petal blossom head (1 triangle per petal for LOD1, 2 tris per petal for LOD0)
// plus a raised warm pollen center.
static void add_blossom(MeshBuilder *b, const float root[3], const float center[3],
                        int petals, float radius, float cup_lift, float tilt_ang,
                        float yaw, float tip_val, float seed, bool low_lod) {
    float ct = cosf(tilt_ang), st = sinf(tilt_ang);
    float cy = cosf(yaw), sy = sinf(yaw);
    // Local blossom basis: up tilted slightly outward along yaw
    float up[3] = {cy * st, ct, sy * st};
    float fwd[3] = {cy * ct, -st, sy * ct};
    float rgt[3] = {-sy, 0.0f, cy};

    // Center pollen vertex
    float cpos[3] = {
        center[0] + up[0] * (radius * 0.14f),
        center[1] + up[1] * (radius * 0.14f),
        center[2] + up[2] * (radius * 0.14f)
    };
    uint16_t vc = add_vert(b, cpos, root, 0.5f, 0.5f, tip_val, 2.0f, up, 1.0f, seed, 2.0f);

    for (int i = 0; i < petals; ++i) {
        float a = yaw + (TAU_F * (float)i) / (float)petals;
        float ca = cosf(a), sa = sinf(a);
        float pdir[3] = {
            fwd[0] * ca + rgt[0] * sa,
            fwd[1] * ca + rgt[1] * sa,
            fwd[2] * ca + rgt[2] * sa
        };
        float pside[3] = {
            -fwd[0] * sa + rgt[0] * ca,
            -fwd[1] * sa + rgt[1] * ca,
            -fwd[2] * sa + rgt[2] * ca
        };
        float pw = radius * (petals <= 4 ? 0.56f : 0.42f);
        float shade = 0.90f + 0.18f * sinf((float)i * 2.1f + seed * 6.28f);

        float nrm[3] = {
            up[0] * 0.78f + pdir[0] * 0.35f,
            up[1] * 0.78f + pdir[1] * 0.35f,
            up[2] * 0.78f + pdir[2] * 0.35f
        };

        if (low_lod) {
            float pl[3], pr[3];
            for (int k = 0; k < 3; ++k) {
                pl[k] = center[k] + pdir[k] * radius - pside[k] * pw * 0.78f + up[k] * cup_lift;
                pr[k] = center[k] + pdir[k] * radius + pside[k] * pw * 0.78f + up[k] * cup_lift;
            }
            uint16_t vl = add_vert(b, pl, root, 0.18f, 0.92f, tip_val, 1.0f, nrm, shade, seed, 2.0f);
            uint16_t vr = add_vert(b, pr, root, 0.82f, 0.92f, tip_val, 1.0f, nrm, shade, seed, 2.0f);
            add_tri(b, vc, vl, vr);
        } else {
            float pl[3], pr[3], pt[3];
            for (int k = 0; k < 3; ++k) {
                pl[k] = center[k] + pdir[k] * (radius * 0.56f) - pside[k] * pw + up[k] * (cup_lift * 0.55f);
                pr[k] = center[k] + pdir[k] * (radius * 0.56f) + pside[k] * pw + up[k] * (cup_lift * 0.55f);
                pt[k] = center[k] + pdir[k] * radius + up[k] * cup_lift;
            }
            uint16_t vl = add_vert(b, pl, root, 0.12f, 0.55f, tip_val, 1.0f, nrm, shade, seed, 2.0f);
            uint16_t vr = add_vert(b, pr, root, 0.88f, 0.55f, tip_val, 1.0f, nrm, shade, seed, 2.0f);
            uint16_t vt = add_vert(b, pt, root, 0.50f, 0.98f, tip_val, 1.0f, nrm, shade * 1.05f, seed, 2.0f);
            add_tri(b, vc, vl, vr);
            add_tri(b, vl, vt, vr);
        }
    }
}

static void build_meadow(MeshBuilder *b, unsigned lod) {
    bool low = lod > 0;
    const int n_stems = low ? 4 : 5;
    static const float offsets[5][4] = {
        { 0.00f,  0.00f, 0.30f, 0.085f},
        { 0.13f,  0.09f, 0.25f, 0.075f},
        {-0.14f,  0.07f, 0.23f, 0.072f},
        { 0.07f, -0.14f, 0.27f, 0.080f},
        {-0.10f, -0.11f, 0.20f, 0.068f},
    };
    const int n_leaves = low ? 4 : 6;
    for (int i = 0; i < n_leaves; ++i) {
        float ang = (TAU_F * (float)i) / (float)n_leaves + 0.32f;
        float root[3] = {cosf(ang) * 0.04f, 0.0f, sinf(ang) * 0.04f};
        add_leaf(b, root, ang, 0.17f + 0.03f * (float)(i & 1), 0.042f, 0.065f, (float)i * 0.17f);
    }
    for (int i = 0; i < n_stems; ++i) {
        float rx = offsets[i][0], rz = offsets[i][1];
        float h = offsets[i][2], rad = offsets[i][3];
        float root[3] = {rx * 0.55f, 0.0f, rz * 0.55f};
        float top[3]  = {rx * 1.18f, h, rz * 1.18f};
        float yaw = atan2f(rz + 0.01f, rx + 0.01f);
        add_stem(b, root, top, 0.010f, yaw, (float)i * 0.23f);
        add_blossom(b, root, top, low ? 5 : 6, rad, rad * 0.22f,
                    0.18f + 0.05f * (float)(i % 3), yaw, 1.0f, (float)i * 0.23f, low);
    }
}

static void build_garden(MeshBuilder *b, unsigned lod) {
    bool low = lod > 0;
    const int n_stems = low ? 3 : 4;
    static const float offsets[4][4] = {
        { 0.00f,  0.00f, 0.38f, 0.125f},
        { 0.14f,  0.10f, 0.31f, 0.108f},
        {-0.15f,  0.06f, 0.29f, 0.105f},
        { 0.02f, -0.15f, 0.33f, 0.112f},
    };
    const int n_leaves = low ? 4 : 6;
    for (int i = 0; i < n_leaves; ++i) {
        float ang = (TAU_F * (float)i) / (float)n_leaves + 0.18f;
        float root[3] = {cosf(ang) * 0.05f, 0.0f, sinf(ang) * 0.05f};
        add_leaf(b, root, ang, 0.22f + 0.04f * (float)(i & 1), 0.062f, 0.095f, (float)i * 0.19f);
    }
    for (int i = 0; i < n_stems; ++i) {
        float rx = offsets[i][0], rz = offsets[i][1];
        float h = offsets[i][2], rad = offsets[i][3];
        float root[3] = {rx * 0.50f, 0.0f, rz * 0.50f};
        float top[3]  = {rx * 1.15f, h, rz * 1.15f};
        float yaw = atan2f(rz + 0.02f, rx - 0.01f);
        add_stem(b, root, top, 0.013f, yaw, (float)i * 0.27f);
        // Outer petal ring
        add_blossom(b, root, top, low ? 5 : 6, rad, rad * 0.26f,
                    0.20f + 0.04f * (float)i, yaw, 1.0f, (float)i * 0.27f, low);
        // Inner rosette ring on LOD 0 for lush painted garden silhouette
        if (!low) {
            float inner[3] = {top[0], top[1] + 0.018f, top[2]};
            add_blossom(b, root, inner, 5, rad * 0.58f, rad * 0.30f,
                        0.16f, yaw + 0.55f, 1.0f, (float)i * 0.27f + 0.5f, true);
        }
    }
}

static void build_stalk(MeshBuilder *b, unsigned lod) {
    bool low = lod > 0;
    const int n_stalks = low ? 2 : 3;
    static const float stalks[3][4] = {
        { 0.00f,  0.00f, 0.62f, 0.0f},
        { 0.11f,  0.09f, 0.52f, 1.9f},
        {-0.10f, -0.08f, 0.46f, 4.1f},
    };
    const int n_leaves = low ? 3 : 5;
    for (int i = 0; i < n_leaves; ++i) {
        float ang = (TAU_F * (float)i) / (float)n_leaves + 0.45f;
        float root[3] = {cosf(ang) * 0.04f, 0.0f, sinf(ang) * 0.04f};
        add_leaf(b, root, ang, 0.24f, 0.048f, 0.11f, (float)i * 0.21f);
    }
    for (int i = 0; i < n_stalks; ++i) {
        float rx = stalks[i][0], rz = stalks[i][1];
        float h = stalks[i][2], yaw = stalks[i][3];
        float root[3] = {rx * 0.5f, 0.0f, rz * 0.5f};
        float top[3]  = {rx * 1.25f + cosf(yaw) * 0.07f, h, rz * 1.25f + sinf(yaw) * 0.07f};
        add_stem(b, root, top, 0.012f, yaw, (float)i * 0.31f);
        // Tiered blossoms rising along the upper half of each stalk
        int tiers = low ? 2 : 3;
        for (int t = 0; t < tiers; ++t) {
            float frac = 0.55f + 0.45f * ((float)t / (float)(tiers - 1));
            float bp[3] = {
                root[0] + (top[0] - root[0]) * frac,
                top[1] * frac,
                root[2] + (top[2] - root[2]) * frac
            };
            float b_rad = 0.078f * (1.15f - 0.32f * ((float)t / (float)tiers));
            add_blossom(b, root, bp, low ? 4 : 5, b_rad, b_rad * 0.28f,
                        0.45f - 0.22f * ((float)t / (float)tiers),
                        yaw + (float)t * 1.7f, frac, (float)(i * 3 + t) * 0.13f, low || t < tiers - 1);
        }
    }
}

static void build_alpine(MeshBuilder *b, unsigned lod) {
    bool low = lod > 0;
    const int n_stems = low ? 4 : 5;
    static const float offsets[5][4] = {
        { 0.00f,  0.00f, 0.20f, 0.080f},
        { 0.11f,  0.06f, 0.16f, 0.068f},
        {-0.11f,  0.08f, 0.17f, 0.070f},
        { 0.06f, -0.11f, 0.15f, 0.066f},
        {-0.08f, -0.09f, 0.14f, 0.062f},
    };
    const int n_leaves = low ? 4 : 5;
    for (int i = 0; i < n_leaves; ++i) {
        float ang = (TAU_F * (float)i) / (float)n_leaves + 0.25f;
        float root[3] = {cosf(ang) * 0.03f, 0.0f, sinf(ang) * 0.03f};
        add_leaf(b, root, ang, 0.14f, 0.044f, 0.045f, (float)i * 0.15f);
    }
    for (int i = 0; i < n_stems; ++i) {
        float rx = offsets[i][0], rz = offsets[i][1];
        float h = offsets[i][2], rad = offsets[i][3];
        float root[3] = {rx * 0.6f, 0.0f, rz * 0.6f};
        float top[3]  = {rx * 1.1f, h, rz * 1.1f};
        float yaw = atan2f(rz + 0.01f, rx - 0.02f);
        add_stem(b, root, top, 0.009f, yaw, (float)i * 0.29f);
        // Star-cupped alpine bloom (deep cup)
        add_blossom(b, root, top, 5, rad, rad * 0.42f,
                    0.15f + 0.04f * (float)(i & 1), yaw, 1.0f, (float)i * 0.29f, low);
    }
}

// Static mesh cache (4 kinds x 2 LODs)
static MeshBuilder k_builders[FLOWER_KIND_COUNT][FLOWER_LOD_COUNT];
static FlowerMesh k_meshes[FLOWER_KIND_COUNT][FLOWER_LOD_COUNT];
static bool k_meshes_built;

static void ensure_meshes_built(void) {
    if (k_meshes_built) return;
    for (int k = 0; k < FLOWER_KIND_COUNT; ++k) {
        for (unsigned lod = 0; lod < FLOWER_LOD_COUNT; ++lod) {
            MeshBuilder *b = &k_builders[k][lod];
            memset(b, 0, sizeof *b);
            switch ((FlowerKind)k) {
            case FLOWER_KIND_MEADOW: build_meadow(b, lod); break;
            case FLOWER_KIND_GARDEN: build_garden(b, lod); break;
            case FLOWER_KIND_STALK:  build_stalk(b, lod);  break;
            case FLOWER_KIND_ALPINE: build_alpine(b, lod); break;
            default: break;
            }
            k_meshes[k][lod] = (FlowerMesh){
                .vertices = b->verts,
                .indices = b->indices,
                .vertex_count = b->vcount,
                .index_count = b->icount,
                .bound_radius = b->max_r,
                .bound_height = b->max_y,
            };
        }
    }
    k_meshes_built = true;
}

const FlowerMesh *remaster_flower_mesh_get(FlowerKind kind, unsigned lod) {
    ensure_meshes_built();
    if (kind < 0 || kind >= FLOWER_KIND_COUNT) kind = FLOWER_KIND_MEADOW;
    if (lod >= FLOWER_LOD_COUNT) lod = FLOWER_LOD_COUNT - 1;
    return &k_meshes[kind][lod];
}

size_t remaster_flower_mesh_memory_bytes(void) {
    ensure_meshes_built();
    size_t total = 0;
    for (int k = 0; k < FLOWER_KIND_COUNT; ++k) {
        for (unsigned lod = 0; lod < FLOWER_LOD_COUNT; ++lod) {
            const FlowerMesh *m = &k_meshes[k][lod];
            total += (size_t)m->vertex_count * sizeof(FlowerVertex);
            total += (size_t)m->index_count * sizeof(uint16_t);
        }
    }
    return total;
}

// ---------------------------------------------------------------------------
// Procedural 128x128 painted petal/leaf atlas (linear RGBA8, straight alpha)
// Encodes soft brush-stroke pigment modulation in RGB and clean teardrop petal
// silhouette alpha in A so low-poly petals look hand-painted.
// ---------------------------------------------------------------------------

static float smoothstepf(float e0, float e1, float x) {
    float t = fminf(1.0f, fmaxf(0.0f, (x - e0) / (e1 - e0)));
    return t * t * (3.0f - 2.0f * t);
}

void remaster_flower_atlas_generate(uint8_t *rgba_out, unsigned size) {
    if (!rgba_out || size == 0) return;
    float inv = 1.0f / (float)size;
    for (unsigned y = 0; y < size; ++y) {
        float v = ((float)y + 0.5f) * inv; // 0 = base, 1 = outer tip
        for (unsigned x = 0; x < size; ++x) {
            float u = ((float)x + 0.5f) * inv; // 0.5 = petal centerline
            float du = (u - 0.5f) * 2.0f;      // -1..1
            // Soft rounded petal silhouette: narrow at base, full at v=0.65, rounded tip
            float width_profile = 0.28f + 0.68f * sinf(fminf(1.0f, v * 1.05f) * PI_F * 0.88f);
            float radial = fabsf(du) / fmaxf(0.05f, width_profile);
            float tip_round = smoothstepf(1.02f, 0.84f, v + 0.18f * du * du);
            float edge = smoothstepf(1.06f, 0.72f, radial) * tip_round;

            // Subtle hand-painted brushstroke veins running base-to-tip
            float vein = 0.5f + 0.5f * cosf(du * 18.0f + sinf(v * 9.0f) * 0.9f);
            float grain = 0.93f + 0.09f * vein + 0.06f * sinf((u * 13.0f + v * 17.0f) * PI_F);
            float shade = fminf(1.0f, fmaxf(0.72f, grain * (0.88f + 0.14f * v)));

            uint8_t rgb = (uint8_t)(shade * 255.0f + 0.5f);
            uint8_t a = (uint8_t)(fminf(1.0f, fmaxf(0.0f, edge)) * 255.0f + 0.5f);
            uint8_t *px = rgba_out + (size_t)(y * size + x) * 4u;
            px[0] = rgb;
            px[1] = rgb;
            px[2] = rgb;
            px[3] = a;
        }
    }
}
