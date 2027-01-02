#include "../runtime/remaster/remaster.h"
#include "../runtime/remaster/remaster_flowers.h"
#include "../runtime/remaster/remaster_flower_mesh.h"
#include "../runtime/remaster/remaster_particles.h"
#include "../runtime/remaster/remaster_tree_density.h"
#include "../runtime/remaster/remaster_tree_variety.h"
#include "../runtime/remaster/remaster_trees.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define set_env(k, v) _putenv_s((k), (v))
#else
#define set_env(k, v) setenv((k), (v), 1)
#endif

// Minimal deterministic stubs for remaster_particles.c external terrain/tree queries.
bool remaster_tree_ground(float x, float z, float *height, float normal[3]) {
    (void)x; (void)z;
    if (height) *height = 42.0f;
    if (normal) { normal[0] = 0.0f; normal[1] = 1.0f; normal[2] = 0.0f; }
    return true;
}
bool remaster_tree_patch(int gx, int gz, unsigned side, float *out) {
    (void)gx; (void)gz;
    for (unsigned i = 0; i < side * side; ++i) { out[2 * i] = 42.0f; out[2 * i + 1] = 0.0f; }
    return true;
}
size_t remaster_tree_nearby(const float eye[3], float radius, RemasterTreeSource *out, size_t max) {
    (void)eye; (void)radius; (void)out; (void)max;
    return 0;
}
const RemasterMesh *remaster_tree_mesh(const char *model) { (void)model; return NULL; }
const TreegenResult *remaster_tree_seeded(const char *model, float world[16]) { (void)model; (void)world; return NULL; }
int remaster_variety_kind(const char *name) { (void)name; return -1; }
int remaster_particles_amount(void) { return 100; }

static int g_failures;

#define CHECK(cond, msg, ...) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL [%s:%d]: " msg "\n", __FILE__, __LINE__, ##__VA_ARGS__); \
        g_failures++; \
    } \
} while (0)

