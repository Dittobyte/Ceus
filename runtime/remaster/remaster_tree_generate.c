// Per-field placement from resolved resources. No game addresses or save writes.
#include "remaster_tree_density.h"
#include <math.h>
#include <pthread.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { N = 1024, H = N + 1, PIX = N * N, SLOTS = 8192, BATCHES = 1024 };
#define K (1024.f / 1025.f)
#define RES "bin/archive/field/resident_release.gfpak"
#define PL "bin/field/param/placement/"
#define MODELS "bin/field/model/pack/"
typedef struct {
    float x, y, z;
} V;
typedef struct {
    V p;
    int member;
    int tile;
} Site;
typedef struct {
    int tile, extra;
    unsigned n;
    float radius;
} Batch;
typedef struct {
    int index;
    float matrix[16];
} Addition;
typedef struct State State;
typedef struct {
    State *s;
    const uint8_t *b;
    size_t n, root;
} File;
struct State {
    jmp_buf fail;
    const RemasterTreeFiles *files;
    RemasterTreeField *field;
    int area, depth;
    const uint8_t *held[12];
    char terrain[96], model[96], base[96];
    Batch batches[BATCHES];
    int roots;
    int head[128 * 128], used;
    struct {
        float x, z, r;
        int link;
    } obstacle[2 * SLOTS];
    Site original[SLOTS];
    Addition next[SLOTS];
    uint32_t seed;
    uint8_t blocked[PIX], land[PIX], aux[PIX], trail[PIX];
    uint16_t cover[PIX], path[PIX], grass_only[PIX], short_density[PIX];
    uint8_t short_grass[PIX], hiding[PIX], protected_ground[PIX];
};
static void check(State *s, bool ok, int line) {
    if (!ok) {
#ifdef TREE_DIAGNOSTIC
        fprintf(stderr, "tree generator failed at line %d\n", line);
#else
        (void)line;
#endif
        longjmp(s->fail, 1);
    }
}
#define REQUIRE(s, x) check(s, (x), __LINE__)
static const uint8_t *span(File f, size_t p, size_t length) {
    REQUIRE(f.s, p <= f.n && length <= f.n - p);
    return f.b + p;
}
static uint32_t rd(File f, size_t p) {
    uint32_t a;
    memcpy(&a, span(f, p, 4), 4);
    return a;
}
static uint16_t half(File f, size_t p) {
    uint16_t a;
    memcpy(&a, span(f, p, 2), 2);
    return a;
}
static float fl(File f, size_t p) {
    float a;
    memcpy(&a, span(f, p, 4), 4);
    REQUIRE(f.s, isfinite(a) && fabsf(a) < 1e6f);
    return a;
}
static size_t ref(File f, size_t p) {
    size_t v = rd(f, p);
    REQUIRE(f.s, v && v <= f.n - p);
    return p + v;
}
static size_t field(File f, size_t t, unsigned j) {
    if (!t)
        return 0;
    int64_t v = (int64_t)t - (int32_t)rd(f, t);
    REQUIRE(f.s, v >= 0 && (size_t)v < f.n);
    if (4 + 2 * j >= half(f, v))
        return 0;
    unsigned a = half(f, v + 4 + 2 * j);
    return a ? t + a : 0;
}
static size_t obj(File f, size_t t, int j) {
    size_t p = field(f, t, j);
    return p ? ref(f, p) : 0;
}
static float val(File f, size_t t, int j) {
    size_t p = field(f, t, j);
    return p ? fl(f, p) : 0;
}
static unsigned num(File f, size_t t, int j) {
    size_t p = field(f, t, j);
    return p ? rd(f, p) : 0;
}
static uint64_t key(File f, size_t t, int j) {
    size_t p = field(f, t, j);
    uint64_t q = 0;
    if (p)
        memcpy(&q, span(f, p, 8), 8);
    return q;
}
static V vec(File f, size_t t) { return (V){val(f, t, 0), val(f, t, 1), val(f, t, 2)}; }
static V xyz(File f, size_t p) { return (V){fl(f, p), fl(f, p + 4), fl(f, p + 8)}; }
static size_t count(File f, size_t a) {
    if (!a)
        return 0;
    size_t n = rd(f, a);
    span(f, a + 4, n * 4);
    return n;
}
static size_t at(File f, size_t a, size_t i) {
    REQUIRE(f.s, i < count(f, a));
    return ref(f, a + 4 + 4 * i);
}
static size_t first(File f, size_t t, int j) { return at(f, obj(f, t, j), 0); }
static const char *str(File f, size_t p) {
    if (!p)
        return "";
    size_t n = rd(f, p);
    const char *b = (const char *)span(f, p + 4, n + 1);
    REQUIRE(f.s, !b[n] && !memchr(b, 0, n));
    return b;
}
static const char *name(File f, size_t t, int j) { return str(f, obj(f, t, j)); }
static File open_data(State *s, const char *pack, const char *path, bool flat) {
    File f = {.s = s};
    REQUIRE(s, s->depth < 12 && s->files->read(s->files->ctx, pack, path, &f.b, &f.n));
    s->held[s->depth++] = f.b;
    REQUIRE(s, f.b && f.n >= 8 && f.n < UINT32_MAX);
    if (flat)
        f.root = ref(f, 0);
    return f;
}
static void pop(State *s) { s->files->release(s->files->ctx, s->held[--s->depth]); }
static void join(State *s, char dst[256], const char *base, const char *file) {
    REQUIRE(s, *file && !strstr(file, "..") && !strchr(file, '\\') && strlen(base) + strlen(file) < 256);
    strcpy(dst, base);
    strcat(dst, file);
}
static File terrain(State *s, const char *tail) {
    char path[256];
    join(s, path, s->base, tail);
    return open_data(s, s->terrain, path, true);
}
static uint64_t hash(const char *b) {
    uint64_t h = UINT64_C(0xcbf29ce484222645);
    while (*b)
        h = (h ^ (uint8_t)*b++) * UINT64_C(1099511628211);
    return h;
}
static int tile(V p) { return (int)(p.x * (16.f / 1025.f)) + 16 * (int)((1025.f - p.z) * (16.f / 1025.f)); }
static bool standing(const char *model) {
    const char *skip[] = {"plants_area02_tree03", "plants_area02_tree04", "plants_area02_tree07",
                          "plants_area03_tree05", "plants_area03_tree06"};
    for (size_t i = 0; i < 5; i++)
        if (!strcmp(model, skip[i]))
            return false;
    return true;
}
static char *copy_string(State *s, const char *src, size_t n) {
    char *d = malloc(n + 1);
    REQUIRE(s, d != NULL);
    memcpy(d, src, n);
    d[n] = 0;
    return d;
}
static void instances(State *s, File d) {
    RemasterTreeField *out = s->field;
    File c = open_data(s, NULL, "bin/field/terrain/tree_collision_info.bin", true);
    size_t shapes = obj(c, c.root, 0), models = obj(d, d.root, 4);
    REQUIRE(s, count(d, models) == num(d, d.root, 3));
    for (size_t j = 0; j < count(d, models); j++) {
        size_t row = at(d, models, j), names = obj(d, row, 1);
        const char *model = name(d, row, 0);
        size_t len = strlen(model);
        REQUIRE(s, len > 6 && len < 70 && !strcmp(model + len - 6, ".trmdl"));
        float radius = 0;
        bool tree = false;
        for (size_t k = 0; k < count(c, shapes); k++)
            if (key(c, at(c, shapes, k), 0) == hash(model)) {
                tree = true;
                radius = val(c, at(c, shapes, k), 2);
                REQUIRE(s, radius > 0 && radius <= .5f);
            }
        REQUIRE(s, tree == (strstr(model, "tree") != NULL));
        for (size_t k = 0; k < count(d, names); k++) {
            const char *file = str(d, at(d, names, k));
            char path[256];
            join(s, path, s->base, file);
            File f = open_data(s, s->terrain, path, true);
            unsigned n = rd(f, 32);
            REQUIRE(s, n && n <= CVM_MAX_WORLD && f.n == 84 + 64 * n && f.root == 20 &&
                           rd(f, 24) == 36 + 64 * n && rd(f, 56) == 64 * n && field(f, 20, 2) == 32 &&
                           obj(f, obj(f, 20, 4), 0) == 56 && num(f, 20, 1) == 1 && !field(f, 20, 3) &&
                           !strcmp(name(f, 20, 0), "SrtInstanceBuffer"));
            int index = -1;
            if (tree) {
                REQUIRE(s, out->count < BATCHES);
                index = (int)out->count++;
                RemasterTreeMember *m = out->members + index;
                m->path = copy_string(s, path, strlen(path));
                m->model = copy_string(s, model, len - 6);
                m->size = f.n;
                m->data = malloc(f.n);
                REQUIRE(s, m->data != NULL);
                memcpy((void *)m->data, f.b, f.n);
                out->original += n;
                s->batches[index] = (Batch){.tile = tile(xyz(f, 108)), .n = n, .radius = radius};
                if (!standing(m->model))
                    index = -1;
            }
            for (unsigned i = 0; i < n; i++) {
                float a[16];
                memcpy(a, f.b + 60 + i * 64, 64);
                for (int b = 0; b < 16; b++)
                    REQUIRE(s, isfinite(a[b]));
                V p = {a[12], a[13], a[14]};
                REQUIRE(s, s->roots < SLOTS && p.x >= 0 && p.x < 1025 && p.z > 0 && p.z <= 1025 && !a[1] &&
                               !a[3] && !a[4] && !a[6] && !a[7] && !a[9] && !a[11] && a[15] == 1);
                REQUIRE(s, index < 0 || tile(p) == s->batches[index].tile);
                float w = hypotf(a[0], a[2]);
                float span = tree ? radius * fmaxf(1.f, w) : .5f;
                int cell = (int)(p.z * (128.f / 1025.f)) * 128 + (int)(p.x * (128.f / 1025.f));
                REQUIRE(s, cell >= 0 && cell < 128 * 128 && span <= 2.f);
                int u = ++s->used;
                s->obstacle[u].x = p.x;
                s->obstacle[u].z = p.z;
                s->obstacle[u].r = span;
                s->obstacle[u].link = s->head[cell];
                s->head[cell] = u;
                s->original[s->roots++] = (Site){p, index, tile(p)};
            }
            pop(s);
        }
    }
    pop(s);
    REQUIRE(s, out->original > 0);
}

