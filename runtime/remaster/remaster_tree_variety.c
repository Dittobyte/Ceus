#include "remaster_tree_variety.h"
#include "../rt.h"
#include <fenv.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

// Shrubs and all special trees (shaking, item, event, king) keep what they have.
static const struct { const char *model; uint8_t kind; } replaced[] = {
    {"plants_area01_tree01", TREEGEN_OAK},     {"plants_tree04", TREEGEN_OAK},         {"plants_tree05", TREEGEN_OAK},
    {"plants_area01_tree02", TREEGEN_ROUND},   {"plants_area02_tree01", TREEGEN_ROUND},
    {"plants_tree02", TREEGEN_BIRCH},          {"plants_tree03", TREEGEN_BIRCH},
    {"plants_tree01", TREEGEN_PINE},           {"plants_area04_tree01", TREEGEN_PINE}, {"plants_area04_tree02", TREEGEN_PINE},
    {"plants_area05_tree01", TREEGEN_SNOWFIR}, {"plants_area05_tree03", TREEGEN_SNOWCROWN},
    {"plants_area02_tree02", TREEGEN_ROWAN},   {"plants_area02_tree09", TREEGEN_SPIRE}, {"plants_area02_tree06", TREEGEN_SLIM},
    {"plants_area02_tree05", TREEGEN_BARE},    {"plants_area02_tree10", TREEGEN_BARE},  {"plants_area02_tree11", TREEGEN_BARE},
    {"plants_area03_tree02", TREEGEN_BARE},
    {"plants_area03_tree03", TREEGEN_POLE},    {"plants_area03_tree06", TREEGEN_POLE},  {"plants_area05_tree04", TREEGEN_POLE},
    {"plants_area03_tree05", TREEGEN_STUMP},
};
int remaster_variety_kind(const char *model) {
    for (size_t i = 0; i < sizeof replaced / sizeof *replaced; i++)
        if (!strcmp(model, replaced[i].model)) return replaced[i].kind;
    return -1;
}

