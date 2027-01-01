// Standalone tests for the procedural plants and bushes. Compile with remaster_undergrowth.c.
#include "remaster_undergrowth.h"
#include "remaster_tree_density.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static RemasterUndergrowth before, after;
static RemasterGrass g = {.time={0,0,1,1}, .eye={400,1.5f,387,21}, .shape={0,0,32,0}};
static int ground, trees = 5, boulders, offset;
static uint64_t revision = 1;
static uint8_t cover = 255;
static bool mask_enabled = true;
static bool mask_zones;
static int reject_x = -1, reject_z = -1;

static void set_env_var(const char *k, const char *v) {
#ifdef _WIN32
    _putenv_s(k, v ? v : "");
#else
    if (v) setenv(k, v, 1);
    else unsetenv(k);
#endif
}

size_t remaster_tree_nearby(const float eye[3], float radius, RemasterTreeSource *out, size_t cap) {
    assert(radius >= 34 && cap >= (size_t)trees && eye == g.eye);
    for (int i = 0; i < trees; ++i) {
        memset(&out[i], 0, sizeof out[i]);
        out[i].id = 13 + i + offset;
        out[i].world[12] = trees == 512 ? 400 : 400 + 9*(i%3 - 1);
        out[i].world[14] = trees == 512 ? (i < 256 ? 410 : 391) : 400 + 9*(i/3);
        out[i].world[15] = 1.f;
    }
    return trees;
}

size_t remaster_debris_nearby(const float eye[3], float radius, RemasterTreeSource *out,
                              size_t cap, int percent) {
    (void)eye; (void)radius; (void)percent;
    static const char *const models[3] = {"rock_flat_0", "stones_1", "log_short_0"};
    static const float pos[3][2] = {{395.f, 396.f}, {404.f, 398.f}, {400.f, 405.f}};
    size_t n = (size_t)boulders < cap ? (size_t)boulders : cap;
    for (size_t i = 0; i < n; ++i) {
        memset(&out[i], 0, sizeof out[i]);
        out[i].id = 9001u + i;
        snprintf(out[i].model, sizeof out[i].model, "%s", models[i % 3]);
        out[i].world[0] = out[i].world[5] = out[i].world[10] = out[i].world[15] = 1.f;
        out[i].world[12] = pos[i % 3][0];
        out[i].world[14] = pos[i % 3][1];
    }
    return n;
}

static bool in_path_zone(int x, int z) {
    (void)z;
    return x >= 398 && x <= 403;
}
static bool in_hiding_zone(int x, int z) {
    return x >= 389 && x <= 395 && z >= 398 && z <= 404;
}
static bool in_protected_zone(int x, int z) {
    return x >= 407 && x <= 411 && z >= 398 && z <= 403;
}

uint64_t remaster_tree_grass(int area, uint64_t previous, uint8_t *bits, float *extent) {
    if (area < 1 || area > 6 || !mask_enabled) return 0;
    *extent = 1.f;
    if (previous != revision) {
        memset(bits, cover, 1024*1024/8);
        memset(bits + 1024*1024/8, 0, 1024*1024/8);
        memset(bits + 2 * (1024*1024/8), 255, 1024*1024/8);
        if (ground == 4) {
            // Grass on one side of the trunk at (391, 400).
            unsigned cell = 390 + 400*1024;
            bits[cell / 8] |= 1u << (cell % 8);
        }
        if (mask_zones) {
            // Clear paths, hiding grass and protected sites from plane 0; mark hiding in plane 1.
            for (int z = 385; z <= 415; ++z) {
                for (int x = 385; x <= 415; ++x) {
                    unsigned cell = (unsigned)x + 1024u * (unsigned)z;
                    if (in_path_zone(x, z) || in_protected_zone(x, z) || in_hiding_zone(x, z))
                        bits[2 * (1024*1024/8) + cell / 8] &= (uint8_t)~(1u << (cell % 8));
                    if (in_path_zone(x, z) || in_protected_zone(x, z)) {
                        bits[cell / 8] &= (uint8_t)~(1u << (cell % 8));
                    } else if (in_hiding_zone(x, z)) {
                        bits[cell / 8] &= (uint8_t)~(1u << (cell % 8));
                        bits[1024*1024/8 + cell / 8] |= (uint8_t)(1u << (cell % 8));
                    }
                }
            }
        }
    }
    return revision;
}

