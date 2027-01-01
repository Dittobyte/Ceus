// The nine ordinary tree kinds, and seed -> finished CVM1 models (docs/remaster/tree-generator.md).
#include "remaster_treegen_tree.h"
#include <stdlib.h>
#include <string.h>

const char *const treegen_names[TREEGEN_KINDS] = {"oak", "slim", "birch", "round", "spire", "pine", "snowfir", "rowan", "snowcrown"};

// (The bark of oak, slim, round, spire and snow crown shares one grain.)
#define OAKEN {2.7, .42}
#define SLIM .id = 2, .ages = {.35, .45, .20}, \
    .height = {9, 24}, .trunk = {.11, .42}, .taper = 2.3, .lean = {2, 4}, .kink = {4, 6}, .yield = {4, 7}, \
    .clear = {3.0, 9.5}, .walk = .25, .limbs = {7, 13}, .steep = {56, 24}, .crown = {5.5, 13.5}, \
    .shape = {.72, 1, .95, .74, .42}, .shapes = 5, .internode = {.75, 1.35}, \
    .limb_kink = 13, .limb_up = .09, .limb_wander = .4, \
    .side = {1, 2, {32, 52}, .60}, .sub = {2, 1, {30, 50}, .5}, \
    .pad = {1.0, 1.85}, .flat = .82, .pad_spread = .30, .apart = .55, \
    .leaf = {.68, .84}, .cover = {1.6, 1.35}, .spray = .30, .most = 5200, \
    .bow = {.030, .026}, .widen = 1.14, .group_per = 6, .group_size = .48, .group_reach = .66, .group_bridge = .45, \
    .roots = {4, 6}, .root_reach = {.6, .9}, .stubs = {1, 3}, .knots = {.4, 2}, .bare = {3, 7}, \
    .wood_kind = 1, .bark = 32, .grain = OAKEN
#define ROUND .trunk = {.16, .66}, .ages = {.35, .50, .15}, .taper = 2.15, .lean = {3, 7}, .kink = {8, 11}, .yield = {11, 17}, \
    .clear = {1.5, 5.2}, .walk = .35, .limbs = {5, 8}, \
    .shape = {.90, 1, .96, .80, .52}, .shapes = 5, .internode = {.8, 1.7}, \
    .limb_kink = 15, .limb_up = .13, .limb_wander = .45, \
    .side = {1, 1, {34, 56}, .60}, .sub = {2, 1, {34, 54}, .55}, \
    .pad = {1.15, 2.25}, .flat = .92, .pad_spread = .24, \
    .leaf = {.66, .86}, .cover = {1.6, 1.4}, .spray = .26, .most = 6200, \
    .bow = {.030, .026}, .widen = 1, .group_per = 7, .group_size = .48, .group_reach = .66, .group_bridge = .70, \
    .roots = {5, 7}, .root_reach = {.7, 1.05}, .stubs = {0, 2}, .knots = {.4, 2}, .bare = {0, 3}, .bark = 32, .grain = OAKEN