// The fixed seeds: three young trees, seven grown, two old. reach is the furthest leaf from the
// foot in metres. tools/test_remaster_variety.c checks it against the generator.
enum { YOUNG, GROWN, OLD };
static const uint8_t age_first[4] = {0, 3, 10, TREE_VARIANTS};
typedef struct { uint8_t seed; float reach; } Variant;
static const Variant variants[TREEGEN_KINDS][TREE_VARIANTS] = {
    [TREEGEN_OAK] = {{2, 7.82f}, {4, 6.03f}, {10, 6.51f}, {1, 7.43f}, {3, 12.12f}, {5, 9.10f},
        {7, 9.16f}, {8, 9.73f}, {9, 8.94f}, {11, 11.08f}, {6, 14.41f}, {12, 12.61f}},
    [TREEGEN_SLIM] = {{4, 4.82f}, {10, 4.86f}, {11, 5.32f}, {1, 6.24f}, {2, 5.66f}, {3, 6.73f},
        {5, 7.55f}, {6, 5.80f}, {8, 5.97f}, {9, 7.03f}, {7, 10.79f}, {20, 9.33f}},
    [TREEGEN_BIRCH] = {{2, 4.16f}, {5, 3.95f}, {7, 3.38f}, {3, 6.15f}, {4, 5.63f}, {6, 4.60f},
        {9, 5.90f}, {11, 4.11f}, {12, 4.45f}, {13, 4.76f}, {1, 7.55f}, {10, 8.07f}},
    [TREEGEN_ROUND] = {{2, 4.65f}, {3, 5.61f}, {6, 4.60f}, {1, 7.76f}, {4, 6.30f}, {5, 7.73f},
        {9, 6.84f}, {10, 6.50f}, {12, 7.01f}, {16, 7.53f}, {13, 11.15f}, {23, 10.10f}},
    [TREEGEN_SPIRE] = {{6, 4.29f}, {7, 3.62f}, {8, 4.18f}, {2, 5.64f}, {3, 5.29f}, {4, 4.79f},
        {5, 5.01f}, {13, 4.82f}, {14, 6.67f}, {16, 4.70f}, {1, 7.23f}, {10, 6.78f}},
    [TREEGEN_PINE] = {{4, 4.54f}, {8, 2.99f}, {9, 3.12f}, {1, 7.02f}, {2, 6.18f}, {5, 4.74f},
        {6, 5.66f}, {11, 5.43f}, {12, 5.41f}, {15, 5.63f}, {3, 8.91f}, {7, 9.46f}},
    [TREEGEN_SNOWFIR] = {{2, 3.49f}, {7, 4.01f}, {12, 3.44f}, {3, 6.04f}, {5, 6.52f}, {6, 5.30f},
        {8, 5.33f}, {9, 6.25f}, {10, 6.34f}, {11, 6.09f}, {1, 7.83f}, {4, 7.01f}},
    [TREEGEN_ROWAN] = {{4, 4.82f}, {10, 4.86f}, {11, 5.32f}, {1, 6.24f}, {2, 5.66f}, {3, 6.73f},
        {5, 7.55f}, {6, 5.80f}, {8, 5.97f}, {9, 7.03f}, {7, 10.79f}, {20, 9.33f}},
    [TREEGEN_SNOWCROWN] = {{3, 4.18f}, {8, 4.65f}, {10, 4.36f}, {1, 7.95f}, {2, 6.61f}, {4, 8.17f},
        {6, 6.43f}, {7, 6.70f}, {9, 6.06f}, {13, 6.41f}, {5, 9.14f}, {11, 11.43f}},
    [TREEGEN_BARE] = {{4, 1.25f}, {6, 1.49f}, {7, 1.83f}, {1, 2.12f}, {2, 1.73f}, {3, 2.42f},
        {5, 1.71f}, {9, 2.00f}, {10, 1.93f}, {11, 1.88f}, {8, 2.47f}, {28, 2.29f}},
    [TREEGEN_POLE] = {{1, 0.50f}, {6, 0.45f}, {8, 0.55f}, {4, 1.96f}, {5, 2.39f}, {9, 0.76f},
        {10, 1.77f}, {11, 1.69f}, {12, 1.78f}, {14, 0.89f}, {2, 1.14f}, {3, 1.49f}},
    [TREEGEN_STUMP] = {{2, 0.94f}, {5, 1.20f}, {6, 1.04f}, {1, 1.53f}, {3, 1.55f}, {4, 1.46f},
        {9, 1.39f}, {10, 1.29f}, {11, 1.14f}, {12, 1.15f}, {19, 1.38f}, {30, 1.88f}},
};

float remaster_variety_reach(int kind, int variant) { return variants[kind][variant].reach; }

// Special trees of the game (king trees, trees that shake, every tree with an event) are never
// replaced. Ordinary trees beside them stay small enough not to grow into them.
enum { SPECIAL_REACH = 3, SPECIAL_GAP = 1 };  // (metres: half width of a special tree, free space)
static const float KING_RADIUS = 45;                 // (its crown reaches 34 m)
static const float SMALLEST = .30f;           // share of its size an ordinary tree may shrink to

typedef struct { uint32_t x, z; RemasterTreePick pick; bool used; } Site;  // x, z: bits of the position
enum { SITE_SLOTS = 16384 };                  // twice the most trees an area can hold
static struct { Site *site; unsigned kinds; } area_sites[6];
static pthread_mutex_t site_lock = PTHREAD_MUTEX_INITIALIZER;

typedef struct { float x, y, z, size; uint32_t xbits, zbits; uint64_t key; uint8_t kind; bool giant; } Place;
static uint32_t bits(float v) { uint32_t n; memcpy(&n, &v, 4); return n; }
static uint64_t hash(const void *data, size_t n, uint64_t h) {
    for (const uint8_t *p = data; n--; p++) h = (h ^ *p) * UINT64_C(1099511628211);
    return h;
}
// Millimetres, so the same place gives the same tree on every PC.
static uint64_t place_key(int area, int kind, float x, float y, float z) {
    int32_t v[5] = {area, kind, (int32_t)floorf(x * 1000 + .5f), (int32_t)floorf(y * 1000 + .5f), (int32_t)floorf(z * 1000 + .5f)};
    uint64_t h = hash(v, sizeof v, UINT64_C(14695981039346656037));
    return h ^ h >> 29;  // (FNV mixes the last bytes only into the low bits)
}
static unsigned site_slot(uint32_t x, uint32_t z) {
    uint32_t h = (x * 0x9e3779b1u) ^ (z * 0x85ebca6bu);
    return (h ^ h >> 16) % SITE_SLOTS;
}
static Site *find_site(Site *table, uint32_t x, uint32_t z) {
    unsigned k = site_slot(x, z);
    while (table[k].used && (table[k].x != x || table[k].z != z)) k = (k + 1) % SITE_SLOTS;
    return &table[k];
}