bool remaster_tree_ground(float x, float z, float *y, float n[3]) {
    if ((int)(x*1024/1025) == reject_x && (int)(z*1024/1025) == reject_z) return false;
    *y = 0;
    n[0] = n[2] = 0;
    n[1] = ground == 2 ? .70f : (ground == 5 ? .80f : ground == 6 ? .799f : 1.f);
    return ground == 0 || ground == 4 || ground == 5 || ground == 6 || (ground == 3 && x < 400 && z > 400);
}

static unsigned bush_count(const RemasterUndergrowth *u) {
    return u->first[UNDERGROWTH_TYPES] - u->first[UNDERGROWTH_BUSH_FIRST];
}

static void check_growth(int radius) {
    remaster_undergrowth(&before, &g, NULL, 0, radius);
    assert(before.count == 0);
    for (int amount = 5; amount <= 200; amount += 5) {
        remaster_undergrowth(&after, &g, NULL, amount, radius);
        assert(after.count >= before.count);
        for (int k = 0; k < UNDERGROWTH_TYPES; ++k) {
            unsigned j = after.first[k];
            for (unsigned i = before.first[k]; i < before.first[k + 1]; ++i) {
                while (j < after.first[k + 1] && memcmp(before.world[i], after.world[j], 64)) ++j;
                assert(j < after.first[k + 1]);
                ++j;
            }
        }
        for (unsigned i = 0; i < after.count; ++i) {
            const float *m = after.world[i];
            float best = 9999;
            for (int j = 0; j < trees; ++j) {
                float x = 400 + 9*(j%3 - 1), z = 400 + 9*(j/3);
                best = fminf(best, hypotf(x - m[12], z - m[14]));
            }
            assert(best <= radius + 1e-4f && isfinite(m[5]) && m[3] > 0 && m[3] <= 1);
        }
        before = after;
    }
    assert(before.count > 0 && bush_count(&before) > 0);
}

static void check_inner(void) {
    // Counts per model and sums of coordinates from the old 6 m run (types 0..7).
    // Outer roots may not fall inside any of the five original circles.
    const unsigned expected[8] = {3, 4, 2, 8, 8, 52, 28, 57};
    double sum_x = 0, sum_z = 0;
    remaster_undergrowth(&before, &g, NULL, 100, 12);
    assert(before.first[8] > 162);
    assert(bush_count(&before) > 0);
    for (unsigned k = 0; k < 8; ++k) {
        unsigned count = 0;
        for (unsigned i = before.first[k]; i < before.first[k + 1]; ++i) {
            const float *m = before.world[i];
            float d = 999;
            for (int j = 0; j < 5; ++j)
                d = fminf(d, hypotf(m[12] - (400 + 9*(j%3 - 1)), m[14] - (400 + 9*(j/3))));
            if (d > 6) {
                assert(d <= 12 && k >= 3 && k != 4);
                continue;
            }
            ++count;
            sum_x += m[12];
            sum_z += m[14];
        }
        assert(count == expected[k]);
    }
    assert(fabs(sum_x - 64473.949066) < .01 && fabs(sum_z - 65549.862488) < .01);
    // Verify bush matrices carry valid tone in (0, 1) and reasonable heights.
    for (unsigned i = before.first[UNDERGROWTH_BUSH_FIRST]; i < before.first[UNDERGROWTH_TYPES]; ++i) {
        const float *m = before.world[i];
        assert(m[5] >= .45f && m[5] <= .85f);
        assert(m[7] >= 0.01f && m[7] <= 0.99f);
    }
}

