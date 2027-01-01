// Standalone C11 unit test and microbenchmark for runtime/nvn/vulkan/exec_perf.h.
// Build & run:
//   clang -std=c11 -O2 -Wall -Wextra -Werror -Iruntime/nvn/vulkan tools/test_vk_exec_perf.c -o test_vk_exec_perf.exe && ./test_vk_exec_perf.exe
#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "exec_perf.h"

static uint64_t rng_state = 0x9E3779B97F4A7C15ull;
static uint64_t rng_next(void) {
    uint64_t x = rng_state;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    rng_state = x;
    return x * 0x2545F4914F6CDD1Dull;
}

static uint64_t oracle_ns_to_gpu_ticks(uint64_t ns) {
    return (uint64_t)((unsigned __int128)ns * 384u / 625u);
}

static double now_sec(void) {
    struct timespec ts;
    timespec_get(&ts, TIME_UTC);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static void test_mode_parse(void) {
    assert(VK_PERF_GCOPY_RANGE_DEFAULT == VK_PERF_OFF);
    assert(VK_PERF_FRAG_SKIP_DEFAULT == VK_PERF_ON);
    assert(VK_PERF_BIND_FILTER_DEFAULT == VK_PERF_ON);
    assert(VK_PERF_DRAWCUT_DEFAULT == VK_PERF_ON);
    assert(vk_perf_parse_mode(NULL, VK_PERF_GCOPY_RANGE_DEFAULT) == VK_PERF_OFF);
    assert(vk_perf_parse_mode(NULL, VK_PERF_ON) == VK_PERF_ON);
    assert(vk_perf_parse_mode("", VK_PERF_OFF) == VK_PERF_OFF);
    assert(vk_perf_parse_mode("0", VK_PERF_ON) == VK_PERF_OFF);
    assert(vk_perf_parse_mode("1", VK_PERF_OFF) == VK_PERF_ON);
    assert(vk_perf_parse_mode("check", VK_PERF_OFF) == VK_PERF_CHECK);
    printf("[PASS] mode parsing (0|1|check|default)\n");
}

static void test_ns_to_gpu_ticks(void) {
    const uint64_t edges[] = {
        0ull, 1ull, 2ull, 3ull, 623ull, 624ull, 625ull, 626ull, 1249ull, 1250ull,
        1000000000ull, 614400000ull, (uint64_t)UINT32_MAX, (uint64_t)UINT32_MAX + 1ull,
        UINT64_MAX - 626ull, UINT64_MAX - 625ull, UINT64_MAX - 624ull,
        UINT64_MAX - 1ull, UINT64_MAX,
    };
    for (size_t i = 0; i < sizeof edges / sizeof edges[0]; i++) {
        uint64_t got = vk_exec_ns_to_gpu_ticks(edges[i]);
        uint64_t exp = oracle_ns_to_gpu_ticks(edges[i]);
        assert(got == exp);
    }
    for (int i = 0; i < 100000; i++) {
        uint64_t ns = rng_next();
        assert(vk_exec_ns_to_gpu_ticks(ns) == oracle_ns_to_gpu_ticks(ns));
    }

    // Microbenchmark: 10M conversions
    enum { N = 10000000 };
    volatile uint64_t sink = 0;
    double t0 = now_sec();
    uint64_t acc_fast = 0;
    for (uint64_t i = 0; i < N; i++) acc_fast += vk_exec_ns_to_gpu_ticks(i * 1000003ull + 17ull);
    double t1 = now_sec();
    uint64_t acc_128 = 0;
    for (uint64_t i = 0; i < N; i++) acc_128 += oracle_ns_to_gpu_ticks(i * 1000003ull + 17ull);
    double t2 = now_sec();
    assert(acc_fast == acc_128);
    sink = acc_fast;
    (void)sink;
    printf("[PASS] ns_to_gpu_ticks: 19 edge + 100,000 random exact matches | 10M bench: fast=%.2f ms, u128=%.2f ms\n",
           (t1 - t0) * 1e3, (t2 - t1) * 1e3);
}

static void test_gcopy_range(void) {
    // 1. Overflow & boundary edge cases
    assert(!vk_perf_ranges_overlap(0, 0, 0, 10));
    assert(!vk_perf_ranges_overlap(0, 10, 0, 0));
    assert(!vk_perf_ranges_overlap(100, 64, 164, 64));  // adjacent
    assert(vk_perf_ranges_overlap(100, 64, 163, 64));   // 1-byte overlap
    assert(vk_perf_ranges_overlap(UINT64_MAX, 1, UINT64_MAX, 1));
    assert(!vk_perf_ranges_overlap(UINT64_MAX - 5, 5, UINT64_MAX, 1));
    assert(vk_perf_ranges_overlap(UINT64_MAX - 5, 6, UINT64_MAX, 1));
    assert(vk_perf_ranges_overlap(UINT64_MAX - 10, 20, UINT64_MAX - 1, 1));
    assert(!vk_perf_ranges_overlap(0, 16, UINT64_MAX - 15, 16));

    // 2. 200 distinct UBO ranges (with distinct direct-mapped slots) + 500 overlapping & non-overlapping updates
    enum { NUBO = 200, UBO_SZ = 256, NUPD = 500 };
    static uint8_t guest[NUBO * UBO_SZ];
    static uint8_t cached[VK_PERF_GCOPY_TAB][UBO_SZ];
    static uint64_t ubo_addr[NUBO];
    static uint8_t slot_used[VK_PERF_GCOPY_TAB];
    static VkPerfGcopy gc;
    memset(&gc, 0, sizeof gc);
    memset(slot_used, 0, sizeof slot_used);
    const uint64_t base = 0x10000000ull;
    uint64_t seq = 1;

    for (int i = 0; i < NUBO * UBO_SZ; i++) guest[i] = (uint8_t)(i * 31 + 7);

    // Pick 200 non-overlapping 256-byte UBO addresses that map to distinct gcopy slots
    uint64_t cursor = base;
    for (int i = 0; i < NUBO; i++) {
        while (slot_used[vk_perf_gcopy_slot(cursor, UBO_SZ)]) cursor += UBO_SZ;
        ubo_addr[i] = cursor;
        uint32_t slot = vk_perf_gcopy_slot(cursor, UBO_SZ);
        slot_used[slot] = 1;
        vk_perf_gcopy_store(&gc, slot, seq, cursor, UBO_SZ);
        memcpy(cached[slot], &guest[i * UBO_SZ], UBO_SZ);
        cursor += UBO_SZ;
    }
    assert(gc.gcopy_writes == NUBO);

    uint64_t total_non_overlap = 0, total_preserved = 0, stale_hits = 0;
    for (int u = 0; u < NUPD; u++) {
        uint64_t upd_addr, upd_len;
        if (u % 5 == 0) {
            // Non-overlapping update outside all 200 UBOs
            upd_addr = cursor + (uint64_t)(u % 50) * UBO_SZ;
            upd_len = 64;
        } else if (u % 5 == 1) {
            // Zero-length update inside UBO 0
            upd_addr = ubo_addr[0];
            upd_len = 0;
        } else {
            // Update inside 1 UBO
            int idx = (int)(rng_next() % NUBO);
            uint32_t off = (uint32_t)(rng_next() % UBO_SZ);
            uint32_t len = 1 + (uint32_t)(rng_next() % 64);
            if (off + len > UBO_SZ) len = UBO_SZ - off;
            upd_addr = ubo_addr[idx] + off;
            upd_len = len;
            for (uint64_t k = 0; k < upd_len; k++)
                guest[(uint64_t)idx * UBO_SZ + off + k] ^= (uint8_t)(u + 1);
        }

        vk_perf_gcopy_invalidate_range(&gc, seq, upd_addr, upd_len);

        // Verify all 200 UBOs: 0 stale hits, re-populate invalidated ones
        for (int i = 0; i < NUBO; i++) {
            uint64_t addr = ubo_addr[i];
            uint32_t slot = vk_perf_gcopy_slot(addr, UBO_SZ);
            bool overlaps = vk_perf_ranges_overlap(addr, UBO_SZ, upd_addr, upd_len);
            bool hit = vk_perf_gcopy_hit(&gc, slot, seq, addr, UBO_SZ);
            if (hit) {
                if (memcmp(cached[slot], &guest[i * UBO_SZ], UBO_SZ) != 0) stale_hits++;
                if (!overlaps) total_preserved++;
            } else {
                vk_perf_gcopy_store(&gc, slot, seq, addr, UBO_SZ);
                memcpy(cached[slot], &guest[i * UBO_SZ], UBO_SZ);
            }
            if (!overlaps) total_non_overlap++;
        }
    }
    assert(stale_hits == 0);
    assert(gc.gcopy_writes > NUBO);
    double pres_pct = 100.0 * (double)total_preserved / (double)total_non_overlap;
    assert(pres_pct >= 95.0);

    // Sequence bump must invalidate all prior entries cleanly
    seq++;
    assert(vk_perf_gcopy_invalidate_range(&gc, seq, base, UBO_SZ) == 0);
    assert(gc.live_n == 0);

    printf("[PASS] gcopy range invalidation: 0 stale hits across %d updates, %.2f%% non-overlapping preserved\n",
           NUPD, pres_pct);
}

static void make_material(VkPerfSetEnt e[4], uint64_t id) {
    memset(e, 0, 4 * sizeof e[0]);
    for (int i = 0; i < 4; i++) {
        e[i].binding = (uint32_t)(32 + i);
        e[i].type = 1;
        e[i].a = 0x1000 + id;
        e[i].b = 0x2000 + id * 16 + (uint64_t)i;
        e[i].c = 1;
    }
}

static void test_scache_lru(void) {
    VkPerfSetCache sc;
    VkPerfSetEnt mats[5][4];
    for (int m = 0; m < 5; m++) make_material(mats[m], (uint64_t)(m + 1));

    // Alternating 2, 3, and 4 materials: 100% hit rate after warmup
    for (int k = 2; k <= 4; k++) {
        memset(&sc, 0, sizeof sc);
        for (int m = 0; m < k; m++) {
            assert(vk_perf_scache_lookup(&sc, 10, 1, 1, 4, mats[m]) == 0);
            vk_perf_scache_insert(&sc, 10, 1, 1, 4, mats[m], (uint64_t)(0x100 + m));
        }
        int hits = 0, total = 200;
        for (int i = 0; i < total; i++) {
            int m = i % k;
            uint64_t h = vk_perf_scache_lookup(&sc, 10, 1, 1, 4, mats[m]);
            assert(h == (uint64_t)(0x100 + m));
            hits++;
        }
        assert(hits == total);
    }

    // 5th material evicts LRU (material 0 after touching 0,1,2,3 then re-touching 0 so 1 is LRU)
    memset(&sc, 0, sizeof sc);
    for (int m = 0; m < 4; m++)
        vk_perf_scache_insert(&sc, 10, 1, 1, 4, mats[m], (uint64_t)(0x100 + m));
    assert(vk_perf_scache_lookup(&sc, 10, 1, 1, 4, mats[0]) == 0x100);  // mat 0 becomes MRU; mat 1 is now LRU
    vk_perf_scache_insert(&sc, 10, 1, 1, 4, mats[4], 0x104);
    assert(vk_perf_scache_lookup(&sc, 10, 1, 1, 4, mats[1]) == 0);      // mat 1 evicted
    assert(vk_perf_scache_lookup(&sc, 10, 1, 1, 4, mats[0]) == 0x100);  // mat 0 kept
    assert(vk_perf_scache_lookup(&sc, 10, 1, 1, 4, mats[2]) == 0x102);  // mat 2 kept
    assert(vk_perf_scache_lookup(&sc, 10, 1, 1, 4, mats[3]) == 0x103);  // mat 3 kept
    assert(vk_perf_scache_lookup(&sc, 10, 1, 1, 4, mats[4]) == 0x104);  // mat 4 present

    // Invalidation on seq / view_gen / ds_gen
    assert(vk_perf_scache_lookup(&sc, 11, 1, 1, 4, mats[0]) == 0);
    assert(vk_perf_scache_lookup(&sc, 10, 2, 1, 4, mats[0]) == 0);
    assert(vk_perf_scache_lookup(&sc, 10, 1, 2, 4, mats[0]) == 0);

    // Clock wraparound near UINT32_MAX
    memset(&sc, 0, sizeof sc);
    sc.clock = UINT32_MAX - 2;
    for (int m = 0; m < 4; m++)
        vk_perf_scache_insert(&sc, 20, 1, 1, 4, mats[m], (uint64_t)(0x200 + m));
    // mat 0 is oldest even across wraparound
    vk_perf_scache_insert(&sc, 20, 1, 1, 4, mats[4], 0x204);
    assert(vk_perf_scache_lookup(&sc, 20, 1, 1, 4, mats[0]) == 0);
    assert(vk_perf_scache_lookup(&sc, 20, 1, 1, 4, mats[4]) == 0x204);

    printf("[PASS] 4-way SetCache LRU: 100%% hit on 2/3/4 alternating materials, exact LRU eviction & wraparound\n");
}

static void test_bind_filter_and_frag_skip(void) {
    // 1. Bind filter
    VkPerfBindFilter bf;
    memset(&bf, 0, sizeof bf);
    uint32_t dyn[4] = {0, 256, 512, 768};

    assert(vk_perf_bind_filter_need(&bf, VK_PERF_ON, 1, 10, 20, 4, dyn) == true);   // cold miss
    assert(vk_perf_bind_filter_need(&bf, VK_PERF_ON, 1, 10, 20, 4, dyn) == false);  // exact hit -> skip
    assert(vk_perf_bind_filter_need(&bf, VK_PERF_CHECK, 1, 10, 20, 4, dyn) == true);// check mode re-emits & counts hit
    assert(bf.stat_hits == 2 && bf.stat_misses == 1);

    // Mutate every single field -> must emit
    assert(vk_perf_bind_filter_need(&bf, VK_PERF_ON, 2, 10, 20, 4, dyn) == true);   // layout
    assert(vk_perf_bind_filter_need(&bf, VK_PERF_ON, 2, 11, 20, 4, dyn) == true);   // ds0
    assert(vk_perf_bind_filter_need(&bf, VK_PERF_ON, 2, 11, 21, 4, dyn) == true);   // ds1
    assert(vk_perf_bind_filter_need(&bf, VK_PERF_ON, 2, 11, 21, 3, dyn) == true);   // ndyn
    dyn[2] = 1024;
    assert(vk_perf_bind_filter_need(&bf, VK_PERF_ON, 2, 11, 21, 3, dyn) == true);   // dyn[2]
    assert(vk_perf_bind_filter_need(&bf, VK_PERF_ON, 2, 11, 21, 3, dyn) == false);  // hit again

    vk_perf_bind_filter_forget(&bf);
    assert(vk_perf_bind_filter_need(&bf, VK_PERF_ON, 2, 11, 21, 3, dyn) == true);   // after forget
    assert(vk_perf_bind_filter_need(&bf, VK_PERF_OFF, 2, 11, 21, 3, dyn) == true);  // off mode always emits

    // 2. Fragment skip: test invalidation on EVERY dependency field
    VkPerfFragSkip fs;
    memset(&fs, 0, sizeof fs);
    VkPerfFragSetKey base = {0};
    base.tex.prog = 0xAA;
    base.tex.seq = 1;
    base.tex.frame = 42;
    base.tex.water_depth = 0;
    base.tex.rt_depth = 0xBB;
    base.tex.tpool = 0x1000;
    base.tex.spool = 0x2000;
    base.tex.bind_gen = 5;
    base.tex.exec_gen = 7;
    base.tex.view_gen = 3;
    base.tex.ds_gen = 1;
    base.tex.nfeedback = 0;
    base.tex.naliases = 0;
    base.tex.shadow_sharp = 2;
    base.set_seq = 1;
    base.code_addr = 0x80001000ull;
    base.gcopy_gen = 4;
    base.gcopy_inv = 2;
    base.gcopy_writes = 17;
    base.gmem_heap = 0x40000000ull;
    base.snap_copies = 12;
    base.gmem_buf = 0xCC;
    base.gfast_buf = 0xDD;
    base.rs0[0] = 1.0f; base.rs0[1] = 1.0f; base.rs0[2] = 0.0f; base.rs0[3] = 0.0f;
    base.mirror_w = 0.0f;
    base.alpha_ref = 0.5f;
    base.fov = 60;
    base.lean = 1;
    base.tint[0] = 0.25f;

    uint32_t fdyn[2] = {256, 512};
    vk_perf_frag_store_set(&fs, &base, 0xF5E7, 2, fdyn, true);
    assert(vk_perf_frag_tex_match(&fs, &base.tex));
    assert(vk_perf_frag_set_match(&fs, &base));

    // Mutate every tex key field -> both tex and set must miss
    #define CHECK_TEX_FIELD(mut) do { \
        VkPerfFragSetKey k = base; mut; \
        assert(!vk_perf_frag_tex_match(&fs, &k.tex)); \
        assert(!vk_perf_frag_set_match(&fs, &k)); \
    } while (0)
    CHECK_TEX_FIELD(k.tex.prog++);
    CHECK_TEX_FIELD(k.tex.seq++);
    CHECK_TEX_FIELD(k.tex.frame++);
    CHECK_TEX_FIELD(k.tex.water_depth = 0x99);
    CHECK_TEX_FIELD(k.tex.rt_depth++);
    CHECK_TEX_FIELD(k.tex.tpool += 64);
    CHECK_TEX_FIELD(k.tex.spool += 64);
    CHECK_TEX_FIELD(k.tex.bind_gen++);
    CHECK_TEX_FIELD(k.tex.exec_gen++);
    CHECK_TEX_FIELD(k.tex.view_gen++);
    CHECK_TEX_FIELD(k.tex.ds_gen++);
    CHECK_TEX_FIELD(k.tex.nfeedback = 1);
    CHECK_TEX_FIELD(k.tex.naliases = 1);
    CHECK_TEX_FIELD(k.tex.shadow_sharp++);
    #undef CHECK_TEX_FIELD

    // Mutate every set-only key field -> tex still matches, set misses
    #define CHECK_SET_FIELD(mut) do { \
        VkPerfFragSetKey k = base; mut; \
        assert(vk_perf_frag_tex_match(&fs, &k.tex)); \
        assert(!vk_perf_frag_set_match(&fs, &k)); \
    } while (0)
    CHECK_SET_FIELD(k.set_seq++);
    CHECK_SET_FIELD(k.code_addr += 256);
    CHECK_SET_FIELD(k.gcopy_gen++);
    CHECK_SET_FIELD(k.gcopy_inv++);
    CHECK_SET_FIELD(k.gcopy_writes++);
    CHECK_SET_FIELD(k.gmem_heap += 4096);
    CHECK_SET_FIELD(k.snap_copies++);
    CHECK_SET_FIELD(k.gmem_buf++);
    CHECK_SET_FIELD(k.gfast_buf++);
    CHECK_SET_FIELD(k.rs0[0] = 2.0f);
    CHECK_SET_FIELD(k.rs0[1] = 2.0f);
    CHECK_SET_FIELD(k.rs0[2] = 10.0f);
    CHECK_SET_FIELD(k.rs0[3] = 10.0f);
    CHECK_SET_FIELD(k.mirror_w = 1280.0f);
    CHECK_SET_FIELD(k.alpha_ref = 0.75f);
    CHECK_SET_FIELD(k.fov = 75);
    CHECK_SET_FIELD(k.lean = 0);
    CHECK_SET_FIELD(k.tint[0] = 0.5f);
    CHECK_SET_FIELD(k.tint[15] = 1.0f);
    #undef CHECK_SET_FIELD

    // Regression: storing a different tex key after a tex miss MUST invalidate the cached set
    // (otherwise the subsequent vk_perf_frag_set_match sees fs->key.tex == new_k.tex and falsely hits!)
    {
        VkPerfFragSetKey k2 = base;
        k2.tex.prog = 0xBB;
        vk_perf_frag_store_set(&fs, &base, 0xF5E7, 2, fdyn, true);
        assert(!vk_perf_frag_tex_match(&fs, &k2.tex));
        vk_perf_frag_store_tex(&fs, &k2.tex, true);
        assert(vk_perf_frag_tex_match(&fs, &k2.tex));
        assert(!vk_perf_frag_set_match(&fs, &k2));

        // Re-storing the exact same tex key (e.g. VK_PERF_CHECK verification) keeps the cached set valid
        vk_perf_frag_store_set(&fs, &base, 0xF5E7, 2, fdyn, true);
        vk_perf_frag_store_tex(&fs, &base.tex, true);
        assert(vk_perf_frag_tex_match(&fs, &base.tex));
        assert(vk_perf_frag_set_match(&fs, &base));
    }

    // Non-cacheable store invalidates
    vk_perf_frag_store_set(&fs, &base, 0xF5E7, 2, fdyn, false);
    assert(!vk_perf_frag_tex_match(&fs, &base.tex));
    assert(!vk_perf_frag_set_match(&fs, &base));

    // Forget invalidates
    vk_perf_frag_store_set(&fs, &base, 0xF5E7, 2, fdyn, true);
    vk_perf_frag_forget(&fs);
    assert(!vk_perf_frag_tex_match(&fs, &base.tex));
    assert(!vk_perf_frag_set_match(&fs, &base));

    printf("[PASS] bind filter & fragment fast-skip: all dependency fields verified\n");
}

