// Standalone tests for the procedural plants. Compile with remaster_undergrowth.c.
#include "remaster_undergrowth.h"
#include "remaster_tree_density.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static RemasterUndergrowth before, after;
static RemasterGrass g = {.time={0,0,1,1}, .eye={400,1.5f,387,21}, .shape={0,0,32,0}};
static int ground, trees = 5, offset;
static uint64_t revision = 1;
static uint8_t cover = 255;

size_t remaster_tree_nearby(const float eye[3], float radius, RemasterTreeSource *out, size_t cap) {
    assert(radius >= 34 && cap >= (size_t)trees && eye == g.eye);
    for (int i = 0; i < trees; ++i) {
        out[i].id = 13+i+offset;
        out[i].world[12] = trees == 512 ? 400 : 400 + 9*(i%3 - 1);
        out[i].world[14] = trees == 512 ? (i < 256 ? 410 : 391) : 400 + 9*(i/3);
    }
    return trees;
}

uint64_t remaster_tree_grass(int area, uint64_t previous, uint8_t *bits, float *extent) {
    assert(area == 1);
    *extent = 1.f;
    if (previous != revision) {
        memset(bits, cover, 1024*1024/8);
        memset(bits+1024*1024/8, 0, 1024*1024/8);
        if (ground == 4) {
            // Grass on one side of the trunk at (391, 400).
            unsigned cell = 390 + 400*1024;
            bits[cell / 8] |= 1u << (cell % 8);
        }
    }
    return revision;
}

bool remaster_tree_ground(float x, float z, float *y, float n[3]) {
    *y = 0;
    n[0] = n[2] = 0;
    n[1] = ground == 2 ? .86f : 1.f;
    return ground == 0 || ground == 4 || (ground == 3 && x < 400 && z > 400);
}

static void check_growth(int radius) {
    remaster_undergrowth(&before,&g,NULL,0,radius);
    assert(before.count == 0);
    for (int amount=5; amount<=200; amount+=5) {
        remaster_undergrowth(&after,&g,NULL,amount,radius);
        assert(after.count >= before.count);
        for (int k=0; k<UNDERGROWTH_TYPES; ++k) {
            unsigned j = after.first[k];
            for (unsigned i=before.first[k]; i<before.first[k+1]; ++i) {
                while (j<after.first[k+1] && memcmp(before.world[i],after.world[j],64)) ++j;
                assert(j < after.first[k+1]);
                ++j;
            }
        }
        for (unsigned i=0; i<after.count; ++i) {
            const float *m = after.world[i];
            float best = 9999;
            for (int j=0; j<trees; ++j) {
                float x = 400 + 9*(j%3 - 1), z = 400 + 9*(j/3);
                best = fminf(best,hypotf(x-m[12],z-m[14]));
            }
            assert(best <= radius && isfinite(m[5]) && m[3] > 0 && m[3] <= 1);
        }
        before = after;
    }
    assert(before.count > 0);
}