// The next variant of this age from the key on that reaches at most `room`, or -1.
static int fitting(int kind, int age, uint64_t key, float size, float room) {
    int from = age_first[age], n = age_first[age + 1] - from, first = (int)(key >> 8 & 4095);
    for (int i = 0; i < n; i++) {
        int v = from + (first + i) % n;
        if (variants[kind][v].reach * size <= room) return v;
    }
    return -1;
}
static RemasterTreePick choose(const Place *p, int age, float room, bool king) {
    if (king) {  // in the shade of a king tree: young trees only, their size does not matter
        age = YOUNG;
        room = 1e9f;
    }
    for (; age >= 0; age--) {
        int v = fitting(p->kind, age, p->key, p->size, room);
        if (v >= 0) return (RemasterTreePick){(uint8_t)v, 1, 0};
    }
    // Nothing fits: shrink the narrowest one.
    int small = 0;
    for (int v = 1; v < TREE_VARIANTS; v++)
        if (variants[p->kind][v].reach < variants[p->kind][small].reach) small = v;
    float scale = room / (variants[p->kind][small].reach * p->size);
    return (RemasterTreePick){(uint8_t)small, scale > SMALLEST ? scale : SMALLEST, 0};
}

static int by_x(const void *a, const void *b) {
    const Place *p = a, *q = b;
    return p->x != q->x ? (p->x < q->x ? -1 : 1) : p->z != q->z ? (p->z < q->z ? -1 : 1) : 0;
}
static float flat(const Place *a, const Place *b) { return hypotf(a->x - b->x, a->z - b->z); }
// Call f for every other place closer than 60 m. Places are sorted by x.
#define NEIGHBOURS(list, n, i, q) \
    for (int step = -1; step <= 1; step += 2) \
        for (const Place *q = (list) + (i) + step; q >= (list) && q < (list) + (n) && fabsf(q->x - (list)[i].x) < 60; q += step)

static int age_of(const Place *list, int n, int i) {
    const Place *p = &list[i];
    int close = 0;
    bool oldest = p->giant;
    NEIGHBOURS(list, n, i, q) {
        float d = flat(p, q);
        close += d < 20;
        oldest &= !(d < 60 && q->giant && q->key > p->key);
    }
    if (oldest) return OLD;
    // Inside a wood, at its edge or in a small group, alone.
    unsigned young = close >= 5 ? 20 : close >= 2 ? 40 : 15;
    return (p->key >> 20) % 100 < young ? YOUNG : GROWN;
}
// May become an old tree if no other candidate within 60 m has a higher key.
static bool giant(const Place *list, int n, int i) {
    if ((list[i].key >> 40) % 100 >= 30) return false;
    NEIGHBOURS(list, n, i, q) if (flat(&list[i], q) < 7) return false;
    return true;
}

// How far the ground falls away under the roots, beyond the half metre the trunk reaches down.
static float slope_sink(const float *heights, const Place *p, RemasterTreePick pick) {
    enum { SIDE = 1025 };
    static const float foot[3] = {.4f, .9f, 1.6f};  // (half width of the root flare, metres)
    float r = foot[pick.variant < age_first[1] ? YOUNG : pick.variant < age_first[2] ? GROWN : OLD] * pick.scale * p->size;
    float low = p->y;
    for (int i = 0; i < 9; i++) {
        float x = p->x + (i % 3 - 1) * r, z = p->z + (i / 3 - 1) * r;
        x *= (SIDE - 1.f) / SIDE;
        z *= (SIDE - 1.f) / SIDE;
        if (!(x >= 0 && z >= 0 && x < SIDE - 1 && z < SIDE - 1)) return 0;
        const float *h = heights + (int)z * SIDE + (int)x;
        float u = x - (int)x, v = z - (int)z;
        float y = (h[0] * (1 - u) + h[1] * u) * (1 - v) + (h[SIDE] * (1 - u) + h[SIDE + 1] * u) * v;
        if (i == 4 && fabsf(y - p->y) > 1) return 0;  // (stands on a rock or a model, not on this ground)
        if (y < low) low = y;
    }
    float sink = p->y - .45f - low;
    return sink < 0 ? 0 : sink > 1.2f ? 1.2f : sink;
}