static void check_scatter(void) {
    unsigned inner = 0, rim = 0, far = 0, bushes = 0;
    trees = 1;
    for (offset = 0; offset < 1000; ++offset) {
        remaster_undergrowth(&before, &g, NULL, 100, 12);
        for (unsigned i = 0; i < before.first[8]; ++i) {
            float d = hypotf(before.world[i][12] - 391, before.world[i][14] - 400);
            if (d <= 6) ++inner;
            else if (d < 6.6f) ++rim;
            else if (d > 11.4f) ++far;
        }
        bushes += bush_count(&before);
    }
    float ratio = rim / (inner * .21f);
    assert(ratio > .35f && ratio < .40f && far < rim / 6);
    assert(bushes > 2000);
    offset = 0;
    // Late, near roots replace far ones even when a synthetic stand overflows.
    trees = 512;
    remaster_undergrowth(&before, &g, NULL, 200, 12);
    assert(before.count == UNDERGROWTH_CAP && before.first[UNDERGROWTH_TYPES] == UNDERGROWTH_CAP);
    for (unsigned i = 0; i < before.count; ++i)
        assert(hypotf(before.world[i][12] - 400, before.world[i][14] - 387) < 7);
    trees = 5;
}

static void check_all_six_areas(void) {
    // All 6 outdoor areas (1..6: Fieldlands, Mirelands, Coastlands, Highlands, Icelands, Village)
    // must generate painterly bushes when enabled.
    for (int area = 1; area <= 6; ++area) {
        g.time[2] = (float)area;
        ++revision;
        remaster_undergrowth(&after, &g, NULL, 100, 12);
        assert(bush_count(&after) > 0);
        if (area >= 4) {
            // Areas 4..6 emit biome bushes without meadow herbs.
            assert(after.first[8] == 0 && after.count == bush_count(&after));
        } else {
            assert(after.first[8] > 0);
        }
    }
    // Never spawn against an absent or stale mask during field changes.
    mask_enabled = false;
    for (int area = 1; area <= 6; ++area) {
        g.time[2] = (float)area;
        remaster_undergrowth(&after, &g, NULL, 100, 12);
        assert(after.count == 0);
    }
    mask_enabled = true;

    // Unsupported areas (0 and 7) produce nothing.
    g.time[2] = 0;
    remaster_undergrowth(&after, &g, NULL, 100, 12);
    assert(after.count == 0);
    g.time[2] = 7;
    remaster_undergrowth(&after, &g, NULL, 100, 12);
    assert(after.count == 0);
    g.time[2] = 1;
    ++revision;
}

static void check_boulder_bushes(void) {
    trees = 0;
    boulders = 1;
    for (int area = 1; area <= 6; ++area) {
        g.time[2] = (float)area;
        ++revision;
        remaster_undergrowth(&after, &g, NULL, 200, 12);
        assert(after.count >= 2 && after.count <= 3 && after.count == bush_count(&after));
        for (unsigned i = 0; i < after.count; ++i) {
            float d = hypotf(after.world[i][12] - 395.f, after.world[i][14] - 396.f);
            assert(d >= 2.999f && d <= 9.001f);
        }
    }
    boulders = 0;
    trees = 5;
    g.time[2] = 1;
    ++revision;
}

static void check_mask_exclusions(void) {
    // Verify ZERO bushes land in or spill onto paths, hiding grass, or protected cells
    // across all 6 areas, with both trees and boulders active.
    boulders = 3;
    mask_zones = true;
    for (int area = 1; area <= 6; ++area) {
        g.time[2] = (float)area;
        ++revision;
        remaster_undergrowth(&after, &g, NULL, 200, 12);
        for (unsigned i = after.first[UNDERGROWTH_BUSH_FIRST]; i < after.first[UNDERGROWTH_TYPES]; ++i) {
            float x = after.world[i][12], z = after.world[i][14];
            for (int u = -1; u <= 1; ++u) for (int v = -1; v <= 1; ++v) {
                int cx = (int)((x + u*.78f) * (1024.f / 1025.f));
                int cz = (int)((z + v*.78f) * (1024.f / 1025.f));
                assert(!in_path_zone(cx, cz));
                assert(!in_hiding_zone(cx, cz));
                assert(!in_protected_zone(cx, cz));
            }
        }
    }
    mask_zones = false;
    boulders = 0;
    g.time[2] = 1;
    ++revision;
}