// Raster in world order. Include partially covered cells around clearance discs.
static int clamp(int n) { return n < 0 ? 0 : n >= N ? N - 1 : n; }
static void rect(uint8_t *m, int x, int z, int u, int v) {
    x = clamp(x);
    u = clamp(u);
    z = clamp(z);
    v = clamp(v);
    for (; z <= v; z++)
        memset(m + z * N + x, 1, u - x + 1);
}
static void disk(uint8_t *m, V p, float radius) {
    float x = p.x * K, z = p.z * K, r = radius * K + 1.5f;
    for (int j = clamp((int)(z - r)); j <= clamp((int)(z + r)); j++) {
        float d = j + .5f - z, w = r * r - d * d;
        if (w < 0)
            continue;
        w = sqrtf(w);
        rect(m, (int)(x - w), j, (int)(x + w), j);
    }
}
static void line(uint8_t *m, V a, V b, float radius) {
    int n = 1 + (int)fmaxf(fabsf(a.x - b.x), fabsf(a.z - b.z));
    for (int i = 0; i <= n; i++) {
        float t = (float)i / n;
        disk(m, (V){a.x + t * (b.x - a.x), 0, a.z + t * (b.z - a.z)}, radius);
    }
}
static void expand(uint8_t *dst, const uint8_t *src, int r) {
    for (int z = 0; z < N; z++) {
        for (int x = 0; x < N; x++) {
            if (!src[z * N + x])
                continue;
            int start = x;
            while (x + 1 < N && src[z * N + x + 1])
                x++;
            rect(dst, start - r, z - r, x + r, z + r);
        }
    }
}
// Keep the detail mask separate from tree placement and falling leaves.
// Publish only complete maps. The renderer can reuse a copy until a reload.
static pthread_mutex_t grass_lock = PTHREAD_MUTEX_INITIALIZER;
static uint8_t grass_cells[6][3 * PIX / 8];
static float grass_extent[6];
static uint64_t grass_version[6], grass_serial;
static uint8_t lawn_cells[6][PIX];
static float lawn_extent[6];
static uint64_t lawn_version[6], lawn_serial;
static uint8_t leaf_carpet_cells[6][REMASTER_LEAF_CARPET_PIX];
static uint64_t leaf_carpet_version[6], leaf_carpet_serial;

uint64_t remaster_tree_lawn(int area, uint64_t previous, uint8_t *density, float *extent) {
    int slot = area == 6 ? 0 : (area >= 1 && area <= 5 ? area : -1);
    if (slot < 0 || !density)
        return 0;
    pthread_mutex_lock(&grass_lock);
    uint64_t version = lawn_version[slot];
    if (extent)
        *extent = lawn_extent[slot];
    if (version && version != previous)
        memcpy(density, lawn_cells[slot], PIX);
    pthread_mutex_unlock(&grass_lock);
    return version;
}

uint64_t remaster_tree_leaf_carpet(int area, uint64_t previous, uint8_t *out_512x512) {
    int slot = (area == 0 || area == 6) ? 0 : (area >= 1 && area <= 5 ? area : -1);
    if (slot < 0 || !out_512x512)
        return 0;
    pthread_mutex_lock(&grass_lock);
    uint64_t version = leaf_carpet_version[slot];
    if (version && version != previous)
        memcpy(out_512x512, leaf_carpet_cells[slot], REMASTER_LEAF_CARPET_PIX);
    pthread_mutex_unlock(&grass_lock);
    return version;
}

uint64_t remaster_tree_grass(int area, uint64_t previous, uint8_t *bits, float *extent) {
    if (area < 1 || area > 6 || !bits)
        return 0;
    int slot = area == 6 ? 0 : area;
    pthread_mutex_lock(&grass_lock);
    uint64_t version = grass_version[slot];
    *extent = grass_extent[slot];
    if (version && version != previous)
        memcpy(bits, grass_cells[slot], sizeof grass_cells[slot]);
    pthread_mutex_unlock(&grass_lock);
    return version;
}

// Canopy-litter radius (m) and litter density weight by standing tree model.
// Strongest under deciduous/autumn/birch/rowan/oak/round crowns, lighter pine-needle
// scatter under conifers, zero under bare trunks, poles, stumps and fallen logs.
static bool leaf_carpet_tree_profile(const char *model, int area, float *out_radius, float *out_weight) {
    if (!model || !*model || !standing(model))
        return false;
    if (!strcmp(model, "plants_area02_tree05") || !strcmp(model, "plants_area02_tree10") ||
        !strcmp(model, "plants_area02_tree11") || !strcmp(model, "plants_area03_tree02") ||
        !strcmp(model, "plants_area03_tree03") || !strcmp(model, "plants_area05_tree04"))
        return false;
    if (!strcmp(model, "plants_area02_tree02")) {
        *out_radius = 7.0f; *out_weight = 1.00f; return true; // Mirelands rowan
    }
    if (!strcmp(model, "plants_area02_tree01")) {
        *out_radius = 7.4f; *out_weight = 0.98f; return true; // Mirelands autumn round
    }
    if (!strcmp(model, "plants_area02_tree09")) {
        *out_radius = 6.0f; *out_weight = 0.92f; return true; // Mirelands golden spire
    }
    if (!strcmp(model, "plants_area02_tree06")) {
        *out_radius = 6.2f; *out_weight = 0.90f; return true; // Mirelands autumn slim
    }
    if (!strcmp(model, "plants_tree02") || !strcmp(model, "plants_tree03")) {
        *out_radius = 6.6f; *out_weight = 0.96f; return true; // Birch
    }
    if (!strcmp(model, "plants_area01_tree01") || !strcmp(model, "plants_tree04") ||
        !strcmp(model, "plants_tree05")) {
        *out_radius = 7.6f; *out_weight = 0.92f; return true; // Oak
    }
    if (!strcmp(model, "plants_area01_tree02")) {
        *out_radius = 7.0f; *out_weight = 0.90f; return true; // Fieldlands round
    }
    if (!strcmp(model, "plants_tree01") || !strcmp(model, "plants_area04_tree01") ||
        !strcmp(model, "plants_area04_tree02")) {
        *out_radius = 5.4f; *out_weight = 0.48f; return true; // Conifer pine needles
    }
    if (!strcmp(model, "plants_area05_tree01") || !strcmp(model, "plants_area05_tree03")) {
        *out_radius = 4.8f; *out_weight = 0.34f; return true; // Snowfir / snowcrown needles
    }
    *out_radius = 6.2f;
    *out_weight = area == 5 ? 0.36f : 0.78f;
    return true;
}

static uint32_t leaf_carpet_hash(uint32_t x) {
    x = (x ^ (x >> 16)) * 0x7feb352du;
    x = (x ^ (x >> 15)) * 0x846ca68bu;
    return x ^ (x >> 16);
}