static void test_procedural_meshes(void) {
    static const char *names[FLOWER_KIND_COUNT] = {"meadow", "garden", "stalk", "alpine"};
    for (int k = 0; k < FLOWER_KIND_COUNT; ++k) {
        for (unsigned lod = 0; lod < FLOWER_LOD_COUNT; ++lod) {
            const FlowerMesh *m = remaster_flower_mesh_get((FlowerKind)k, lod);
            CHECK(m != NULL, "mesh %s lod %u is NULL", names[k], lod);
            if (!m) continue;
            CHECK(m->vertex_count > 0 && m->index_count > 0, "mesh %s lod %u empty", names[k], lod);
            CHECK(m->index_count % 3 == 0, "mesh %s lod %u non-triangle index count %u", names[k], lod, m->index_count);
            uint32_t tris = m->index_count / 3;
            uint32_t budget = lod == 0 ? FLOWER_MAX_TRIS_LOD0 : FLOWER_MAX_TRIS_LOD1;
            CHECK(tris <= budget, "mesh %s lod %u tris %u exceeds budget %u", names[k], lod, tris, budget);
            CHECK(m->bound_height > 0.10f && m->bound_height <= 0.85f,
                  "mesh %s lod %u height %.3f out of range", names[k], lod, m->bound_height);
            CHECK(m->bound_radius > 0.05f && m->bound_radius <= 0.55f,
                  "mesh %s lod %u radius %.3f out of range", names[k], lod, m->bound_radius);

            bool has_stem = false, has_petal = false, has_center = false;
            for (uint32_t i = 0; i < m->vertex_count; ++i) {
                const FlowerVertex *v = &m->vertices[i];
                const float *f = &v->local_pos[0];
                for (int j = 0; j < 16; ++j)
                    CHECK(isfinite(f[j]), "mesh %s lod %u vert %u float %d not finite", names[k], lod, i, j);
                CHECK(v->local_pos[1] >= -0.05f && v->local_pos[1] <= 0.85f,
                      "mesh %s lod %u vert %u y=%.3f out of bounds", names[k], lod, i, v->local_pos[1]);
                CHECK(v->card[2] >= 0.0f && v->card[2] <= 1.0f,
                      "mesh %s lod %u vert %u tip=%.3f out of [0,1]", names[k], lod, i, v->card[2]);
                float nlen = sqrtf(v->outward[0] * v->outward[0] +
                                   v->outward[1] * v->outward[1] +
                                   v->outward[2] * v->outward[2]);
                CHECK(fabsf(nlen - 1.0f) < 1e-3f, "mesh %s lod %u vert %u non-unit normal %.4f", names[k], lod, i, nlen);
                CHECK(v->random_role[2] == 0.0f || v->random_role[2] == 2.0f,
                      "mesh %s lod %u vert %u unexpected role %.1f", names[k], lod, i, v->random_role[2]);
                if (v->card[3] == 0.0f) has_stem = true;
                else if (v->card[3] == 1.0f) has_petal = true;
                else if (v->card[3] == 2.0f) has_center = true;
            }
            CHECK(has_stem && has_petal && has_center,
                  "mesh %s lod %u missing parts (stem=%d petal=%d center=%d)", names[k], lod, has_stem, has_petal, has_center);

            for (uint32_t i = 0; i < m->index_count; ++i)
                CHECK(m->indices[i] < m->vertex_count, "mesh %s lod %u index %u out of range", names[k], lod, i);

            printf("  mesh %-6s LOD%u: %3u verts, %3u tris (budget <= %u), h=%.2fm r=%.2fm\n",
                   names[k], lod, m->vertex_count, tris, budget, m->bound_height, m->bound_radius);
        }
    }

    size_t mem = remaster_flower_mesh_memory_bytes();
    CHECK(mem > 0 && mem < 128u * 1024u, "total mesh memory %zu bytes exceeds 128 KiB", mem);
    printf("  total procedural flower mesh memory: %zu bytes (%.1f KiB)\n", mem, (double)mem / 1024.0);

    // Procedural petal atlas sanity check
    uint8_t *atlas = malloc(FLOWER_ATLAS_SIZE * FLOWER_ATLAS_SIZE * 4u);
    CHECK(atlas != NULL, "atlas alloc failed");
    if (atlas) {
        remaster_flower_atlas_generate(atlas, FLOWER_ATLAS_SIZE);
        unsigned opaque = 0, transparent = 0;
        for (unsigned i = 0; i < FLOWER_ATLAS_SIZE * FLOWER_ATLAS_SIZE; ++i) {
            uint8_t a = atlas[i * 4u + 3u];
            if (a > 200) opaque++;
            else if (a < 32) transparent++;
        }
        CHECK(opaque > 2000 && transparent > 2000,
              "atlas silhouette invalid (opaque=%u transparent=%u)", opaque, transparent);
        free(atlas);
    }
}