static void check_trunk_edge(void) {
    trees = 1;
    offset = 1;
    remaster_undergrowth(&before, &g, NULL, 200, 12);
    assert(bush_count(&before) >= 2 && bush_count(&before) <= 3);
    for (unsigned i = before.first[8]; i < before.count; ++i) {
        float d = hypotf(before.world[i][12] - 391, before.world[i][14] - 400);
        assert(d >= 1.799f && d <= 4.501f);
    }
    // Reject a cell grazed by the lead shrub but containing no cluster root.
    const float *lead = before.world[before.first[8]];
    int x = (int)(lead[12]*1024/1025), z = (int)(lead[14]*1024/1025);
    bool tested = false;
    for (int side = 0; side < 4 && !tested; ++side) {
        float step = side & 1 ? .5f : -.5f;
        reject_x = (int)((lead[12] + (side < 2 ? step : 0))*1024/1025);
        reject_z = (int)((lead[14] + (side < 2 ? 0 : step))*1024/1025);
        if (reject_x == x && reject_z == z) continue;
        unsigned k = before.first[8];
        for (; k < before.count; ++k) {
            if ((int)(before.world[k][12]*1024/1025) == reject_x &&
                (int)(before.world[k][14]*1024/1025) == reject_z) break;
        }
        if (k != before.count) continue;
        remaster_undergrowth(&after, &g, NULL, 200, 12);
        assert(bush_count(&after) == bush_count(&before));
        assert(!memcmp(lead, after.world[after.first[8]], bush_count(&after)*sizeof after.world[0]));
        tested = true;
    }
    assert(tested);
    reject_x = x;
    reject_z = z;
    remaster_undergrowth(&after, &g, NULL, 200, 12);
    for (unsigned i = after.first[8]; i < after.count; ++i)
        assert((int)(after.world[i][12]*1024/1025) != x || (int)(after.world[i][14]*1024/1025) != z);
    reject_x = reject_z = -1;
    offset = 0;
    trees = 5;
}

static void check_bushes_toggle(void) {
    // CEUS_UNDERGROWTH_BUSHES=0 must disable all bushes in all 6 areas while preserving
    // original woodland herbs in areas 1..3.
    set_env_var("CEUS_UNDERGROWTH_BUSHES", "0");
    assert(remaster_undergrowth_bushes_enabled() == 0);
    g.time[2] = 1;
    ++revision;
    remaster_undergrowth(&after, &g, NULL, 100, 12);
    assert(bush_count(&after) == 0 && after.first[8] > 162 && after.count == after.first[8]);
    for (int area = 4; area <= 6; ++area) {
        g.time[2] = (float)area;
        ++revision;
        remaster_undergrowth(&after, &g, NULL, 100, 12);
        assert(after.count == 0);
    }
    // Compare override can force bushes back on even if env is 0.
    remaster_undergrowth_bushes_override(1);
    assert(remaster_undergrowth_bushes_enabled() == 1);
    g.time[2] = 5;
    ++revision;
    remaster_undergrowth(&after, &g, NULL, 100, 12);
    assert(bush_count(&after) > 0);
    remaster_undergrowth_bushes_override(-1);
    set_env_var("CEUS_UNDERGROWTH_BUSHES", "1");
    assert(remaster_undergrowth_bushes_enabled() == 1);
    g.time[2] = 1;
    ++revision;
}

