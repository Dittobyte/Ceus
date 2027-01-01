// The choice of seeded trees and their worker thread, outside the game.
// clang -O2 -std=gnu11 -march=x86-64-v3 -ffp-contract=off -Iruntime -o build/test_variety \
//   tools/test_remaster_variety.c runtime/remaster/remaster_tree_variety.c runtime/remaster/remaster_treegen*.c -lm -lpthread
#include "../runtime/remaster/remaster_tree_variety.h"
#include <assert.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

void rt_log(const char *format, ...) {
    va_list a;
    va_start(a, format);
    vprintf(format, a);
    va_end(a);
}
static double now(void) {
    struct timespec t;
    timespec_get(&t, TIME_UTC);
    return t.tv_sec * 1e3 + t.tv_nsec * 1e-6;
}
static void wait_ms(int ms) { nanosleep(&(struct timespec){ms / 1000, ms % 1000 * 1000000L}, NULL); }

enum { ROWS = 1000 };
static float world[2 * ROWS][16];
// One placement table as the game stores it: count at byte 32, matrices from byte 60.
static RemasterTreeMember member(const char *model, int first, int rows) {
    uint8_t *b = calloc(1, 84 + rows * 64);
    memcpy(b + 32, &(uint32_t){rows}, 4);
    memcpy(b + 60, world[first], rows * 64);
    return (RemasterTreeMember){"", model, b, 84 + rows * 64};
}
int main(void) {
    uint32_t seed = 1;
#define RANDOM(most) ((seed = seed * 1664525u + 1013904223u) >> 8) * ((most) / 16777216.f)
    for (int i = 0; i < 2 * ROWS; i++) {
        float *m = world[i];
        m[0] = m[5] = m[10] = .9f + RANDOM(.3f);
        m[12] = RANDOM(1000);
        m[13] = 40;
        m[14] = RANDOM(1000);
        m[15] = 1;
    }
    RemasterTreeMember list[3] = {member("plants_tree04", 0, ROWS), member("plants_tree02", ROWS, ROWS), member("plants_area02_tree04", 0, 10)};
    float special[3][4] = {{500, 40, 500, 0}, {200, 40, 800, 1}, {world[7][12] + 1, 40, world[7][14], 0}};
    RemasterTreeField field = {.members = list, .count = 3, .special = special, .specials = 3};
    double t = now();
    assert(remaster_variety_places(1, &field));
    printf("places: %.1f ms\n", now() - t);
    assert(remaster_variety_kinds(1) == (1u << TREEGEN_OAK | 1u << TREEGEN_BIRCH) && !remaster_variety_kinds(2));

    static RemasterTreePick a[ROWS], b[ROWS];
    unsigned counts[TREE_VARIANTS] = {0};
    remaster_variety_pick(1, TREEGEN_OAK, (const float (*)[16])world, ROWS, a);
    for (int i = 0; i < ROWS; i++) {  // one at a time and in any order: the same trees
        remaster_variety_pick(1, TREEGEN_OAK, (const float (*)[16])world[ROWS - 1 - i], 1, &b[ROWS - 1 - i]);
        assert(a[i].variant < TREE_VARIANTS && a[i].scale >= .3f && a[i].scale <= 1);
        counts[a[i].variant]++;
    }
    for (int i = 0; i < ROWS; i++) assert(a[i].variant == b[i].variant && a[i].scale == b[i].scale);
    assert(a[7].scale < 1);  // (stands one metre from a special tree)
    for (int i = 0; i < ROWS; i++) if (hypotf(world[i][12] - 200, world[i][14] - 800) < 45) assert(a[i].variant < 3);
    printf("oaks per variant:");
    for (int v = 0; v < TREE_VARIANTS; v++) { printf(" %u", counts[v]); assert(counts[v]); }
    puts("");
    remaster_variety_pick(4, TREEGEN_PINE, (const float (*)[16])world, ROWS, b);  // no table: no old trees
    for (int i = 0; i < ROWS; i++) assert(b[i].variant < 10 && b[i].scale == 1);
    list[0].size--;
    assert(!remaster_variety_places(1, &field) && !remaster_variety_kinds(1));

    // Every kind on the worker. The seed table must give the promised ages and widths.
    t = now();
    remaster_variety_want((1u << TREEGEN_KINDS) - 1);
    remaster_variety_want((1u << TREEGEN_KINDS) - 1);
    printf("asking: %.2f ms\n", now() - t);
    size_t bytes = 0;
    static const int first[4] = {0, 3, 10, TREE_VARIANTS};
    static const double oldest[3] = {.3, .75, 1.01}, youngest[3] = {0, .3, .75};
    for (int k = 0; k < TREEGEN_KINDS; k++) {
        TreegenResult *r;
        bool failed;
        while (!(r = remaster_variety_take(k, &failed))) { assert(!failed); wait_ms(1); }
        assert(!remaster_variety_take(k, &failed));
        printf("%-9s after %4.0f ms, reach", treegen_names[k], now() - t);
        for (int c = 0; c < 3; c++) for (int v = first[c]; v < first[c + 1]; v++) {
            bytes += r[v].model_size + r[v].shadow_size;
            assert(r[v].age >= youngest[c] && r[v].age < oldest[c]);
            printf(" %.2f", r[v].reach);
            assert(fabs(r[v].reach - remaster_variety_reach(k, v)) < .006);
        }
        puts("");
        remaster_variety_forget(k);
    }
    printf("all %d trees: %.0f ms on one thread, %.1f MB\n", TREEGEN_KINDS * TREE_VARIANTS, now() - t, bytes / 1048576.);
    // Disabled live-toggle gate: remaster_variety_want_area must not grow trees while disabled.
    remaster_variety_enable(false);
    assert(!remaster_variety_enabled());
    list[0].size++;
    assert(remaster_variety_places(1, &field));
    remaster_variety_want_area(1);
    wait_ms(20);
    assert(!remaster_variety_take(TREEGEN_OAK, NULL));
    remaster_variety_enable(true);
    assert(remaster_variety_enabled());
    remaster_variety_want_area(1);
    while (!remaster_variety_take(TREEGEN_OAK, NULL)) wait_ms(1);
    while (!remaster_variety_take(TREEGEN_BIRCH, NULL)) wait_ms(1);
    remaster_variety_forget(TREEGEN_OAK);
    remaster_variety_forget(TREEGEN_BIRCH);
    remaster_variety_clear();
    return 0;
}