static void leaf_carpet_splat(float *accum, float tx, float tz, float radius, float weight) {
    if (!(tx >= 0.f && tx <= 1025.f && tz >= 0.f && tz <= 1025.f) || radius <= 0.5f || weight <= 0.01f)
        return;
    const int SIDE = REMASTER_LEAF_CARPET_SIDE;
    const float cell_m = 1025.f / (float)SIDE;
    uint32_t h0 = leaf_carpet_hash(((uint32_t)(tx * 16.f) * 73856093u) ^ ((uint32_t)(tz * 16.f) * 19349663u));
    uint32_t h1 = leaf_carpet_hash(h0 + 0x9e3779b9u);
    float ang0 = (float)(h0 & 0xffffu) * (6.2831853f / 65536.f);
    float phase3 = (float)((h0 >> 16) & 0xffffu) * (6.2831853f / 65536.f);
    float aspect = 0.86f + 0.30f * ((float)(h1 & 0xffffu) * (1.f / 65536.f));
    float ca = cosf(ang0), sa = sinf(ang0);
    float inv_a = 1.f / aspect, inv_b = aspect;

    float max_r = radius * 1.42f * fmaxf(aspect, inv_a);
    int x0 = (int)floorf((tx - max_r) / cell_m);
    int x1 = (int)ceilf((tx + max_r) / cell_m);
    int z0 = (int)floorf((tz - max_r) / cell_m);
    int z1 = (int)ceilf((tz + max_r) / cell_m);
    if (x0 < 0) x0 = 0;
    if (x1 >= SIDE) x1 = SIDE - 1;
    if (z0 < 0) z0 = 0;
    if (z1 >= SIDE) z1 = SIDE - 1;

    for (int iz = z0; iz <= z1; ++iz) {
        float dz = ((float)iz + 0.5f) * cell_m - tz;
        float *row = accum + iz * SIDE;
        for (int ix = x0; ix <= x1; ++ix) {
            float dx = ((float)ix + 0.5f) * cell_m - tx;
            float rx = (dx * ca + dz * sa) * inv_a;
            float rz = (-dx * sa + dz * ca) * inv_b;
            float d2 = rx * rx + rz * rz;
            float d = sqrtf(d2);
            // Gentle 2- and 3-lobe angular irregularity so overlapping canopies form organic drifts.
            float lobe = 1.0f;
            if (d > 1e-3f) {
                float inv_d = 1.f / d;
                float cx = rx * inv_d, cz = rz * inv_d;
                float c2 = cx * cx - cz * cz;
                float s2 = 2.f * cx * cz;
                float c3 = cx * (4.f * cx * cx - 3.f);
                lobe = 1.0f + 0.12f * (c2 * cosf(phase3) + s2 * sinf(phase3)) + 0.07f * c3;
            }
            float u = d / (radius * lobe);
            if (u >= 1.38f)
                continue;
            float g = weight * expf(-2.35f * u * u);
            if (u > 1.02f) {
                float t = (u - 1.02f) / 0.36f;
                g *= 1.f - t * t * (3.f - 2.f * t);
            }
            if (g > 0.002f)
                row[ix] = 1.f - (1.f - row[ix]) * (1.f - g);
        }
    }
}

static void publish_leaf_carpet(int area, State *s) {
    if (area < 0 || area > 5)
        return;
    uint8_t *baked = NULL;
    if (s && s->field && s->field->heights && s->field->reject) {
        float *accum = calloc(REMASTER_LEAF_CARPET_PIX, sizeof(float));
        baked = calloc(REMASTER_LEAF_CARPET_PIX, 1);
        if (accum && baked) {
            const RemasterTreeField *f = s->field;
            // Splat all standing trees: original + procedurally added + opening placements.
            for (size_t m = 0; m < f->count; ++m) {
                const RemasterTreeMember *mem = f->members + m;
                float base_r = 0.f, weight = 0.f;
                if (!mem->data || mem->size < 148 ||
                    !leaf_carpet_tree_profile(mem->model, s->area, &base_r, &weight))
                    continue;
                uint32_t n = 0;
                memcpy(&n, (const uint8_t *)mem->data + 32, 4);
                if (84 + (size_t)n * 64 > mem->size)
                    continue;
                for (uint32_t i = 0; i < n; ++i) {
                    float a[16];
                    memcpy(a, (const uint8_t *)mem->data + 60 + (size_t)i * 64, 64);
                    float w = fminf(1.55f, fmaxf(0.70f, hypotf(a[0], a[2])));
                    leaf_carpet_splat(accum, a[12], a[14], base_r * w, weight);
                }
            }
            // Splat special / king / shaking / event trees.
            for (size_t k = 0; k < f->specials; ++k) {
                bool king = f->special[k][3] > 0.5f;
                float radius = king ? 14.5f : 6.4f;
                float weight = king ? 0.95f : (s->area == 5 ? 0.40f : 0.84f);
                leaf_carpet_splat(accum, f->special[k][0], f->special[k][2], radius, weight);
            }
            // Mask strictly over water, steep slopes, holes, and active roads/paths (path >= 110).
            const float *h = f->heights;
            const int SIDE = REMASTER_LEAF_CARPET_SIDE;
            for (int cz = 0; cz < SIDE; ++cz) {
                for (int cx = 0; cx < SIDE; ++cx) {
                    float raw = accum[cz * SIDE + cx];
                    if (raw <= 0.004f)
                        continue;
                    bool hard_masked = false;
                    float mask_sum = 0.f;
                    for (int oz = 0; oz < 2 && !hard_masked; ++oz) {
                        int tz = cz * 2 + oz;
                        for (int ox = 0; ox < 2; ++ox) {
                            int tx = cx * 2 + ox;
                            int j = tz * N + tx;
                            if (f->reject[j] || s->path[j] >= 110) {
                                hard_masked = true;
                                break;
                            }
                            const float *a = h + tz * H + tx;
                            float dx = tx ? (a[1] - a[-1]) * 0.5f : (a[1] - a[0]);
                            float dz = tz ? (a[H] - a[-H]) * 0.5f : (a[H] - a[0]);
                            float grade = dx * dx + dz * dz;
                            if (grade > 0.62f * 0.62f) {
                                hard_masked = true;
                                break;
                            }
                            float p_keep = 1.f - fminf(1.f, fmaxf(0.f, ((float)s->path[j] - 65.f) / 45.f));
                            float s_keep = 1.f - fminf(1.f, fmaxf(0.f, (grade - 0.38f * 0.38f) /
                                                                       (0.62f * 0.62f - 0.38f * 0.38f)));
                            mask_sum += p_keep * s_keep;
                        }
                    }
                    if (hard_masked)
                        continue;
                    float v = 255.f * raw * (0.25f * mask_sum);
                    if (v >= 1.f)
                        baked[cz * SIDE + cx] = (uint8_t)(v >= 255.f ? 255 : (int)(v + 0.5f));
                }
            }
        }
        free(accum);
    }
    pthread_mutex_lock(&grass_lock);
    if (baked) {
        memcpy(leaf_carpet_cells[area], baked, REMASTER_LEAF_CARPET_PIX);
        leaf_carpet_version[area] = ++leaf_carpet_serial;
    } else {
        memset(leaf_carpet_cells[area], 0, REMASTER_LEAF_CARPET_PIX);
        leaf_carpet_version[area] = 0;
    }
    pthread_mutex_unlock(&grass_lock);
    free(baked);
}

static void publish_lawn(int area, State *s) {
    if (area < 0 || area > 5)
        return;
    pthread_mutex_lock(&grass_lock);
    uint8_t *dst = lawn_cells[area];
    memset(dst, 0, PIX);
    lawn_extent[area] = 1.f;
    if (s) {
        float height = 0.f;
        for (int i = 0; i < H * H; ++i)
            if (fabsf(s->field->heights[i]) > height) height = fabsf(s->field->heights[i]);
        lawn_extent[area] = height + 1.f;
        for (int i = 0; i < PIX; ++i) {
            if (s->protected_ground[i] || s->field->reject[i] || s->hiding[i] ||
                s->grass_only[i] < 55 || s->path[i] >= 120)
                continue;
            float g = fminf(1.f, fmaxf(0.f, ((float)s->grass_only[i] - 55.f) / 160.f));
            float p = 1.f - fminf(1.f, fmaxf(0.f, ((float)s->path[i] - 40.f) / 80.f));
            float shortfall = 1.f - fminf(1.f, (float)s->short_density[i] / 120.f);
            float v = 255.f * g * p * shortfall;
            if (v >= 1.f)
                dst[i] = (uint8_t)(v >= 255.f ? 255 : (int)(v + 0.5f));
        }
    }
    lawn_version[area] = s ? ++lawn_serial : 0;
    pthread_mutex_unlock(&grass_lock);
}

static void publish_grass(int area, State *s) {
    if (area < 0 || area > 5)
        return;
    pthread_mutex_lock(&grass_lock);
    uint8_t *bits = grass_cells[area];
    memset(bits, 0, sizeof grass_cells[area]);
    grass_extent[area] = 1.f;
    if (s) {
        float height = 0;
        for (int i=0; i<H*H; ++i)
            if (fabsf(s->field->heights[i]) > height) height = fabsf(s->field->heights[i]);
        grass_extent[area] = height + 1.f;
    }
    if (s) {
        for (int i = 0; i < PIX; ++i) {
            // Separate gameplay exclusions from the expanded prop reject map.
            // A shrub may brush a rock, but never a path, camp, water or hiding grass.
            if (!s->protected_ground[i] && !s->hiding[i] && !s->aux[i] && s->path[i] < 100)
                bits[2 * (PIX / 8) + i / 8] |= 1u << (i % 8);
            if (s->protected_ground[i] || s->field->reject[i] || s->cover[i] < 95 || s->path[i] >= 100)
                continue;
            if (s->hiding[i])
                bits[PIX / 8 + i / 8] |= 1u << (i % 8);
            else if (s->short_grass[i] || area == 0 || area >= 4)
                bits[i / 8] |= 1u << (i % 8);
        }
    }
    grass_version[area] = s ? ++grass_serial : 0;
    pthread_mutex_unlock(&grass_lock);
}