const Recipe tg_recipes[TREEGEN_KINDS] = {
    [TREEGEN_OAK] = {.id = 1, .ages = {.40, .45, .15},
        .height = {8, 22.5}, .trunk = {.17, .78}, .taper = 2.15, .lean = {3, 8}, .kink = {9, 13}, .yield = {13, 20},
        .clear = {1.9, 5.3}, .walk = .35, .limbs = {4, 7}, .steep = {66, 22}, .crown = {7.5, 27},
        .shape = {.86, 1, .95, .78, .50}, .shapes = 5, .internode = {.9, 2.1},
        .limb_kink = 17, .limb_up = .10, .limb_wander = .5,
        .side = {1, 1, {38, 62}, .62}, .sub = {2, 1, {35, 55}, .55},
        .pad = {1.25, 2.7}, .flat = .84, .pad_spread = .28, .apart = .47,
        .leaf = {.72, .92}, .cover = {1.6, 1.35}, .spray = .28, .most = 6400,
        .bow = {.030, .026}, .widen = 1, .group_per = 7, .group_size = .47, .group_reach = .66, .group_bridge = .30,
        .roots = {5, 7}, .root_reach = {.7, 1.15}, .stubs = {0, 3}, .knots = {.4, 2.2}, .bare = {1, 4},
        .leaf_kind = 7, .wood_kind = 1, .bark = 32, .grain = OAKEN},
    [TREEGEN_SLIM] = {SLIM, .leaf_kind = 7},
    // The slim tree in autumn. It keeps the seeds of the green one.
    [TREEGEN_ROWAN] = {SLIM, .leaf_kind = 2},
    [TREEGEN_BIRCH] = {.id = 3, .ages = {.35, .50, .15},
        .height = {8, 19.5}, .trunk = {.085, .33}, .taper = 2.25, .lean = {3, 5}, .kink = {5, 7}, .yield = {5, 9},
        .clear = {2.6, 6.4}, .walk = .25, .limbs = {7, 12}, .steep = {50, 20}, .crown = {4.6, 11},
        .shape = {.80, 1, .92, .70, .40}, .shapes = 5, .internode = {.7, 1.2},
        .limb_kink = 15, .limb_up = .04, .limb_wander = .4,
        .side = {1, 1, {30, 50}, .58}, .sub = {2, 1, {30, 50}, .5},
        .pad = {.85, 1.45}, .flat = .98, .pad_spread = .30, .apart = .50,
        .leaf = {.58, .74}, .cover = {1.45, 1.3}, .spray = .50, .most = 5200,
        .bow = {.030, .026}, .widen = 1, .group_per = 6, .group_size = .48, .group_reach = .68, .group_bridge = .45,
        .roots = {4, 6}, .root_reach = {.45, .7}, .stubs = {0, 2}, .knots = {.4, 1.6}, .bare = {1, 4},
        .leaf_kind = 0, .wood_kind = 0, .bark = 48, .grain = {1, .62}},
    [TREEGEN_ROUND] = {.id = 4, ROUND, .height = {6.5, 18.5}, .steep = {64, 16}, .crown = {6.5, 19}, .apart = .40,
        .leaf_kind = 0, .wood_kind = 1},
    // A broad crown under snow.
    [TREEGEN_SNOWCROWN] = {.id = 8, ROUND, .height = {6.5, 17}, .steep = {66, 20}, .crown = {6.5, 17.5}, .apart = .46,
        .snow = .80, .leaf_kind = 3, .wood_kind = 5},
    [TREEGEN_SPIRE] = {.id = 5, .ages = {.35, .50, .15},
        .height = {7.5, 20.5}, .trunk = {.12, .48}, .taper = 2.25, .lean = {2, 5}, .kink = {6, 8}, .yield = {6, 10},
        .clear = {1.6, 5.2}, .walk = .32, .limbs = {8, 14}, .steep = {46, 16}, .crown = {4.6, 11},
        .shape = {.84, 1, .94, .72, .40}, .shapes = 5, .internode = {.75, 1.4},
        .limb_kink = 14, .limb_up = .15, .limb_wander = .4,
        .side = {1, 1, {30, 48}, .56}, .sub = {2, 1, {30, 48}, .5},
        .pad = {1.0, 1.75}, .flat = .90, .pad_spread = .30, .apart = .46,
        .leaf = {.66, .84}, .cover = {1.55, 1.35}, .spray = .30, .most = 5600,
        .bow = {.028, .022}, .widen = 1, .group_per = 6, .group_size = .48, .group_reach = .66, .group_bridge = .55,
        .roots = {4, 6}, .root_reach = {.6, .9}, .stubs = {0, 2}, .knots = {.4, 2}, .bare = {0, 3},
        .leaf_kind = 6, .wood_kind = 1, .bark = 32, .grain = OAKEN},
    [TREEGEN_PINE] = {.id = 6, .ages = {.35, .50, .15}, .layers = true,
        .height = {6.5, 25}, .trunk = {.11, .56}, .taper = 2, .clear = {.9, 5.4}, .walk = .42, .crown = {3.8, 12.5},
        .shape = {.86, 1, .86, .68, .48, .22}, .shapes = 6,
        .gap = {.55, 1.10}, .boughs = {6, 4}, .rise = {.06, .55}, .sag = {.24, .10}, .hang = .55,
        .pad = {.7, 1.2}, .flat = .42, .leaf = {.62, .98}, .cover = {2.3, 2}, .spray = 1, .most = 4600,
        .bow = {.012, .010}, .widen = 1, .roots = {5, 7}, .root_reach = {.5, .8}, .stubs = {1, 4}, .knots = {0, 1}, .bare = {2, 6},
        .leaf_kind = 3, .wood_kind = 1, .bark = 32, .grain = {1.9, .62}},
    [TREEGEN_SNOWFIR] = {.id = 7, .ages = {.35, .50, .15}, .layers = true,
        .height = {6.5, 23}, .trunk = {.11, .54}, .taper = 2, .clear = {.8, 5.4}, .walk = .42, .crown = {4, 12},
        .shape = {.94, 1, .84, .64, .42, .18}, .shapes = 6,
        .gap = {.55, 1.12}, .boughs = {6, 4}, .rise = {-.02, .42}, .sag = {.28, .14}, .hang = .75,
        .pad = {.7, 1.2}, .flat = .42, .leaf = {.62, .98}, .cover = {2.3, 2}, .spray = 1, .most = 4600,
        .bow = {.012, .010}, .widen = 1, .roots = {5, 7}, .root_reach = {.5, .8}, .stubs = {1, 3}, .knots = {0, 1}, .bare = {1, 4},
        .snow = .62, .leaf_kind = 3, .wood_kind = 5, .bark = 32, .grain = {1.9, .62}},
};