static void check_inner(void) {
    // Counts per model and sums of coordinates from the old 6 m run.
    // Outer roots may not fall inside any of the five original circles.
    const unsigned expected[8] = {3,4,2,8,8,52,28,57};
    double sum_x = 0, sum_z = 0;
    remaster_undergrowth(&before,&g,NULL,100,12);
    assert(before.count > 162);
    for (unsigned k=0; k<8; ++k) {
        unsigned count = 0;
        for (unsigned i=before.first[k]; i<before.first[k+1]; ++i) {
            const float *m = before.world[i];
            float d = 999;
            for (int j=0; j<5; ++j)
                d = fminf(d,hypotf(m[12]-(400+9*(j%3-1)),m[14]-(400+9*(j/3))));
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
    assert(fabs(sum_x-64473.949066) < .01 && fabs(sum_z-65549.862488) < .01);
}

static void check_scatter(void) {
    unsigned inner = 0, rim = 0, far = 0;
    trees = 1;
    for (offset=0; offset<1000; ++offset) {
        remaster_undergrowth(&before,&g,NULL,100,12);
        for (unsigned i=0; i<before.count; ++i) {
            float d = hypotf(before.world[i][12]-391,before.world[i][14]-400);
            if (d <= 6) ++inner;
            else if (d < 6.6f) ++rim;
            else if (d > 11.4f) ++far;
        }
    }
    float ratio = rim/(inner*.21f);
    assert(ratio > .35f && ratio < .40f && far < rim/6);
    offset = 0;
    // Late, near roots replace far ones even when a synthetic stand overflows.
    trees = 512;
    remaster_undergrowth(&before,&g,NULL,200,12);
    assert(before.count == UNDERGROWTH_CAP && before.first[8] == UNDERGROWTH_CAP);
    for (unsigned i=0; i<before.count; ++i)
        assert(hypotf(before.world[i][12]-400,before.world[i][14]-387) < 7);
    trees = 5;
}

int main(void) {
    check_inner();
    check_scatter();
    for (int r=2; r<=20; ++r) check_growth(r);
    remaster_undergrowth(&before,&g,NULL,100,12);
    assert(before.count > 0);
    float root[3];
    memcpy(root,before.world[0]+12,sizeof root);
    memcpy(g.body[0],root,sizeof root);
    g.body[0][3] = .7f;
    remaster_undergrowth(&after,&g,NULL,100,12);
    assert(after.count < before.count);
    for (unsigned i=0; i<after.count; ++i) assert(memcmp(after.world[i]+12,root,sizeof root));
    g.body[0][3] = 0;
    remaster_undergrowth(&after,&g,NULL,100,12);
    assert(after.count == before.count && !memcmp(before.world,after.world,after.count*64));
    // A tall shrub three meters in front of a small actor should clear
    // the sightline even though their footprints do not overlap.
    assert(before.first[3] > 0);
    float dx = root[0]-g.eye[0], dz = root[2]-g.eye[2];
    float k = 3.f/hypotf(dx,dz);
    g.body[0][0] = root[0]+k*dx;
    g.body[0][1] = -.18f;
    g.body[0][2] = root[2]+k*dz;
    g.body[0][3] = .8f;
    remaster_undergrowth(&after,&g,NULL,100,12);
    for (unsigned i=0; i<after.count; ++i)
        if (!memcmp(after.world[i]+12,root,sizeof root)) assert(after.world[i][3] < .25f);
    g.body[0][3] = 0;
    ground = 3;
    remaster_undergrowth(&after,&g,NULL,100,12);
    assert(after.count && after.count < before.count);
    for (unsigned i=0; i<after.count; ++i)
        assert(after.world[i][12] < 400 && after.world[i][14] > 400);
    for (ground=1; ground<=2; ground++) {
        remaster_undergrowth(&after,&g,NULL,100,12);
        assert(!after.count);
    }
    ground = 0;
    cover = 0;
    ++revision;
    remaster_undergrowth(&after,&g,NULL,100,12);
    assert(!after.count);
    ground = 4;
    trees = 1;
    ++revision;
    remaster_undergrowth(&after,&g,NULL,100,12);
    assert(after.count > 0);
    bool found = false;
    for (unsigned i = 0; i < after.count; ++i) {
        float x = after.world[i][12], z = after.world[i][14];
        assert((int)(x*1024/1025) == 390 && (int)(z*1024/1025) == 400);
        if (fabsf(hypotf(x-391,z-400)-.64f) < .001f) found = true;
    }
    assert(found);
    ground = 0;
    cover = 255;
    ++revision;
    trees = 0;
    remaster_undergrowth(&after,&g,NULL,100,12);
    assert(!after.count);
    trees = 5;
    g.time[2] = 5;
    remaster_undergrowth(&after,&g,NULL,100,12);
    assert(!after.count);
    puts("Undergrowth checks passed");
}