// Confirmed short-grass detail layers. Other detail includes resources,
// hiding grass, flowers and shrubs, even on grass-colored terrain.
static bool short_grass_layer(int area, const char *type) {
    static const char *const layers[][6] = {
        {"plants_grass01_01_alb.trmdl", "plants_grass02_01_alb.trmdl", "plants_area01_grass01_01_alb.trmdl",
         "plants_area01_grass02_01_alb.trmdl", "plants_area01_grass03_01_alb.trmdl"},
        {"plants_area02_detail01_alb.trmdl", "plants_area02_detail06_alb.trmdl"},
        {"plants_area03_detail01_alb.trmdl", "plants_area03_detail04_alb.trmdl",
         "plants_area03_detail05_alb.trmdl"}};
    if (area < 1 || area > 3)
        return false;
    const char *const *list = layers[area - 1];
    for (int i = 0; list[i]; ++i)
        if (!strcmp(list[i], type))
            return true;
    return false;
}

static void ground(State *s, File d) {
    char file[64];
    snprintf(file, sizeof file, "area%02d_0_0.trhf", s->area);
    File f = terrain(s, file);
    float *h = s->field->heights;
    size_t p = obj(f, f.root, 5);
    REQUIRE(s, p && rd(f, p) == H * H);
    float scale = val(f, obj(f, f.root, 1), 1);
    REQUIRE(s, scale > 0);
    for (int i = 0; i < H * H; i++) {
        h[i] = fl(f, p + 4 + i * 4) * scale;
        REQUIRE(s, fabsf(h[i]) < 10000);
    }
    size_t layers = obj(f, f.root, 8);
    REQUIRE(s, count(f, layers) > 0 && count(f, layers) <= 64);
    for (size_t i = 0; i < count(f, layers); i++) {
        size_t t = at(f, layers, i);
        const char *kind = name(f, t, 0);
        bool is_grass_tex = strstr(kind, "grass") != NULL || strstr(kind, "glass") != NULL;
        uint16_t *map = NULL;
        if (strstr(kind, "road") || strstr(kind, "path") || strstr(kind, "gravel") ||
            strstr(kind, "soil") || strstr(kind, "sand") || strstr(kind, "beach") ||
            strstr(kind, "mud") || strstr(kind, "ice"))
            map = s->path;
        else if (strstr(kind, "grass") || strstr(kind, "leaves") || strstr(kind, "snow"))
            map = s->cover;
        if (!map && !is_grass_tex)
            continue;
        p = obj(f, t, 1);
        REQUIRE(s, p && rd(f, p) == PIX);
        const uint8_t *b = span(f, p + 4, PIX);
        for (int j = 0; j < PIX; j++) {
            uint8_t val = b[j ^ ((N - 1) * N)];
            if (map)
                map[j] += val;
            if (is_grass_tex)
                s->grass_only[j] += val;
        }
    }
    p = obj(f, obj(f, f.root, 9), 0);
    REQUIRE(s, p && rd(f, p) == PIX);
    const uint8_t *holes = span(f, p + 4, PIX);
    for (int j = 0; j < PIX; j++) {
        int x = j % N, z = j / N;
        float *a = h + z * H + x;
        float dx = x ? (a[1] - a[-1]) * .5f : a[1] - a[0];
        float dz = z ? (a[H] - a[-H]) * .5f : a[H] - a[0];
        float grade = dx * dx + dz * dz;
        s->aux[j] = holes[j] || holes[j ^ ((N - 1) * N)] || grade > .72f * .72f;
        s->blocked[j] =
            x < 8 || z < 8 || x >= N - 8 || z >= N - 8 || s->cover[j] < 95 || grade > .45f * .45f;
        s->trail[j] = s->path[j] >= 132;
    }
    expand(s->field->reject, s->aux, 1);
    expand(s->blocked, s->aux, 2);
    expand(s->blocked, s->trail, 1);
    pop(s);
    if (!s->area)
        return;
    memset(s->aux, 0, PIX);
    size_t names = obj(d, d.root, 6), images = obj(d, d.root, 8);
    REQUIRE(s, count(d, images) * 4 >= count(d, names));
    for (size_t j = 0; j < count(d, images); j++) {
        File image = terrain(s, str(d, at(d, images, j)));
        size_t v = obj(image, image.root, 1);
        REQUIRE(s, v && rd(image, v) == 16 * PIX);
        const uint8_t *b = span(image, v + 4, 16 * PIX);
        for (size_t k = 0; k < 4 && j * 4 + k < count(d, names); k++) {
            size_t id = j * 4 + k;
            const char *type = name(d, at(d, names, id), 0);
            bool low = short_grass_layer(s->area, type);
            if (!low && !strstr(type, "gimmick") && !(s->area == 5 && id >= 2 && id <= 4))
                continue;
            for (int z = 0; z < N; z++)
                for (int x = 0; x < N; x++) {
                    const uint8_t *q = b + z * N * 16 + x * 8 + k;
                    unsigned sum = (unsigned)q[0] + q[4] + q[N * 8] + q[N * 8 + 4];
                    if (sum) {
                        (low ? s->short_grass : s->aux)[z * N + x] = 1;
                        if (low) {
                            unsigned dval = (sum + 2u) / 4u;
                            if (dval > s->short_density[z * N + x])
                                s->short_density[z * N + x] = (uint16_t)dval;
                        }
                    }
                }
        }
        pop(s);
    }
    expand(s->blocked, s->aux, 0);
    expand(s->hiding, s->aux, 1);
}

static float cross(V a, V b, float x, float z) { return (b.x - a.x) * (z - a.z) - (b.z - a.z) * (x - a.x); }
static void triangle(State *s, V a, V b, V c, bool water, bool visible_surface) {
    float level = fmaxf(a.y, fmaxf(b.y, c.y));
    int left = clamp((int)(K * fminf(a.x, fminf(b.x, c.x)))),
        right = clamp((int)(K * fmaxf(a.x, fmaxf(b.x, c.x))));
    int top = clamp((int)(K * fminf(a.z, fminf(b.z, c.z)))),
        bottom = clamp((int)(K * fmaxf(a.z, fmaxf(b.z, c.z))));
    for (int z = top; z <= bottom; z++)
        for (int x = left; x <= right; x++) {
            float u = (x + .5f) / K, v = (z + .5f) / K;
            float d = cross(a, b, u, v), e = cross(b, c, u, v), f = cross(c, a, u, v);
            if ((d < 0 || e < 0 || f < 0) && (d > 0 || e > 0 || f > 0))
                continue;
            float h = s->field->heights[z * H + x];
            if (water) {
                if (!visible_surface || level > h - .75f)
                    s->aux[z * N + x] = 1;
            } else if (fabsf(h - level) < 5)
                s->land[z * N + x] = 1;
        }
}
static size_t stack_array(File f, size_t table, int index, int stride, unsigned *n) {
    size_t item = table + 12 * index;
    size_t p = 32ull + rd(f, item + 4);
    *n = rd(f, item + 8);
    span(f, p, (size_t)*n * stride);
    return p;
}
// Minimum free width accounts for a 2 m walking radius and .15 m margin on both sides.
#define LANE 4.30f
static void border(State *s, V a, V b) {
    float dx = b.x - a.x, dz = b.z - a.z, d2 = dx * dx + dz * dz;
    float cutoff = LANE + .54f + .71f;
    int x0 = clamp((int)((fminf(a.x, b.x) - cutoff) * K)),
        x1 = clamp((int)((fmaxf(a.x, b.x) + cutoff) * K));
    int z0 = clamp((int)((fminf(a.z, b.z) - cutoff) * K)),
        z1 = clamp((int)((fmaxf(a.z, b.z) + cutoff) * K));
    for (int z = z0; z <= z1; z++)
        for (int x = x0; x <= x1; x++) {
            float u = (x + .5f) / K - a.x, v = (z + .5f) / K - a.z;
            float q = d2 > 0 ? fmaxf(0, fminf(1, (u * dx + v * dz) / d2)) : 0;
            u -= q * dx;
            v -= q * dz;
            if (u * u + v * v <= cutoff * cutoff)
                s->blocked[z * N + x] = 1;
        }
}
static void navigation(State *s) {
    char path[128];
    snprintf(path, sizeof path, "bin/field/terrain/ha_area%02d/navmesh/navmesh.trnm", s->area);
    File f = open_data(s, s->terrain, path, false);
    REQUIRE(s, !memcmp(f.b + 4, "TAG0", 4));
    size_t tab = f.n;
    while (tab >= 8 && memcmp(f.b + tab - 4, "ITEM", 4))
        tab--;
    REQUIRE(s, tab >= 8);
    memset(s->aux, 0, PIX);
    for (int layer = 0; layer < 2; layer++) {
        unsigned nf, ne, nv, na;
        int base = 11 + 9 * layer;
        size_t faces = stack_array(f, tab, base, 16, &nf), edges = stack_array(f, tab, base + 1, 20, &ne),
               verts = stack_array(f, tab, base + 2, 16, &nv),
               attrs = stack_array(f, tab, base + 3, 4, &na);
        REQUIRE(s, nf && nv && ne && na);
        for (unsigned i = 0; i < na; i++)
            REQUIRE(s, rd(f, attrs + 4 * i) == (unsigned)(3 * layer));
        unsigned next = 0;
        for (unsigned j = 0; j < nf; j++) {
            size_t face = faces + 16 * j;
            unsigned n = half(f, face + 8);
            REQUIRE(s, rd(f, face) == next && n >= 3 && n <= ne - next);
            V origin = {0};
            for (unsigned k = 0; k < n; k++) {
                size_t edge = edges + 20 * (next + k);
                unsigned a = rd(f, edge), b = rd(f, edge + 4), twin = rd(f, edge + 8);
                REQUIRE(
                    s, a < nv && b < nv && b == rd(f, edges + 20 * (next + (k + 1) % n)) &&
                           (twin == UINT32_MAX || (twin < ne && rd(f, edges + 20 * twin + 8) == next + k)));
                V u = xyz(f, verts + 16 * a), v = xyz(f, verts + 16 * b);
                if (!k)
                    origin = u;
                else if (k + 1 < n)
                    triangle(s, origin, u, v, layer, false);
                // Keep a bypass between the new capsule and any existing nav boundary.
                if (!layer && twin == UINT32_MAX)
                    border(s, u, v);
            }
            next += n;
        }
        REQUIRE(s, next == ne);
    }
    pop(s);
}
typedef struct {
    const char *kind;
    int field;
    float pad;
} Rule;
static const Rule rules[] = {{"pos", 2, 9},          {"bg_event", 2, 16},     {"npc", 4, 10},
                             {"npc_pokemon", 4, 10}, {"path", 2, 6},          {"area_wall", 3, 6},
                             {"ai_target", 2, 8},    {"balloon", 2, 8},       {"emitter", 4, 5},
                             {"item", 3, 4},         {"landmark_item", 3, 6}, {"search_item", 2, 5},
                             {"mkrg", 2, 6},         {"unnn", 2, 6},          {"spawner", 2, 5},
                             {"wh_spawner", 2, 5},   {"wormhole", 2, 4},      {"location", 2, 0}};