static void test_deterministic_variety(void) {
    for (int k = 0; k < FLOWER_KIND_COUNT; ++k) {
        unsigned pal_n = remaster_flower_palette_count((FlowerKind)k);
        CHECK(pal_n >= 3 && pal_n <= FLOWER_MAX_PALETTES, "kind %d palette count %u out of [3..5]", k, pal_n);
        for (unsigned p = 0; p < pal_n; ++p) {
            const FlowerPalette *pal = remaster_flower_palette_get((FlowerKind)k, p);
            for (int c = 0; c < 3; ++c) {
                CHECK(isfinite(pal->petal_base[c]) && pal->petal_base[c] >= 0.0f && pal->petal_base[c] <= 0.85f,
                      "kind %d pal %u petal_base[%d]=%.3f out of linear range", k, p, c, pal->petal_base[c]);
                CHECK(isfinite(pal->petal_tip[c]) && pal->petal_tip[c] >= 0.0f && pal->petal_tip[c] <= 0.85f,
                      "kind %d pal %u petal_tip[%d]=%.3f out of linear range", k, p, c, pal->petal_tip[c]);
                CHECK(isfinite(pal->center[c]) && pal->center[c] >= 0.0f && pal->center[c] <= 0.85f,
                      "kind %d pal %u center[%d]=%.3f out of linear range", k, p, c, pal->center[c]);
            }
            CHECK(pal->particle_color <= 3, "kind %d pal %u invalid particle_color %u", k, p, pal->particle_color);
        }

        // Bit-identical determinism for same world position
        FlowerVariant a, b;
        remaster_flower_variant((FlowerKind)k, 123.4f, 567.8f, 1, &a);
        remaster_flower_variant((FlowerKind)k, 123.4f, 567.8f, 1, &b);
        CHECK(memcmp(&a, &b, sizeof a) == 0, "kind %d variant not deterministic", k);

        // Variety across a meadow grid: multiple palettes, scales, yaws
        unsigned seen_pal = 0;
        float min_s = 10.f, max_s = 0.f;
        for (int gz = 0; gz < 10; ++gz) {
            for (int gx = 0; gx < 10; ++gx) {
                FlowerVariant v;
                remaster_flower_variant((FlowerKind)k, 100.f + (float)gx * 4.5f, 200.f + (float)gz * 4.5f, 1, &v);
                seen_pal |= 1u << v.palette_index;
                if (v.scale < min_s) min_s = v.scale;
                if (v.scale > max_s) max_s = v.scale;
            }
        }
        CHECK(seen_pal == ((1u << pal_n) - 1u), "kind %d did not exercise all %u palettes (mask=0x%x)", k, pal_n, seen_pal);
        CHECK(max_s - min_s > 0.25f, "kind %d scale range too narrow (%.3f..%.3f)", k, min_s, max_s);
    }

    CHECK(remaster_flower_kind_for_model("plants_flower04") == FLOWER_KIND_MEADOW, "flower04 -> meadow");
    CHECK(remaster_flower_kind_for_model("plants_gardenflower03") == FLOWER_KIND_GARDEN, "gardenflower03 -> garden");
    CHECK(remaster_flower_kind_for_model("plants_grass02") == FLOWER_KIND_STALK, "grass02 -> stalk");
    CHECK(remaster_flower_kind_for_model("plants_area04_flower01") == FLOWER_KIND_ALPINE, "area04_flower01 -> alpine");
}

static void test_decorative_only_matching_and_still(void) {
    size_t n = remaster_flower_catalog_count();
    CHECK(n == 38, "expected 38 decorative flower catalog entries, got %zu", n);
    for (size_t i = 0; i < n; ++i) {
        const char *m = remaster_flower_catalog_model(i);
        CHECK(m && remaster_flower_is_decorative_model(m), "catalog entry %zu should be decorative", i);
        // Ensure no pickup/item/collectible prefixes exist in the decorative catalog
        CHECK(strncmp(m, "item_", 5) != 0 && strstr(m, "pickup") == NULL && strstr(m, "herb") == NULL &&
              strstr(m, "berry") == NULL && strstr(m, "apricorn") == NULL,
              "catalog entry %s looks interactive/pickupable!", m);
    }

    // Reject interactive / collectible plants
    static const char *const pickups[] = {
        NULL, "", "item_apricorn", "item_medicinal_leek", "item_vivichoke",
        "item_hearty_grains", "item_pep_up_plant", "item_king_leaf",
        "plants_pickup_herb", "plants_tree01", "berry_oran"
    };
    for (size_t i = 0; i < sizeof pickups / sizeof pickups[0]; ++i) {
        CHECK(!remaster_flower_is_decorative_model(pickups[i]),
              "pickup/non-decorative model %s must be rejected", pickups[i] ? pickups[i] : "(null)");
    }

    // Positive known decorative matches
    bool shadow = true;
    CHECK(remaster_flower_candidate(0xa7e73766063e39b8ull, 0x950e8ee659dadf0eull, 312, &shadow) && !shadow,
          "plants_flower04 candidate failed");
    const char *m1 = remaster_flower_match(0xa7e73766063e39b8ull, 0x950e8ee659dadf0eull,
                                           0x801d364c659cb028ull, 312, false, 0);
    CHECK(m1 && !strcmp(m1, "plants_flower04"), "plants_flower04 match failed");

    // Vertex-disambiguated decorative flower
    const char *m2 = remaster_flower_match(0xa7e73766063e39b8ull, 0x950e8ee659dadf0eull,
                                           0x4f03e9eca757f6f6ull, 72, false, 0xa3fef96dedc75e1full);
    CHECK(m2 && !strcmp(m2, "plants_area04_flower01"), "plants_area04_flower01 match failed");

    // Negative: wrong index count, wrong albedo, wrong shader pair
    CHECK(remaster_flower_match(0xa7e73766063e39b8ull, 0x950e8ee659dadf0eull,
                                0x801d364c659cb028ull, 315, false, 0) == NULL, "wrong index count must fail");
    CHECK(remaster_flower_match(0xa7e73766063e39b8ull, 0x950e8ee659dadf0eull,
                                0x1111222233334444ull, 312, false, 0) == NULL, "unknown albedo must fail");
    CHECK(remaster_flower_match(0xa7e73766063e39b8ull, 0x950e8ee659dadf0eull,
                                0, 312, false, 0) == NULL, "zero albedo must fail");
    CHECK(!remaster_flower_candidate(0xdeadbeefull, 0xcafebabeull, 312, NULL), "unknown shader must fail");

    // Still mode: CEUS_REMASTER_STILL=1 freezes phase and wind cleanly at t = 0
    RemasterVegetation v = {0};
    RemasterGrass g = {0};
    v.time[0] = 42.5f; v.time[1] = 0.016f; v.time[2] = 1.0f; v.time[3] = 1.0f;
    g.time[2] = 1.0f; g.time[3] = 1.0f;
    g.wind[0] = 35.0f; g.wind[1] = 1.2f; g.wind[3] = 900.0f;
    g.blade_shade[3] = 3.14f; g.debug[1] = (float)((1 << 7) | (1 << 8));

    set_env("CEUS_REMASTER_STILL", "0");
    remaster_flower_frame(&v);
    remaster_flower_wind(&v, &g);
    CHECK(v.look[0][1] > 0.5f && v.look[0][3] > 1.0f, "normal mode should copy grass wind");

    set_env("CEUS_REMASTER_STILL", "1");
    v.time[0] = 42.5f; v.time[1] = 0.016f;
    remaster_flower_frame(&v);
    remaster_flower_wind(&v, &g);
    CHECK(v.time[0] == 0.0f && v.look[0][1] == 0.0f && v.look[0][3] == 0.0f,
          "CEUS_REMASTER_STILL=1 must freeze flower time/wind/phase at 0");
    set_env("CEUS_REMASTER_STILL", "0");
}

