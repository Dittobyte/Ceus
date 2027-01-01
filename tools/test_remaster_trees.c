#include "../runtime/remaster/remaster_mesh.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>

static RemasterBatch batch;
int main(int argc, char **argv) {
    assert(argc > 1);
    for (int a = 1; a < argc; ++a) {
        FILE *f = fopen(argv[a], "rb");
        assert(f);
        fseek(f, 0, SEEK_END);
        size_t n = ftell(f);
        rewind(f);
        uint8_t *b = malloc(n + 2), *p = b + 1;
        assert(fread(p, 1, n, f) == n);
        fclose(f);
        RemasterMesh m;
        printf("%s", argv[a]);
        assert(remaster_mesh_read(&m, p, n));
        for (unsigned i = 0; i < m.count; ++i) {
            RemasterLevel l = m.lod[i];
            printf(" %u", (l.wood + l.core + l.spray) / 3);
        }
        puts("");
        size_t ix = m.lod[0].index - p;
        assert(!remaster_mesh_read(&m, p, n - 1) && !m.count);
        assert(!remaster_mesh_read(&m, p, n + 1));
        for (size_t k = 0; k < 32; ++k) assert(!remaster_mesh_read(&m, p, k));
        uint32_t high = UINT32_MAX;
        memcpy(p + ix, &high, 2);
        assert(!remaster_mesh_read(&m, p, n));
        memcpy(p + 16, &high, 4);
        assert(!remaster_mesh_read(&m, p, n));
        free(b);
    }
    static float world[CVM_MAX_WORLD][16];
    const float steps[] = {35,80,140,.10f};
    float eye[] = {0, 0, 0};
    for (int i = 0; i < CVM_MAX_WORLD; ++i) {
        float *m = world[i];
        m[0] = m[10] = 0;
        m[2] = -2; m[8] = 2; m[5] = 3; m[15] = 1; m[12] = 35;
    }
    assert(remaster_split(&batch, world, CVM_MAX_WORLD, eye, 4, false, steps));
    assert(batch.count[0] == CVM_MAX_WORLD && batch.count[1] == CVM_MAX_WORLD);
    assert(batch.world[0][3] == -.5f && batch.world[CVM_MAX_WORLD][3] == .5f);
    assert(world[0][3] == 0 && batch.world[0][2] == -2 && batch.world[0][5] == 3);
    assert(!remaster_split(&batch, world, CVM_MAX_WORLD+1, eye, 4, false, steps));
    for (int j = 0; j < 3; ++j) {
        world[0][12] = steps[j];
        assert(remaster_split(&batch, world, 1, eye, 4, true, steps));
        assert(batch.count[j+1] == 1 && !batch.count[j] && !batch.world[0][3]);
        world[0][12] *= .95f;
        assert(remaster_split(&batch, world, 1, eye, 4, false, steps));
        assert(batch.count[j] == 1 && !batch.count[j+1] && !batch.world[0][3]);
    }
    // Poison both slots at every representable distance on either side of
    // every edge. A counted but unwritten slot retains a NaN or a stale root.
    for (int j = 0; j < 3; ++j) for (int side = -1; side <= 1; side += 2) {
        float d = steps[j] * (1 + side * steps[3] * .5f);
        for (int i = 0; i < 64; ++i) d = nextafterf(d,-INFINITY);
        for (int i = 0; i <= 128; ++i, d = nextafterf(d,INFINITY)) {
            world[0][12] = d;
            memset(batch.world,0xff,128);
            assert(remaster_split(&batch, world, 1, eye, 4, false, steps));
            unsigned n = 0;
            for (int k = 0; k < 4; ++k) {
                assert(batch.first[k] == n);
                n += batch.count[k];
            }
            assert(n == 1 || n == 2);
            for (unsigned k = 0; k < n; ++k) {
                assert(batch.world[k][12] == d && batch.world[k][5] == 3);
                assert(fabsf(batch.world[k][3]) < 1);
            }
            if (n == 2) assert(batch.world[1][3] > 0 && batch.world[0][3] == -batch.world[1][3]);
            else assert(batch.world[0][3] == 0);
        }
    }
    for (int tree = 0; tree <= 1; ++tree) {
        RemasterWarmup w = {0};
        unsigned a = tree ? 0 : 2, b = tree ? 1 : 2;
        // Main depth compiles first, then colour, then a separate shadow.
        for (int i = 0; i < 4; ++i) {
            remaster_warm_frame(&w,true,tree);
            bool ready = i >= 2;
            assert(remaster_warm_draw(&w,a,2,true) == ready);
            assert(remaster_warm_draw(&w,b,2,true) == ready);
            assert(remaster_warm_draw(&w,a,0,true) == ready);
            assert(remaster_warm_draw(&w,b,0,i > 0) == ready);
            assert(remaster_warm_draw(&w,a,1,i > 1) == (i == 3));
            assert(remaster_warm_draw(&w,b,1,i > 1) == (i == 3));
        }
        remaster_warm_frame(&w,true,tree);
        assert(!remaster_warm_draw(&w,a,2,false));
        assert(!remaster_warm_draw(&w,b,0,true));
        assert(remaster_warm_draw(&w,b,1,true));
        remaster_warm_frame(&w,false,tree);
        assert(w.known == 0 && w.ready == 0);
    }
    // A single source part can carry the complete tree, even in shadow.
    RemasterWarmup single = {0};
    assert(!remaster_warm_draw(&single, 2, 0, true));
    assert(!remaster_warm_draw(&single, 2, 1, true));
    remaster_warm_frame(&single, true, true);
    assert(remaster_warm_draw(&single, 2, 0, true));
    assert(remaster_warm_draw(&single, 2, 1, true));
    RemasterWarmup late = {0};
    assert(!remaster_warm_draw(&late,2,0,true));
    remaster_warm_frame(&late,true,false);
    assert(remaster_warm_draw(&late,2,0,true));
    assert(!remaster_warm_draw(&late,2,2,true));
    assert(!remaster_warm_draw(&late,2,0,true));
    remaster_warm_frame(&late,true,false);
    assert(remaster_warm_draw(&late,2,2,true));
    assert(remaster_warm_draw(&late,2,0,true));
    world[0][12] = NAN;
    assert(!remaster_split(&batch, world, 1, eye, 4, false, steps));
    assert(remaster_detail_lod(eye, (float[]){0,8},3)==1);
    assert(remaster_detail_lod(eye, (float[]){18,0},3)==2);
    assert(remaster_detail_lod(eye, (float[]){18,0},1)==0);
    puts("mesh checks passed");
}