static bool marker(const char *b) {
    const char *words[] = {"WARP", "CAMP", "RIDE", "KING", "BOSS", "JUMP"};
    for (size_t j = 0; j < sizeof words / sizeof *words; j++) {
        for (const char *p = b; *p; p++) {
            size_t i = 0;
            while (words[j][i] && p[i] && (p[i] & ~32) == words[j][i])
                i++;
            if (!words[j][i])
                return true;
        }
    }
    return false;
}
static void events(State *s) {
    for (size_t k = 0; k < sizeof rules / sizeof *rules; k++) {
        Rule r = rules[k];
        const char *q = r.kind;
        char path[256];
        bool spawn = strstr(q, "spawner") != NULL;
        snprintf(path, sizeof path, PL "ha_area%02d/%s/%s.bin", s->area, q, spawn ? "spawner_data" : q);
        File f = open_data(s, RES, path, true);
        size_t rows = obj(f, f.root, 0);
        for (size_t j = 0; j < count(f, rows); j++) {
            size_t t = at(f, rows, j), list = obj(f, t, r.field);
            V prev = {0};
            for (size_t i = 0; i < count(f, list); i++) {
                size_t tr = at(f, list, i), position = obj(f, tr, 7);
                REQUIRE(s, position);
                V p = vec(f, position);
                float pad = r.pad;
                if (!strcmp(q, "pos") || !strcmp(q, "bg_event")) {
                    float d = 0;
                    for (int m = 4; m < 8; m++) {
                        float a = val(f, t, m);
                        d += a * a;
                    }
                    pad += .5f * sqrtf(d);
                }
                if (spawn)
                    pad = fmaxf(7, val(f, t, 4));
                if (!strcmp(q, "location")) {
                    bool guard = false;
                    for (int m = 2; m < 7; m++)
                        guard |= marker(name(f, tr, m));
                    if (!guard)
                        continue;
                    pad = 22;
                }
                if (!strcmp(q, "area_wall") && (p.x || p.z)) {
                    size_t parts = obj(f, t, 8);
                    float length = 0;
                    for (size_t a = 0; a < count(f, parts); a++)
                        length = fmaxf(length, val(f, at(f, parts, a), 1) * .5f);
                    float yaw = val(f, obj(f, tr, 8), 1) * .01745329252f;
                    float dx = length * cosf(yaw), dz = -length * sinf(yaw);
                    line(s->blocked, (V){p.x - dx, p.y, p.z - dz}, (V){p.x + dx, p.y, p.z + dz}, pad);
                }
                if (i && !strcmp(q, "path"))
                    line(s->blocked, prev, p, pad);
                disk(s->blocked, p, pad);
                if (!strcmp(q, "location"))
                    disk(s->protected_ground, p, pad);
                if (strstr(q, "item") || strstr(q, "npc") || !strcmp(q, "bg_event"))
                    disk(s->protected_ground, p, .65f);
                prev = p;
            }
            if (!strcmp(q, "path")) {
                size_t pts = obj(f, t, 3);
                for (size_t i = 0; i < count(f, pts); i++) {
                    V p = vec(f, obj(f, at(f, pts, i), 1));
                    if (i)
                        line(s->blocked, prev, p, r.pad);
                    prev = p;
                }
            }
            if (!strcmp(q, "wormhole")) {
                size_t pts = obj(f, t, 6);
                for (size_t i = 0; i < count(f, pts); i++)
                    disk(s->blocked, vec(f, at(f, pts, i)), r.pad);
            }
        }
        pop(s);
    }
}
typedef struct {
    V p, scale, sin, cos;
} Transform;
static Transform transform(File f, size_t t) {
    V r = vec(f, obj(f, t, 8));
    float k = .01745329252f;
    REQUIRE(f.s, obj(f, t, 7) && obj(f, t, 9));
    return (Transform){vec(f, obj(f, t, 7)),
                       vec(f, obj(f, t, 9)),
                       {sinf(k * r.x), sinf(k * r.y), sinf(k * r.z)},
                       {cosf(k * r.x), cosf(k * r.y), cosf(k * r.z)}};
}
static V world(Transform t, V v) {
    V c = t.cos, s = t.sin;
    float x = v.x * t.scale.x, y = v.y * t.scale.y, z = v.z * t.scale.z;
    float a = y * c.x - z * s.x, b = y * s.x + z * c.x, d = x * c.y + b * s.y;
    V p = {t.p.x + d * c.z - a * s.z, t.p.y + d * s.z + a * c.z, t.p.z + b * c.y - x * s.y};
    return p;
}
static bool water_name(const char *path) {
    const char *tag = strstr(path, "_water");
    if (!tag)
        tag = strstr(path, "_river");
    if (!tag)
        return false;
    tag += 6;
    if (*tag < '0' || *tag > '9')
        return false;
    while (*tag >= '0' && *tag <= '9')
        tag++;
    return !strcmp(tag, ".trmdl");
}
static void water_mesh(State *s, File m, Transform t) {
    char path[256];
    join(s, path, MODELS, name(m, first(m, m.root, 1), 0));
    File mesh = open_data(s, s->model, path, true);
    join(s, path, MODELS, name(mesh, mesh.root, 2));
    File buf = open_data(s, s->model, path, true);
    size_t shapes = obj(mesh, mesh.root, 1), data = obj(buf, buf.root, 1);
    REQUIRE(s, count(mesh, shapes) == count(buf, data));
    for (size_t j = 0; j < count(mesh, shapes); j++) {
        size_t shape = at(mesh, shapes, j), b = at(buf, data, j);
        size_t layout = first(mesh, shape, 3), pos = first(mesh, layout, 0);
        unsigned stride = num(mesh, first(mesh, layout, 1), 0), width = num(mesh, shape, 2);
        REQUIRE(s, stride >= 12 && num(mesh, pos, 1) == 1 && num(mesh, pos, 3) == 51 &&
                       !num(mesh, pos, 4) && (width == 1 || width == 2));
        width *= 2;
        size_t indices = obj(buf, first(buf, b, 0), 0), raw = obj(buf, first(buf, b, 1), 0);
        unsigned ni = rd(buf, indices), nv = rd(buf, raw);
        span(buf, indices + 4, ni);
        span(buf, raw + 4, nv);
        REQUIRE(s, ni % (width * 3) == 0 && nv % stride == 0);
        for (unsigned i = 0; i < ni; i += width * 3) {
            V tri[3];
            for (int k = 0; k < 3; k++) {
                size_t p = indices + 4 + i + k * width;
                unsigned idx = width == 2 ? half(buf, p) : rd(buf, p);
                REQUIRE(s, idx < nv / stride);
                tri[k] = world(t, xyz(buf, raw + 4 + idx * stride));
            }
            triangle(s, tri[0], tri[1], tri[2], true, true);
        }
    }
    pop(s);
    pop(s);
}
// New placements contain original transforms. Model and collision keys come from
// a passive ground prop already present in this area's resolved placement table.
typedef struct {
    int area, threshold, donor;
    const char *model;
    V position, angle;
    float scale, ground;
} Scenery;
typedef struct {
    int area, tile;
    const char *kind;
    float x, y, z, yaw;
} Opening;
typedef struct {
    int area, min_percent;
    const char *name;
    float x, y, z, turn;
} Low;
#include "remaster_tree_sites.inc"