static void test_spot_pool_and_petal_spawning(void) {
    remaster_flowers_spots_clear();
    remaster_particles_set_flower_provider(NULL);

    float eye[3] = {100.0f, 44.0f, 200.0f};
    float out[PARTICLE_FLOWERS][4];
    bool used_recorded = true;

    // 1. With no recorded spots, particles must fall back to meadow heuristic.
    unsigned n_fallback = remaster_particles_resolve_flowers(1, eye, true, out, PARTICLE_FLOWERS, &used_recorded);
    CHECK(!used_recorded, "empty spot pool must use fallback");
    CHECK(n_fallback > 0, "fallback meadow sources should produce > 0 spots in Fieldlands");

    // 2. Record real flower spots (with a near-duplicate that should deduplicate).
    remaster_flowers_spots_begin_frame(1, 10);
    remaster_flowers_record_spot(1, 10, 102.0f, 42.0f, 201.0f, 1, FLOWER_KIND_MEADOW); // dist ~2.2m
    remaster_flowers_record_spot(1, 10, 102.3f, 42.0f, 201.2f, 2, FLOWER_KIND_MEADOW); // duplicate (<1.25m)
    remaster_flowers_record_spot(1, 10, 108.0f, 43.0f, 204.0f, 3, FLOWER_KIND_GARDEN); // dist ~8.9m
    remaster_flowers_record_spot(1, 10, 160.0f, 42.0f, 200.0f, 0, FLOWER_KIND_STALK);  // out of 28m range

    CHECK(remaster_flowers_spot_count() == 3, "expected 3 deduplicated spots, got %u", remaster_flowers_spot_count());

    unsigned n_real = remaster_particles_resolve_flowers(1, eye, true, out, PARTICLE_FLOWERS, &used_recorded);
    CHECK(used_recorded, "recorded flower spots must be preferred over fallback");
    CHECK(n_real == 2, "expected 2 in-range spots, got %u", n_real);
    // Nearest-first ordering: (102, 42.25, 201, color 2) then (108, 43.25, 204, color 3)
    CHECK(fabsf(out[0][0] - 102.0f) < 0.01f && fabsf(out[0][1] - 42.25f) < 0.01f && out[0][3] == 2.0f,
          "nearest flower spot mismatch: (%.2f, %.2f, %.2f, %.0f)", out[0][0], out[0][1], out[0][2], out[0][3]);
    CHECK(fabsf(out[1][0] - 108.0f) < 0.01f && fabsf(out[1][1] - 43.25f) < 0.01f && out[1][3] == 3.0f,
          "second flower spot mismatch: (%.2f, %.2f, %.2f, %.0f)", out[1][0], out[1][1], out[1][2], out[1][3]);

    // 3. Expiry after TTL (> 90 frames) restores fallback cleanly.
    remaster_flowers_spots_begin_frame(1, 150);
    CHECK(remaster_flowers_spot_count() == 0, "stale flower spots must expire");
    unsigned n_after = remaster_particles_resolve_flowers(1, eye, true, out, PARTICLE_FLOWERS, &used_recorded);
    CHECK(!used_recorded && n_after > 0, "after expiry, fallback should resume cleanly");

    // 4. Area change clears previous area's spots.
    remaster_flowers_record_spot(1, 151, 102.0f, 42.0f, 201.0f, 0, FLOWER_KIND_MEADOW);
    remaster_flowers_spots_begin_frame(2, 152);
    CHECK(remaster_flowers_spot_count() == 0, "area change must clear previous spots");
}