int main(void) {
    set_env_var("CEUS_UNDERGROWTH_BUSHES", "1");
    check_inner();
    check_scatter();
    for (int r = 2; r <= 20; ++r) check_growth(r);
    check_all_six_areas();
    check_boulder_bushes();
    check_mask_exclusions();
    check_trunk_edge();
    check_bushes_toggle();

    // Actor footprint and sightline clearance for both herbs and lush bushes.
    remaster_undergrowth(&before, &g, NULL, 100, 12);
    assert(before.count > 0 && bush_count(&before) > 0);
    float root[3];
    memcpy(root, before.world[0] + 12, sizeof root);
    memcpy(g.body[0], root, sizeof root);
    g.body[0][3] = .7f;
    remaster_undergrowth(&after, &g, NULL, 100, 12);
    assert(after.count < before.count);
    for (unsigned i = 0; i < after.count; ++i) assert(memcmp(after.world[i] + 12, root, sizeof root));
    g.body[0][3] = 0;
    remaster_undergrowth(&after, &g, NULL, 100, 12);
    assert(after.count == before.count && !memcmp(before.world, after.world, after.count * 64));

    // A tall shrub three meters in front of a small actor should clear
    // the sightline even though their footprints do not overlap.
    assert(before.first[3] > 0);
    float dx = root[0] - g.eye[0], dz = root[2] - g.eye[2];
    float k = 3.f / hypotf(dx, dz);
    g.body[0][0] = root[0] + k*dx;
    g.body[0][1] = -.18f;
    g.body[0][2] = root[2] + k*dz;
    g.body[0][3] = .8f;
    remaster_undergrowth(&after, &g, NULL, 100, 12);
    for (unsigned i = 0; i < after.count; ++i)
        if (!memcmp(after.world[i] + 12, root, sizeof root)) assert(after.world[i][3] < .25f);

    // Same sightline clearance check on a lush bush.
    float bush_root[3];
    memcpy(bush_root, before.world[before.first[UNDERGROWTH_BUSH_FIRST]] + 12, sizeof bush_root);
    dx = bush_root[0] - g.eye[0];
    dz = bush_root[2] - g.eye[2];
    k = 3.f / hypotf(dx, dz);
    g.body[0][0] = bush_root[0] + k*dx;
    g.body[0][1] = -.18f;
    g.body[0][2] = bush_root[2] + k*dz;
    g.body[0][3] = .8f;
    remaster_undergrowth(&after, &g, NULL, 100, 12);
    for (unsigned i = after.first[UNDERGROWTH_BUSH_FIRST]; i < after.first[UNDERGROWTH_TYPES]; ++i)
        if (!memcmp(after.world[i] + 12, bush_root, sizeof bush_root)) assert(after.world[i][3] < .35f);
    g.body[0][3] = 0;

    ground = 3;
    remaster_undergrowth(&after, &g, NULL, 100, 12);
    assert(after.count && after.count < before.count);
    for (unsigned i = 0; i < after.count; ++i)
        assert(after.world[i][12] < 400 && after.world[i][14] > 400);
    for (ground = 1; ground <= 2; ground++) {
        remaster_undergrowth(&after, &g, NULL, 100, 12);
        assert(!after.count);
    }
    // Gentle hillsides (n.y = 0.80) receive bushes while keeping herbs flat-sloped.
    ground = 5;
    remaster_undergrowth(&after, &g, NULL, 100, 12);
    assert(bush_count(&after) > 0 && after.first[8] == 0);
    ground = 6;
    remaster_undergrowth(&after, &g, NULL, 100, 12);
    assert(!after.count);
    ground = 0;
    cover = 0;
    ++revision;
    remaster_undergrowth(&after, &g, NULL, 100, 12);
    assert(!after.count);
    ground = 4;
    trees = 1;
    ++revision;
    remaster_undergrowth(&after, &g, NULL, 100, 12);
    assert(after.count > 0);
    bool found = false;
    for (unsigned i = 0; i < after.count; ++i) {
        float x = after.world[i][12], z = after.world[i][14];
        assert((int)(x * 1024 / 1025) == 390 && (int)(z * 1024 / 1025) == 400);
        if (fabsf(hypotf(x - 391, z - 400) - .64f) < .001f) found = true;
    }
    assert(found);
    ground = 0;
    cover = 255;
    ++revision;
    trees = 0;
    boulders = 0;
    remaster_undergrowth(&after, &g, NULL, 100, 12);
    assert(!after.count);
    puts("Undergrowth checks passed");
}