static int read_places(int area, const RemasterTreeField *field, Place *list, int most) {
    int n = 0;
    for (size_t i = 0; i < field->count; i++) {
        const RemasterTreeMember *m = &field->members[i];
        int kind = remaster_variety_kind(m->model);
        if (kind < 0) continue;
        // (the layout remaster_tree_load checks: count at 32, matrices from 60)
        const uint8_t *b = m->data;
        uint32_t rows;
        if (!b || m->size < 148) return -1;
        memcpy(&rows, b + 32, 4);
        if (rows > CVM_MAX_WORLD || m->size != 84 + rows * 64 || n + (int)rows > most) return -1;
        for (uint32_t j = 0; j < rows; j++) {
            float w[16];
            memcpy(w, b + 60 + j * 64, 64);
            for (int k = 0; k < 16; k++) if (!isfinite(w[k]) || fabsf(w[k]) > 65536) return -1;
            list[n++] = (Place){w[12], w[13], w[14], sqrtf(w[4] * w[4] + w[5] * w[5] + w[6] * w[6]), bits(w[12]), bits(w[14]),
                                place_key(area, kind, w[12], w[13], w[14]), (uint8_t)kind, false};
        }
    }
    return n;
}

bool remaster_variety_places(int area, const RemasterTreeField *field) {
    enum { MOST = SITE_SLOTS / 2 };
    if (area < 0 || area > 5) return false;
    Place *list = malloc(MOST * sizeof *list);
    Site *table = calloc(SITE_SLOTS, sizeof *table);
    int n = list && table ? read_places(area, field, list, MOST) : -1;
    unsigned kinds = 0, ages[3] = {0}, shrunk = 0;
    if (n >= 0) qsort(list, n, sizeof *list, by_x);
    for (int i = 0; i < n; i++) list[i].giant = giant(list, n, i);
    for (int i = 0; i < n; i++) {
        float room = 1e9f;
        bool king = false;
        for (size_t j = 0; j < field->specials; j++) {
            const float *s = field->special[j];
            float d = hypotf(s[0] - list[i].x, s[2] - list[i].z);
            if (s[3] > 0) king |= d < KING_RADIUS;
            else if (d - SPECIAL_REACH - SPECIAL_GAP < room) room = d - SPECIAL_REACH - SPECIAL_GAP;
        }
        Site *site = find_site(table, list[i].xbits, list[i].zbits);
        *site = (Site){list[i].xbits, list[i].zbits, choose(&list[i], age_of(list, n, i), room, king), true};
        if (field->heights) site->pick.sink = slope_sink(field->heights, &list[i], site->pick);
        kinds |= 1u << list[i].kind;
        int v = site->pick.variant;
        ages[v < age_first[1] ? YOUNG : v < age_first[2] ? GROWN : OLD]++;
        shrunk += site->pick.scale < 1;
    }
    free(list);
    if (n < 0) {
        free(table);
        table = NULL;
        LOG("[trees] area %d has no readable tree list, variety by position only\n", area);
    } else LOG("[trees] area %d: %u young, %u grown, %u old trees, %u smaller beside special trees\n", area, ages[YOUNG], ages[GROWN], ages[OLD], shrunk);
    pthread_mutex_lock(&site_lock);
    free(area_sites[area].site);
    area_sites[area].site = table;
    area_sites[area].kinds = kinds;
    pthread_mutex_unlock(&site_lock);
    return n >= 0;
}
void remaster_variety_clear(void) {
    pthread_mutex_lock(&site_lock);
    for (int i = 0; i < 6; i++) free(area_sites[i].site);
    memset(area_sites, 0, sizeof area_sites);
    pthread_mutex_unlock(&site_lock);
}
unsigned remaster_variety_kinds(int area) {
    if (area < 0 || area > 5) return 0;
    pthread_mutex_lock(&site_lock);
    unsigned kinds = area_sites[area].kinds;
    pthread_mutex_unlock(&site_lock);
    return kinds;
}