// Petals take their flower from a slot. While the camera walks past a row of flowers the pick changes order every few
// frames: a slot may only change flowers while faded out, and every flower in reach ends up with a slot.
static void test_petal_sources_stay(void) {
    float slot[PARTICLE_FLOWERS][4], was[PARTICLE_FLOWERS][4], pick[PARTICLE_FLOWERS][4];
    unsigned used = 0, moved = 0, jumped = 0;
    for (int t = 0; t < 60 * 20; t++) {
        float x = t * .05f;  // 3 m/s at 60 Hz
        unsigned n = 0;
        for (int i = 0; i < 40; i++) {
            float fx = (float)((i * 17) % 40) * 1.5f;  // (not in order)
            if (fabsf(fx - x) > 12.f) continue;
            unsigned k = n++;
            while (k && fabsf(pick[k - 1][0] - x) > fabsf(fx - x)) { memcpy(pick[k], pick[k - 1], sizeof *pick); k--; }
            pick[k][0] = fx; pick[k][1] = 1; pick[k][2] = 2; pick[k][3] = (float)(i & 3);
        }
        memcpy(was, slot, sizeof was);
        unsigned before = used;
        used = remaster_particles_place_flowers(slot, used, pick, n, 2.f / 60.f);
        for (unsigned i = 0; before && i < used; i++) {
            if (slot[i][0] == was[i][0]) continue;
            moved++;
            if (was[i][3] - floorf(was[i][3]) > .04f || slot[i][3] - floorf(slot[i][3]) > .04f) jumped++;
        }
        for (unsigned k = 0; t % 60 == 59 && k < n; k++) {
            bool has = fabsf(pick[k][0] - x) > 9.f;  // (just came into reach: still fading in)
            for (unsigned i = 0; i < used; i++) has |= slot[i][0] == pick[k][0];
            CHECK(has, "flower at %.1f has no slot", pick[k][0]);
        }
    }
    CHECK(used == PARTICLE_FLOWERS && moved > 20, "slots must follow the camera (%u used, %u moves)", used, moved);
    CHECK(!jumped, "%u petal sources changed flowers in plain view", jumped);
    for (int t = 0; t < 60; t++) used = remaster_particles_place_flowers(slot, used, NULL, 0, 2.f / 60.f);
    CHECK(!used, "no flowers left: no slots in use");
    CHECK(remaster_particles_clock_fade(0) == 0 && remaster_particles_clock_fade(8191.999f) < .01f &&
          remaster_particles_clock_fade(4000) == 1, "particles must be gone where the clock wraps");
}

int main(void) {
    test_petal_sources_stay();
    printf("Testing Ceus painted flowers (PR #97)...\n");
    test_procedural_meshes();
    test_deterministic_variety();
    test_decorative_only_matching_and_still();
    test_spot_pool_and_petal_spawning();
    if (g_failures) {
        fprintf(stderr, "FAILED with %d errors\n", g_failures);
        return 1;
    }
    printf("ALL FLOWER TESTS PASSED!\n");
    return 0;
}