static float surface(const float *h, float x, float z);
static bool matches_ground(State *s, float x, float y, float z) {
    return x >= 1 && x < 1024 && z >= 1 && z < 1024 && fabsf(surface(s->field->heights, x, z) - y) <= .1f;
}
static bool include_prop(State *s, const Scenery *site, int level) {
    return site->area == s->area && site->threshold <= level &&
           matches_ground(s, site->position.x, site->ground, site->position.z);
}
static void put(uint8_t *b, uint32_t value);
static void point_to(uint8_t *slot, const uint8_t *target) { put(slot, (uint32_t)(target - slot)); }
static void write_vec(uint8_t *dst, uint8_t *slot, V v) {
    const uint16_t table[] = {10, 16, 4, 8, 12};
    memcpy(dst, table, sizeof table);
    put(dst + 12, 12);
    point_to(slot, dst + 12);
    memcpy(dst + 16, &v.x, 4);
    memcpy(dst + 20, &v.y, 4);
    memcpy(dst + 24, &v.z, 4);
}
static void put64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }
static uint8_t byte_field(File f, size_t t, int j) {
    size_t p = field(f, t, j);
    return p ? *span(f, p, 1) : 0;
}
static void write_prop(File f, File table, const Scenery *site, uint8_t *dst, uint8_t *slot, size_t index) {
    State *s = f.s;
    size_t rows = obj(f, f.root, 0), source = at(f, rows, site->donor);
    uint64_t id = key(f, source, 2);
    size_t models = obj(table, table.root, 0);
    char path[256];
    int length = snprintf(path, sizeof path, MODELS "%s.trmdl", site->model);
    REQUIRE(s, length > 0 && length < (int)sizeof path && !strncmp(site->model, "ground_", 7));
    bool found = false;
    for (size_t j = 0; j < count(table, models); j++) {
        size_t v = at(table, models, j);
        if (key(table, v, 0) == id && !strcmp(name(table, v, 8), path) && *name(table, v, 10))
            found = true;
    }
    REQUIRE(s, found && count(f, obj(f, source, 4)) == 1 && !strcmp(name(f, source, 0), "none") &&
                   !field(f, source, 3) && !field(f, source, 5) && !field(f, source, 6));
    size_t variant = first(f, source, 4);
    REQUIRE(s, key(f, variant, 0) == hash("") && key(f, variant, 1) == hash(""));
    for (int j = 2; j <= 6; j++)
        REQUIRE(s, !*name(f, variant, j));
    uint64_t uid = hash("ceus/field/scenery") ^ ((uint64_t)s->area << 32) ^ index;
    for (size_t j = 0; j < count(f, rows); j++)
        REQUIRE(s, key(f, at(f, rows, j), 1) != uid);
    // Local layout in one aligned 256-byte block. Each vtable appears before its table.
    const uint16_t row_vt[] = {22, 32, 8, 16, 24, 0, 12, 0, 0, 6, 7};
    const uint16_t tr_vt[] = {24, 52, 36, 44, 4, 8, 12, 16, 20, 24, 28, 32};
    memcpy(dst, row_vt, sizeof row_vt);
    uint8_t *row = dst + 24;
    put(row, 24);
    point_to(slot, row);
    row[6] = byte_field(f, source, 7);
    row[7] = byte_field(f, source, 8);
    point_to(row + 8, dst + 232);
    put(dst + 232, 4);
    memcpy(dst + 236, "none", 4);
    point_to(row + 12, dst + 56);
    put(dst + 56, 1);
    put64(row + 16, uid);
    put64(row + 24, id);
    memcpy(dst + 64, tr_vt, sizeof tr_vt);
    uint8_t *tr = dst + 92;
    put(tr, 28);
    point_to(dst + 60, tr);
    put64(tr + 36, hash(""));
    put64(tr + 44, hash(""));
    for (int j = 0; j < 5; j++)
        point_to(tr + 4 + 4 * j, dst + 244);
    write_vec(dst + 144, tr + 24, site->position);
    write_vec(dst + 172, tr + 28, site->angle);
    float k = site->scale;
    write_vec(dst + 200, tr + 32, (V){k, k, k});
}
static void build_scenery(State *s, File f, File table, int level) {
    const size_t n = sizeof scenery_sites / sizeof *scenery_sites;
    size_t a = obj(f, f.root, 0), old = count(f, a), extra = 0;
    for (size_t j = 0; j < n; j++)
        if (include_prop(s, scenery_sites + j, level))
            extra++;
    if (!extra)
        return;
    REQUIRE(s, old && old < 10000 && f.n < 16000000);
    size_t prefix = (24 + 4 * (old + extra) + 7) & ~(size_t)7;
    size_t block = (prefix + f.n + 7) & ~(size_t)7;
    size_t bytes = block + extra * 256;
    uint8_t *b = calloc(bytes, 1);
    REQUIRE(s, b != NULL);
    s->field->props = b;
    s->field->props_size = bytes;
    const uint16_t vt[] = {6, 8, 4};
    put(b, 12);
    memcpy(b + 4, vt, sizeof vt);
    put(b + 12, 8);
    put(b + 16, 4);
    put(b + 20, (uint32_t)(old + extra));
    memcpy(b + prefix, f.b, f.n);
    for (size_t j = 0; j < old; j++)
        point_to(b + 24 + 4 * j, b + prefix + at(f, a, j));
    size_t k = 0;
    for (size_t j = 0; j < n; j++) {
        const Scenery *site = scenery_sites + j;
        if (!include_prop(s, site, level))
            continue;
        write_prop(f, table, site, b + block + k * 256, b + 24 + 4 * (old + k), j);
        k++;
    }
    // All original records share a complete, unchanged copy of the input member.
    // Check every vector offset, including the always-loaded water and vista rows.
    REQUIRE(s, k == extra && !memcmp(b + prefix, f.b, f.n));
    File rebuilt_file = f;
    rebuilt_file.b = b;
    rebuilt_file.n = bytes;
    rebuilt_file.root = rd(rebuilt_file, 0);
    size_t rebuilt = obj(rebuilt_file, rebuilt_file.root, 0);
    REQUIRE(s, count(rebuilt_file, rebuilt) == old + extra);
    for (size_t j = 0; j < old; j++)
        REQUIRE(s, at(rebuilt_file, rebuilt, j) == prefix + at(f, a, j));
}

enum { LOW_LIMIT = 1024 };
typedef struct {
    RemasterTreeSource src;
    int min_percent;
} LowInstance;
static LowInstance debris[6][LOW_LIMIT];
static size_t debris_count[6];
static int active_debris = -1;
static pthread_mutex_t debris_lock = PTHREAD_MUTEX_INITIALIZER;

static float surface(const float *h, float x, float z) {
    float u = x * K, v = z * K;
    int i = (int)u, j = (int)v;
    u -= i;
    v -= j;
    const float *p = h + j * H + i;
    if (u + v <= 1)
        return p[0] + u * (p[1] - p[0]) + v * (p[H] - p[0]);
    return p[H + 1] - (1 - u) * (p[H + 1] - p[H]) - (1 - v) * (p[H + 1] - p[1]);
}
static void low_piece(State *s, const Low *a, size_t id) {
    if (debris_count[s->area] == LOW_LIMIT)
        return;
    float x = a->x, z = a->z;
    if (x < 2 || x > 1023 || z < 2 || z > 1023)
        return;
    int pixel = (int)(z * K) * N + (int)(x * K);
    if (s->field->reject[pixel] || s->hiding[pixel] || s->protected_ground[pixel] || s->path[pixel] >= 132)
        return;
    const float *h = s->field->heights;
    float ca = cosf(.01745329252f * a->turn), sa = sinf(.01745329252f * a->turn);
    bool log_piece = strstr(a->name, "log_short") != NULL;
    float rx = log_piece ? 1.05f : .5f, rz = log_piece ? .35f : .5f;
    float y = surface(h, x, z), du = 0, dv = 0;
    for (int j = -1; j <= 1; j++)
        for (int i = -1; i <= 1; i++) {
            float v = surface(h, x + i * ca * rx + j * sa * rz, z - i * sa * rx + j * ca * rz);
            du += i * v;
            dv += j * v;
        }
    du /= 6 * rx;
    dv /= 6 * rz;
    if (du * du + dv * dv > .36f * .36f)
        return;
    float max_air = 0, max_depth = 0;
    for (int j = -1; j <= 1; j++)
        for (int i = -2; i <= 2; i++) {
            float px = x + .5f * i * ca * rx + j * sa * rz, pz = z - .5f * i * sa * rx + j * ca * rz;
            int cell = (int)(pz * K) * N + (int)(px * K);
            if (s->field->reject[cell] || s->hiding[cell] || s->protected_ground[cell] || s->path[cell] >= 132)
                return;
            float delta = y + du * .5f * i * rx + dv * j * rz - surface(h, px, pz);
            max_air = fmaxf(max_air, delta);
            max_depth = fmaxf(max_depth, -delta);
        }
    float bury = fmaxf(.015f, max_air - .025f);
    if (max_depth + bury > .105f)
        return;
    float nu = 1 / sqrtf(1 + du * du), ny = 1 / sqrtf(1 + du * du + dv * dv);
    V u = {ca * nu, du * nu, -sa * nu}, v = {(-du * ca - dv * sa) * ny, ny, (du * sa - dv * ca) * ny};
    V w = {u.y * v.z - u.z * v.y, u.z * v.x - u.x * v.z, u.x * v.y - u.y * v.x};
    LowInstance *piece = debris[s->area] + debris_count[s->area]++;
    *piece = (LowInstance){
        .min_percent = a->min_percent,
        .src = {.id = ((uint64_t)s->area << 48) | (id + 1),
                .world = {u.x, u.y, u.z, 0, v.x, v.y, v.z, 0, w.x, w.y, w.z, 0, x, y - bury, z, 1}}};
    snprintf(piece->src.model, sizeof piece->src.model, "%s", a->name);
}
static void publish_debris(int area, State *s) {
    if (area < 0 || area > 5)
        return;
    pthread_mutex_lock(&debris_lock);
    debris_count[area] = 0;
    if (s && s->area > 0) {
        for (size_t i = 0; i < sizeof accents / sizeof *accents; i++)
            if (accents[i].area == s->area && matches_ground(s, accents[i].x, accents[i].y, accents[i].z))
                low_piece(s, accents + i, i);
    }
    pthread_mutex_unlock(&debris_lock);
}
void remaster_debris_select(int area) {
    pthread_mutex_lock(&debris_lock);
    active_debris = (area >= 0 && area <= 5) ? area : -1;
    pthread_mutex_unlock(&debris_lock);
}
void remaster_debris_clear(void) { remaster_debris_select(-1); }
size_t remaster_debris_nearby(const float eye[3], float radius, RemasterTreeSource *out, size_t capacity,
                              int percent) {
    if (!eye || !out || !capacity || !isfinite(eye[0]) || !isfinite(eye[2]) || !isfinite(radius) ||
        radius < 0 || percent <= 0)
        return 0;
    size_t n = 0;
    pthread_mutex_lock(&debris_lock);
    for (size_t i = 0; active_debris >= 0 && i < debris_count[active_debris] && n < capacity; i++) {
        LowInstance *piece = debris[active_debris] + i;
        if (percent < piece->min_percent)
            continue;
        float dx = eye[0] - piece->src.world[12], dz = eye[2] - piece->src.world[14];
        if (dx * dx + dz * dz <= radius * radius)
            out[n++] = piece->src;
    }
    pthread_mutex_unlock(&debris_lock);
    return n;
}