void remaster_variety_pick(int area, int kind, const float (*world)[16], unsigned n, RemasterTreePick *out) {
    pthread_mutex_lock(&site_lock);
    Site *table = area >= 0 && area <= 5 ? area_sites[area].site : NULL;
    for (unsigned i = 0; i < n; i++) {
        const float *m = world[i];
        Site *s = table ? find_site(table, bits(m[12]), bits(m[14])) : NULL;
        if (s && s->used) { out[i] = s->pick; continue; }
        // A story map, or a changed tree list: the position alone decides, and no old trees.
        Place p = {.kind = (uint8_t)kind, .key = place_key(0, kind, m[12], m[13], m[14]), .size = 1};
        out[i] = choose(&p, (p.key >> 20) % 100 < 25 ? YOUNG : GROWN, 1e9f, false);
    }
    pthread_mutex_unlock(&site_lock);
}

// IDLE -> WANTED (any thread) -> GROWN or FAILED (the worker) -> TAKEN (render thread) -> IDLE
enum { IDLE, WANTED, GROWN_ALL, TAKEN, FAILED };
static _Atomic bool variety_enabled = true;
static _Atomic int state[TREEGEN_KINDS];
static TreegenResult grown[TREEGEN_KINDS][TREE_VARIANTS];
static pthread_mutex_t work_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t work_ready = PTHREAD_COND_INITIALIZER;
static bool worker_started;

void remaster_variety_enable(bool on) { atomic_store(&variety_enabled, on); }
bool remaster_variety_enabled(void) { return atomic_load(&variety_enabled); }

static bool grow_kind(int kind) {
    for (int v = 0; v < TREE_VARIANTS; v++) {
        if (treegen_make(kind, variants[kind][v].seed, &grown[kind][v])) continue;
        while (v--) treegen_free(&grown[kind][v]);
        return false;
    }
    return true;
}
static void *worker(void *arg) {
    (void)arg;
    fesetenv(FE_DFL_ENV);  // a thread can inherit the game's rounding, which would change the trees
    for (;;) {
        int kind = -1;
        pthread_mutex_lock(&work_lock);
        while (kind < 0) {
            for (int k = 0; k < TREEGEN_KINDS && kind < 0; k++) if (atomic_load(&state[k]) == WANTED) kind = k;
            if (kind < 0) pthread_cond_wait(&work_ready, &work_lock);
        }
        pthread_mutex_unlock(&work_lock);
        bool ok = grow_kind(kind);
        if (!ok) LOG("[trees] could not grow %s, the game's own trees stay\n", treegen_names[kind]);
        atomic_store(&state[kind], ok ? GROWN_ALL : FAILED);
    }
    return NULL;
}
void remaster_variety_want(unsigned kinds) {
    bool any = false;
    for (int k = 0; k < TREEGEN_KINDS; k++) any |= (kinds >> k & 1) && atomic_load(&state[k]) == IDLE;
    if (!any) return;
    pthread_mutex_lock(&work_lock);
    if (!worker_started) {
        pthread_t t;
        worker_started = !pthread_create(&t, NULL, worker, NULL);
        if (worker_started) pthread_detach(t);
    }
    if (worker_started) for (int k = 0; k < TREEGEN_KINDS; k++) {
        int idle = IDLE;
        if (kinds >> k & 1) atomic_compare_exchange_strong(&state[k], &idle, WANTED);
    }
    pthread_cond_signal(&work_ready);
    pthread_mutex_unlock(&work_lock);
}
void remaster_variety_want_area(int area) {
    if (!atomic_load(&variety_enabled)) return;
    remaster_variety_want(remaster_variety_kinds(area));
}

TreegenResult *remaster_variety_take(int kind, bool *failed) {
    int now = atomic_load(&state[kind]);
    if (failed) *failed = now == FAILED;
    if (now != GROWN_ALL) return NULL;
    atomic_store(&state[kind], TAKEN);
    return grown[kind];
}
void remaster_variety_forget(int kind) {
    for (int v = 0; v < TREE_VARIANTS; v++) treegen_free(&grown[kind][v]);
    atomic_store(&state[kind], IDLE);
}