static void test_drawcut(void) {
    VkPerfDrawCut dc;
    memset(&dc, 0, sizeof dc);

    uint8_t ak[16] = {1, 2, 0, 1};
    uint8_t rk[8]  = {0, 1, 2, 0};

    // attr_kind
    assert(!vk_perf_drawcut_attr_hit(&dc, 4));
    vk_perf_drawcut_attr_store(&dc, 4, ak);
    assert(vk_perf_drawcut_attr_hit(&dc, 4));
    assert(!vk_perf_drawcut_attr_hit(&dc, 3));
    vk_perf_drawcut_dirty_attr(&dc);
    assert(!vk_perf_drawcut_attr_hit(&dc, 4));

    // rt_kind
    assert(!vk_perf_drawcut_rt_hit(&dc, 4));
    vk_perf_drawcut_rt_store(&dc, 4, rk);
    assert(vk_perf_drawcut_rt_hit(&dc, 4));
    assert(!vk_perf_drawcut_rt_hit(&dc, 2));
    vk_perf_drawcut_dirty_rt(&dc);
    assert(!vk_perf_drawcut_rt_hit(&dc, 4));

    // stencil_slots / sint_slots
    assert(!vk_perf_drawcut_slots_hit(&dc, 0, 10, 5, 0x1000));
    assert(!vk_perf_drawcut_slots_hit(&dc, 1, 10, 5, 0x1000));
    vk_perf_drawcut_slots_store(&dc, 0, 10, 5, 0x1000, 0x04, 0x08);
    vk_perf_drawcut_slots_store(&dc, 1, 10, 5, 0x1000, 0x10, 0x20);
    assert(vk_perf_drawcut_slots_hit(&dc, 0, 10, 5, 0x1000));
    assert(vk_perf_drawcut_slots_hit(&dc, 1, 10, 5, 0x1000));

    // Invalidation on exec_gen, view_gen, tpool
    assert(!vk_perf_drawcut_slots_hit(&dc, 0, 11, 5, 0x1000));
    assert(!vk_perf_drawcut_slots_hit(&dc, 0, 10, 6, 0x1000));
    assert(!vk_perf_drawcut_slots_hit(&dc, 0, 10, 5, 0x2000));

    // Stage-scoped dirtying keeps the other stage valid
    vk_perf_drawcut_dirty_slots(&dc, 0);
    assert(!vk_perf_drawcut_slots_hit(&dc, 0, 10, 5, 0x1000));
    assert(vk_perf_drawcut_slots_hit(&dc, 1, 10, 5, 0x1000));

    // Pool-wide dirtying clears both stages
    vk_perf_drawcut_slots_store(&dc, 0, 10, 5, 0x1000, 0x04, 0x08);
    vk_perf_drawcut_dirty_slots(&dc, -1);
    assert(!vk_perf_drawcut_slots_hit(&dc, 0, 10, 5, 0x1000));
    assert(!vk_perf_drawcut_slots_hit(&dc, 1, 10, 5, 0x1000));

    // Full reset clears everything
    vk_perf_drawcut_attr_store(&dc, 4, ak);
    vk_perf_drawcut_rt_store(&dc, 4, rk);
    vk_perf_drawcut_slots_store(&dc, 0, 10, 5, 0x1000, 0x04, 0x08);
    vk_perf_drawcut_reset(&dc);
    assert(!vk_perf_drawcut_attr_hit(&dc, 4));
    assert(!vk_perf_drawcut_rt_hit(&dc, 4));
    assert(!vk_perf_drawcut_slots_hit(&dc, 0, 10, 5, 0x1000));

    printf("[PASS] drawcut dirty tracking: attr, rt, and per-stage slots verified\n");
}

int main(void) {
    test_mode_parse();
    test_ns_to_gpu_ticks();
    test_gcopy_range();
    test_scache_lru();
    test_bind_filter_and_frag_skip();
    test_drawcut();
    printf("ALL TESTS PASSED\n");
    return 0;
}