typedef struct Chunk { struct Chunk *next; size_t used, size; } Chunk;
void *tg_alloc(Arena *a, size_t bytes) {
    enum { CHUNK = 4 << 20, HEAD = (sizeof(Chunk) + 15) & ~15 };
    static _Alignas(16) uint8_t nothing[16];
    bytes = (bytes + 15) & ~(size_t)15;
    if (!bytes) return nothing;
    if (!a->head || a->head->size - a->head->used < bytes) {
        size_t size = bytes > CHUNK ? bytes : CHUNK;
        Chunk *c = calloc(1, HEAD + size);
        if (!c) longjmp(a->failed, 1);  // back to treegen_make, which frees the rest
        *c = (Chunk){a->head, 0, size};
        a->head = c;
    }
    void *p = (uint8_t *)a->head + HEAD + a->head->used;
    a->head->used += bytes;
    return p;
}
static void release(Arena *a) {
    for (Chunk *c = a->head, *next; c; c = next) {
        next = c->next;
        free(c);
    }
    a->head = NULL;
}

uint32_t tg_vertex(Out *o, const double row[16]) {
    if (o->nv == o->cv) {
        uint32_t cap = o->cv ? 2 * o->cv : 4096;
        float (*v)[16] = tg_alloc(o->mem, cap * sizeof *v);
        if (o->nv) memcpy(v, o->v, o->nv * sizeof *v);
        o->v = v;
        o->cv = cap;
    }
    for (int i = 0; i < 16; i++) o->v[o->nv][i] = (float)row[i];
    return o->nv++;
}
void tg_index(Out *o, int list, uint32_t i) {
    if (o->nf[list] == o->cf[list]) {
        uint32_t cap = o->cf[list] ? 2 * o->cf[list] : 8192;
        uint32_t *f = tg_alloc(o->mem, cap * sizeof *f);
        if (o->nf[list]) memcpy(f, o->f[list], o->nf[list] * sizeof *f);
        o->f[list] = f;
        o->cf[list] = cap;
    }
    o->f[list][o->nf[list]++] = i;
}

// CVM1: header, then per level four counts, 64-byte vertices and 16-bit indices. The middle
// index list (leaf cores) stays empty.
static uint8_t *pack(const Out *level, int count, size_t *size) {
    size_t n = 16;
    for (int i = 0; i < count; i++) {
        if (!level[i].nv || level[i].nv > UINT16_MAX) return NULL;
        n += 16 + level[i].nv * 64 + (level[i].nf[0] + level[i].nf[1]) * 2;
    }
    uint8_t *file = malloc(n), *p = file;
    if (!file) return NULL;
    memcpy(p, "CVM1", 4);
    memcpy(p + 4, (uint32_t[3]){count, 64, 0}, 12);
    p += 16;
    for (int i = 0; i < count; i++) {
        const Out *o = &level[i];
        memcpy(p, (uint32_t[4]){o->nv, o->nf[0], 0, o->nf[1]}, 16);
        memcpy(p + 16, o->v, o->nv * 64);
        p += 16 + o->nv * 64;
        for (int k = 0; k < 2; k++) for (uint32_t j = 0; j < o->nf[k]; j++, p += 2) {
            uint16_t x = (uint16_t)o->f[k][j];
            memcpy(p, &x, 2);
        }
    }
    *size = n;
    return file;
}