static void props(State *s, int scenery) {
    char path[256];
    snprintf(path, sizeof path, PL "ha_area%02d/bg_parts/bg_parts.bin", s->area);
    File f = open_data(s, RES, path, true),
         table = open_data(s, RES, PL "common/bg_parts_model_set.bin", true);
    build_scenery(s, f, table, scenery);
    size_t rows = obj(f, f.root, 0), models = obj(table, table.root, 0);
    memset(s->trail, 0, PIX);
    for (size_t j = 0; j < count(table, models); j++) {
        size_t model = at(table, models, j);
        uint64_t id = key(table, model, 0);
        const char *file = name(table, model, 8);
        bool opened = false;
        File m = {0};
        for (size_t i = 0; i < count(f, rows); i++) {
            size_t row = at(f, rows, i);
            if (key(f, row, 2) != id)
                continue;
            if (!opened) {
                m = open_data(s, s->model, file, true);
                opened = true;
            }
            size_t trs = obj(f, row, 4), bounds = obj(m, m.root, 5);
            for (size_t k = 0; k < count(f, trs); k++) {
                Transform t = transform(f, at(f, trs, k));
                if (water_name(file)) {
                    water_mesh(s, m, t);
                    continue;
                }
                if (strstr(file, "camp") || strstr(file, "tent"))
                    disk(s->protected_ground, t.p, 23);
                if (strstr(file, "king") || strstr(file, "nushi") || strstr(file, "arena"))
                    disk(s->blocked, t.p, 46);
                else if (strstr(file, "camp") || strstr(file, "tent") || strstr(file, "cave") ||
                         strstr(file, "door") || strstr(file, "gate") || strstr(file, "bridge") ||
                         strstr(file, "warp") || strstr(file, "jump") || strstr(file, "ride"))
                    disk(s->blocked, t.p, 23);
                if (field(m, bounds, 0) && field(m, bounds, 1)) {
                    V box[] = {xyz(m, field(m, bounds, 0)), xyz(m, field(m, bounds, 1))};
                    float x = 1e8f, z = 1e8f, u = -1e8f, v = -1e8f;
                    for (int n = 0; n < 8; n++) {
                        V p = world(t, (V){box[n & 1].x, box[(n >> 1) & 1].y, box[n >> 2].z});
                        x = fminf(x, p.x * K);
                        z = fminf(z, p.z * K);
                        u = fmaxf(u, p.x * K);
                        v = fmaxf(v, p.z * K);
                    }
                    if (fmaxf(u - x, v - z) < 240) {
                        rect(s->trail, (int)x, (int)z, (int)u, (int)v);
                        continue;
                    }
                }
                disk(s->trail, t.p, 10);
            }
        }
        if (opened)
            pop(s);
    }
    pop(s);
    pop(s);
    expand(s->field->reject, s->aux, 1);
    expand(s->blocked, s->aux, 5);
    expand(s->field->reject, s->trail, 1);
    expand(s->blocked, s->trail, 5);
}

static uint32_t random_word(State *s) {
    uint32_t x = s->seed;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return s->seed = x;
}
static float unit(State *s) { return (random_word(s) >> 8) * (1.f / 16777216.f); }

// Require grass across the trunk and its one-cell margin. Small background
// weights occur even in meadows. Stop where the lawn begins fading into a path.
static bool tree_site_clear(const State *s, int x, int z) {
    // The Icelands' grass-named layer renders as frozen gravel (ground.frag).
    if (s->area == 5 || x < 1 || z < 1 || x >= N - 1 || z >= N - 1 || s->blocked[z * N + x])
        return false;
    for (int row = z - 1; row <= z + 1; row++)
        for (int col = x - 1; col <= x + 1; col++) {
            int i = row * N + col;
            if (s->grass_only[i] < 192 || s->path[i] >= 40)
                return false;
        }
    return true;
}