// Where leaves fall from: the largest groups, and low outer leaves in eight directions.
static void leaf_sources(const Tree *t, const Out *near, TreegenResult *out) {
    for (int i = 0; i < t->npad; i++) {
        const Pad *a = &t->pad[i];
        unsigned k = 0;
        while (k < out->crowns && out->crown[k][3] >= a->rx) k++;
        if (k == TREEGEN_CROWNS) continue;
        if (out->crowns < TREEGEN_CROWNS) out->crowns++;
        memmove(out->crown[k + 1], out->crown[k], (out->crowns - 1 - k) * sizeof *out->crown);
        memcpy(out->crown[k], (float[4]){(float)a->c.x, (float)a->c.y, (float)a->c.z, (float)a->rx}, 16);
    }
    float score[TREEGEN_ANCHORS], at[TREEGEN_ANCHORS][3];
    for (int i = 0; i < TREEGEN_ANCHORS; i++) score[i] = 1e30f;
    for (uint32_t i = 0; i < near->nv; i++) {
        const float *v = near->v[i];
        float flat = sqrtf(v[0] * v[0] + v[2] * v[2]);
        if (flat > out->reach) out->reach = flat;
        if (v[1] > out->top) out->top = v[1];
        if (v[15] != 2) continue;
        // v[3..5] is the middle of the card.
        int side = (v[3] > 0) | (v[5] > 0) << 1 | (fabsf(v[3]) > fabsf(v[5])) << 2;
        float rank = v[4] - .25f * sqrtf(v[3] * v[3] + v[5] * v[5]);
        if (rank >= score[side]) continue;
        score[side] = rank;
        memcpy(at[side], v + 3, 12);
    }
    for (int i = 0; i < TREEGEN_ANCHORS; i++)
        if (score[i] < 1e30f) memcpy(out->anchor[out->anchors++], at[i], 12);
}

static int some(const Tree *t, double share, double most) {
    return (int)mind(most, maxd(4, roundi(t->npad * share)));
}
static void build(Tree *t, double age, TreegenResult *out) {
    Arena *mem = t->mem;
    tg_grow(t, age);
    if (t->bad) return;
    tg_prepare_wood(t);
    Out level[4], shadow[3];
    for (int i = 0; i < 4; i++) level[i] = (Out){.mem = mem};
    for (int i = 0; i < 3; i++) shadow[i] = (Out){.mem = mem};
    // Wood comes first, the cards share what is left of 19,000 triangles.
    tg_wood(t, 0, &level[0]);
    CardPad *list = tg_cards(t, (19000 - level[0].nf[0] / 3.) / 2);
    ClusterSet set[4];
    const int counts[4] = {some(t, .5, 60), some(t, .4, 36), some(t, .3, 34), some(t, .1, 13)};
    tg_clusters(t, counts, 4, set);
    if (t->bad) return;
    tg_foliage(t, list, 0, &level[0]);
    for (int i = 1; i < 3; i++) {
        tg_wood(t, i, &level[i]);
        tg_foliage(t, list, i, &level[i]);
    }
    tg_wood(t, 3, &level[3]);
    if (t->R->layers && t->R->snow > 0) tg_far_boughs(t, list, 120, &level[3]);
    else tg_domes(t, set[1], 3, &level[3], .95);
    // Drawn into the shadow map only, with its own distance steps.
    static const int of[3] = {0, 2, 3};
    for (int i = 0; i < 3; i++) {
        tg_wood(t, i ? 3 : 2, &shadow[i]);
        tg_puffs(t, set[of[i]], &shadow[i]);
    }
    if (t->bad) return;
    out->age = t->age;
    out->leaf_kind = t->R->leaf_kind;
    leaf_sources(t, &level[0], out);
    out->model = pack(level, 4, &out->model_size);
    out->shadow = pack(shadow, 3, &out->shadow_size);
}

bool treegen_make(TreegenKind kind, uint32_t seed, TreegenResult *out) {
    *out = (TreegenResult){0};
    const Recipe *R = &tg_recipes[kind];
    Arena mem = {0};
    if (!setjmp(mem.failed)) {
        Tree *t = tg_alloc(&mem, sizeof *t);
        // Two species with the same seed must not share their random numbers.
        *t = (Tree){.mem = &mem, .R = R, .seed = (seed * 0x9e3779b1u) ^ (R->id * 0x85ebca77u)};
        build(t, -1, out);
    }
    release(&mem);
    if (!out->model || !out->shadow) treegen_free(out);
    return out->model != NULL;
}
void treegen_free(TreegenResult *r) {
    free(r->model);
    free(r->shadow);
    *r = (TreegenResult){0};
}