static int place(State *s, V p, int index, int mate) {
    RemasterTreeField *o = s->field;
    Batch *b = s->batches + index;
    if (o->available >= 2 * o->original || o->original + o->available >= SLOTS ||
        s->used + 1 >= 2 * SLOTS || b->n + b->extra >= CVM_MAX_WORLD)
        return 0;
    if (p.x < 8 || p.z < 8 || p.x > 1017 || p.z > 1017 || tile(p) != b->tile)
        return 0;
    float u = p.x * K, v = p.z * K;
    int x = (int)u, z = (int)v;
    if (!tree_site_clear(s, x, z))
        return 0;
#ifdef TREE_LAND_ONLY
    if (!s->land[z * N + x])
        return 0;
#endif
    float *h = o->heights + z * H + x;
    float dx, dz;
    u -= x;
    v -= z;
    float y = p.y;
    if (u + v <= 1) {
        dx = h[1] - h[0];
        dz = h[H] - h[0];
        p.y = h[0] + u * dx + v * dz;
    } else {
        dx = h[H + 1] - h[H];
        dz = h[H + 1] - h[1];
        p.y = h[H + 1] - (1 - u) * dx - (1 - v) * dz;
    }
    if (fabsf(p.y - y) > 5 || dx * dx + dz * dz > .43f * .43f)
        return 0;
    int col = (int)(p.x * (128.f / 1025.f)), row = (int)(p.z * (128.f / 1025.f));
    float radius = b->radius * 1.07f;
    for (int r = row - 1; r <= row + 1; r++)
        for (int c = col - 1; c <= col + 1; c++) {
            if (r < 0 || c < 0 || r >= 128 || c >= 128)
                continue;
            for (int i = s->head[r * 128 + c]; i; i = s->obstacle[i].link) {
                float du = p.x - s->obstacle[i].x, dv = p.z - s->obstacle[i].z;
                float min = i == mate ? 3.02f : LANE + radius + s->obstacle[i].r;
                if (du * du + dv * dv < min * min)
                    return 0;
            }
        }
    float yaw = unit(s) * 6.2831853f, w = .92f + .15f * unit(s), c = w * cosf(yaw), q = w * sinf(yaw);
    s->next[o->available++] =
        (Addition){index, {c, 0, -q, 0, 0, .93f + .14f * unit(s), 0, 0, q, 0, c, 0, p.x, p.y, p.z, 1}};
    b->extra++;
    int id = ++s->used, cell = row * 128 + col;
    s->obstacle[id].x = p.x;
    s->obstacle[id].z = p.z;
    s->obstacle[id].r = radius;
    s->obstacle[id].link = s->head[cell];
    s->head[cell] = id;
    return id;
}
static void plan(State *s) {
    RemasterTreeField *o = s->field;
    int order[SLOTS], n = 0;
    for (int i = 0; i < s->roots; i++) {
        Site a = s->original[i];

        if (a.member < 0)
            continue;
        int j = (int)(random_word(s) % (n + 1));
        if (j < n)
            order[n] = order[j];
        order[j] = i;
        n++;
    }
    // One dart per source per round. Sparse groves stay irregular and the same
    // sequence is computed for every requested prefix. Never cross a stream cell.
    for (int round = 0; round < 512 && o->available < 2 * o->original; round++) {
        for (int i = 0; i < n && o->available < 2 * o->original; i++) {
            Site src = s->original[order[i]];
            Batch *b = s->batches + src.member;
            if (b->n + b->extra >= CVM_MAX_WORLD)
                continue;
            float a = unit(s) * 6.2831853f, r = 4.75f + unit(s) * (round < 64 ? 14.f : 24.f);
            V p = {src.p.x + cosf(a) * r, src.p.y, src.p.z + sinf(a) * r};
            place(s, p, src.member, 0);
        }
    }
#ifndef TREE_SINGLES_ONLY
    // A single companion in an existing grove. Links between pairs are forbidden.
    size_t singles = o->available;
#ifdef TREE_DIAGNOSTIC
    size_t off = 0;
    for (size_t j = 0; j < singles; j++)
        off += !s->land[(int)(s->next[j].matrix[14] * K) * N + (int)(s->next[j].matrix[12] * K)];
    fprintf(stderr, "singles %zu off %zu\n", singles, off);
#endif
    for (size_t j = 0; j < singles; j++) {
        Addition *a = s->next + j;
        V p = {a->matrix[12], a->matrix[13], a->matrix[14]};
        int near = 0;
        for (int k = 0; k < s->roots && near < 3; k++) {
            Site src = s->original[k];
            float dx = p.x - src.p.x, dz = p.z - src.p.z;
            if (src.member >= 0 && dx * dx + dz * dz < 400)
                near++;
        }
        if (near < 3)
            continue;
        for (int k = 0; k < 24; k++) {
            float turn = unit(s) * 6.2831853f, dist = 3.05f + unit(s) * .85f;
            V q = {p.x + cosf(turn) * dist, p.y, p.z + sinf(turn) * dist};
            if (place(s, q, a->index, s->roots + (int)j + 1))
                break;
        }
    }
#endif
}
static void put(uint8_t *b, uint32_t value) { memcpy(b, &value, 4); }
// Hand-placed openings, fitted and measured against the original terrain and all proposed additions.
static void openings(State *s) {
    RemasterTreeField *o = s->field;
    size_t front = 0;
    for (size_t k = 0; k < sizeof trees / sizeof *trees; k++) {
        if (trees[k].area != s->area || !matches_ground(s, trees[k].x, trees[k].y, trees[k].z) ||
            !tree_site_clear(s, (int)(trees[k].x * K), (int)(trees[k].z * K)) ||
            o->original + o->available >= SLOTS)
            continue;
        for (size_t j = 0; j < o->count; j++) {
            Batch *b = s->batches + j;
            if (b->tile != trees[k].tile || strcmp(o->members[j].model, trees[k].kind) ||
                b->n + b->extra >= CVM_MAX_WORLD)
                continue;
            float x = trees[k].x, z = trees[k].z, y = surface(o->heights, x, z),
                  a = trees[k].yaw * .01745329252f;
            float c = .94f * cosf(a), q = .94f * sinf(a);
            memmove(s->next + front + 1, s->next + front, (o->available - front) * sizeof *s->next);
            s->next[front++] = (Addition){(int)j, {c, 0, -q, 0, 0, 1, 0, 0, q, 0, c, 0, x, y, z, 1}};
            b->extra++;
            o->available++;
            break;
        }
    }
}
static void append(State *s, int percent) {
    RemasterTreeField *o = s->field;
    o->added = remaster_tree_prefix(percent, o->original, o->available);
    for (size_t i = 0; i < o->count; i++)
        s->batches[i].extra = 0;
    for (size_t i = 0; i < o->added; i++)
        s->batches[s->next[i].index].extra++;
    for (size_t i = 0; i < o->count; i++) {
        RemasterTreeMember *m = o->members + i;
        Batch *b = s->batches + i;
        if (!b->extra)
            continue;
        unsigned n = b->n + b->extra;
        uint8_t *raw = realloc((void *)m->data, 84 + n * 64);
        REQUIRE(s, raw != NULL);
        m->data = raw;
        m->size = 84 + n * 64;
        memmove(raw + 60 + n * 64, raw + 60 + b->n * 64, 24);
        put(raw + 24, 36 + n * 64);
        put(raw + 32, n);
        put(raw + 56, n * 64);
    }
    for (size_t i = 0; i < o->added; i++) {
        Addition *a = s->next + i;
        Batch *b = s->batches + a->index;
        memcpy((uint8_t *)o->members[a->index].data + 60 + 64 * b->n++, a->matrix, 64);
    }
}
void remaster_tree_free(RemasterTreeField *f) {
    if (!f)
        return;
    for (size_t i = 0; i < f->count; i++) {
        free((void *)f->members[i].path);
        free((void *)f->members[i].model);
        free((void *)f->members[i].data);
    }
    free(f->members);
    free(f->heights);
    free(f->reject);
    free(f->props);
    free(f->special);
    *f = (RemasterTreeField){0};
}
// Trees the game placed one by one: king trees, trees that shake and trees of events. Ordinary
// trees keep clear of them (remaster_tree_variety.c).
static void special_trees(State *s) {
    static const struct { const char *kind; int model, places; } lists[] = {{"landmark_item", 10, 3}, {"bg_parts", 8, 4}};
    for (size_t k = 0; k < sizeof lists / sizeof *lists; k++) {
        char path[256];
        snprintf(path, sizeof path, PL "common/%s_model_set.bin", lists[k].kind);
        File set = open_data(s, RES, path, true);
        snprintf(path, sizeof path, PL "ha_area%02d/%s/%s.bin", s->area, lists[k].kind, lists[k].kind);
        File f = open_data(s, RES, path, true);
        size_t models = obj(set, set.root, 0), rows = obj(f, f.root, 0);
        for (size_t j = 0; j < count(f, rows); j++) {
            size_t row = at(f, rows, j), model = 0;
            uint64_t id = key(f, row, 2);
            for (size_t i = 0; i < count(set, models) && !model; i++)
                if (key(set, at(set, models, i), 0) == id)
                    model = at(set, models, i);
            const char *file = model ? name(set, model, lists[k].model) : "", *slash = strrchr(file, '/');
            if (!strstr(slash ? slash : file, "tree"))
                continue;
            size_t places = obj(f, row, lists[k].places), n = count(f, places);
            float (*more)[4] = realloc(s->field->special, (s->field->specials + n + 1) * sizeof *more);
            REQUIRE(s, more);
            s->field->special = more;
            for (size_t i = 0; i < n; i++) {
                V p = vec(f, obj(f, at(f, places, i), 7));
                float *to = more[s->field->specials++];
                to[0] = p.x;
                to[1] = p.y;
                to[2] = p.z;
                to[3] = strstr(file, "kingtree") ? 1 : 0;
            }
        }
        pop(s);
        pop(s);
    }
}
static bool generate(State *s, int percent, int scenery) {
    // Only jump to this frame, after all callback reads return. Every acquired
    // buffer and allocation is owned by the heap state even on a malformed input.
    if (setjmp(s->fail))
        return false;
    int i = s->area;
    snprintf(s->terrain, sizeof s->terrain, "bin/archive/field/terrain/ha_area%02d.gfpak", i);
    snprintf(s->model, sizeof s->model, "bin/archive/field/model/pack/ha_area%02d.gfpak", i);
    snprintf(s->base, sizeof s->base, "bin/field/terrain/ha_area%02d/terrain/", i);
    char file[64];
    snprintf(file, sizeof file, "area%02d_0_0.trtrr", i);
    File d = terrain(s, file);
    instances(s, d);
    ground(s, d);
    pop(s);
    memset(s->aux, 0, PIX);
    if (i) {
        navigation(s);
        events(s);
    }
    props(s, scenery);
    special_trees(s);
    if (i) {
        plan(s);
        openings(s);
        append(s, percent);
    }
    return true;
}
bool remaster_tree_generate(const RemasterTreeFiles *files, int area, int percent, int scenery,
                            RemasterTreeField *out) {
    if (!out) {
        publish_grass(area, NULL);
        publish_lawn(area, NULL);
        publish_leaf_carpet(area, NULL);
        publish_debris(area, NULL);
        return false;
    }
    *out = (RemasterTreeField){0};
    if (!files || !files->read || !files->release || area < 0 || area > 5 || percent < 100 ||
        percent > REMASTER_TREE_DENSITY_MAX || scenery < 0 || scenery > 200) {
        publish_grass(area, NULL);
        publish_lawn(area, NULL);
        publish_leaf_carpet(area, NULL);
        publish_debris(area, NULL);
        return false;
    }
    State *s = calloc(1, sizeof *s);
    if (!s) {
        publish_grass(area, NULL);
        publish_lawn(area, NULL);
        publish_leaf_carpet(area, NULL);
        publish_debris(area, NULL);
        return false;
    }
    s->files = files;
    s->field = out;
    s->area = area;
    s->seed = 703136u + area;
    out->members = calloc(BATCHES, sizeof *out->members);
    out->heights = malloc(H * H * sizeof(float));
    out->reject = calloc(PIX, 1);
    bool ok = out->members && out->heights && out->reject && generate(s, percent, scenery);
    publish_grass(area, ok ? s : NULL);
    publish_lawn(area, ok ? s : NULL);
    publish_leaf_carpet(area, ok ? s : NULL);
    publish_debris(area, ok ? s : NULL);
    while (s->depth)
        pop(s);
    free(s);
    if (!ok)
        remaster_tree_free(out);
    return ok;
}
