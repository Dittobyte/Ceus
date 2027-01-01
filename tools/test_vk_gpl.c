// Standalone C11 unit test for runtime/nvn/vulkan/vk_gpl.h.
// Build & run (MSYS2 UCRT64 clang):
//   clang -std=c11 -O2 -Wall -Wextra -Werror tools/test_vk_gpl.c -lpthread -o test_vk_gpl.exe && ./test_vk_gpl.exe
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../runtime/nvn/vulkan/vk_gpl.h"

static void test_env_and_enablement(void) {
    // Default (unset) -> auto, LTO on
    VkGplEnv e = vk_gpl_parse_env(NULL, NULL);
    assert(e.gpl_mode == VK_GPL_ENV_AUTO);
    assert(e.lto == true);

    // Explicit auto / empty strings
    e = vk_gpl_parse_env("", "");
    assert(e.gpl_mode == VK_GPL_ENV_AUTO && e.lto == true);
    e = vk_gpl_parse_env("auto", "1");
    assert(e.gpl_mode == VK_GPL_ENV_AUTO && e.lto == true);

    // Auto enablement requires ext + feature + fast_linking
    assert(vk_gpl_should_enable(&e, true, true, true) == true);
    assert(vk_gpl_should_enable(&e, true, true, false) == false);
    assert(vk_gpl_should_enable(&e, true, false, true) == false);
    assert(vk_gpl_should_enable(&e, false, true, true) == false);

    // CEUS_VK_GPL=0 disables even when driver supports everything
    e = vk_gpl_parse_env("0", "1");
    assert(e.gpl_mode == VK_GPL_ENV_OFF && e.lto == true);
    assert(vk_gpl_should_enable(&e, true, true, true) == false);

    // CEUS_VK_GPL=1 forces on when ext + feature are supported, even without fast_linking
    e = vk_gpl_parse_env("1", "0");
    assert(e.gpl_mode == VK_GPL_ENV_ON && e.lto == false);
    assert(vk_gpl_should_enable(&e, true, true, false) == true);
    assert(vk_gpl_should_enable(&e, true, true, true) == true);
    assert(vk_gpl_should_enable(&e, true, false, true) == false);
    assert(vk_gpl_should_enable(&e, false, true, true) == false);

    printf("  [PASS] env parsing and auto-enablement policy\n");
}

typedef struct {
    uint64_t handles[64];
    uint32_t count;
} DrainLog;

static void drain_cb(uint64_t handle, void *ctx) {
    DrainLog *log = (DrainLog *)ctx;
    if (log->count < 64) log->handles[log->count] = handle;
    log->count++;
}

static void test_four_part_caches_and_keys(void) {
    // 1. Vertex input cache (cap 4, buckets 8)
    VkGplSlot vi_slots[4];
    VkGplViKey vi_keys[4];
    int32_t vi_buckets[8];
    VkGplPartCache vi_cache;
    vk_gpl_cache_init(&vi_cache, vi_slots, vi_keys, vi_buckets, 4, 8, (uint32_t)sizeof(VkGplViKey));

    VkGplViKey vk_a = {0}, vk_b = {0};
    vk_a.topo_class = 2; vk_a.vids = 1;
    vk_b.topo_class = 1; vk_b.vids = 1;
    uint64_t out = 0, ev = 0;
    bool existed = false;
    assert(!vk_gpl_cache_get(&vi_cache, &vk_a, &out));
    assert(vk_gpl_cache_put(&vi_cache, &vk_a, 1001, &ev, &existed) == 1001);
    assert(ev == 0 && !existed);
    assert(vk_gpl_cache_get(&vi_cache, &vk_a, &out) && out == 1001);
    assert(!vk_gpl_cache_get(&vi_cache, &vk_b, &out));
    assert(vk_gpl_cache_put(&vi_cache, &vk_b, 1002, &ev, &existed) == 1002);
    assert(vi_cache.count == 2);

    // Duplicate insert returns existing handle and sets existed = true
    assert(vk_gpl_cache_put(&vi_cache, &vk_a, 9999, &ev, &existed) == 1001);
    assert(existed && ev == 0 && vi_cache.count == 2);

    // 2. Pre-rasterization shader cache: distinct vs_module, layout, depth_clamp, poly_fill
    VkGplSlot pre_slots[8];
    VkGplPreKey pre_keys[8];
    int32_t pre_buckets[16];
    VkGplPartCache pre_cache;
    vk_gpl_cache_init(&pre_cache, pre_slots, pre_keys, pre_buckets, 8, 16, (uint32_t)sizeof(VkGplPreKey));

    VkGplPreKey pk0 = {0}, pk1 = {0}, pk2 = {0};
    pk0.vs_module = 0xAA01; pk0.layout = 0xBB01; pk0.poly_fill = 1; pk0.depth_clamp = 0;
    pk1 = pk0; pk1.depth_clamp = 1;
    pk2 = pk0; pk2.vs_module = 0xAA02;
    assert(vk_gpl_cache_put(&pre_cache, &pk0, 2001, &ev, &existed) == 2001);
    assert(vk_gpl_cache_put(&pre_cache, &pk1, 2002, &ev, &existed) == 2002);
    assert(vk_gpl_cache_put(&pre_cache, &pk2, 2003, &ev, &existed) == 2003);
    assert(vk_gpl_cache_get(&pre_cache, &pk0, &out) && out == 2001);
    assert(vk_gpl_cache_get(&pre_cache, &pk1, &out) && out == 2002);
    assert(vk_gpl_cache_get(&pre_cache, &pk2, &out) && out == 2003);

    // 3. Fragment shader cache: distinct fs_module, depth_fmt, alpha_func, samples
    VkGplSlot fs_slots[8];
    VkGplFsKey fs_keys[8];
    int32_t fs_buckets[16];
    VkGplPartCache fs_cache;
    vk_gpl_cache_init(&fs_cache, fs_slots, fs_keys, fs_buckets, 8, 16, (uint32_t)sizeof(VkGplFsKey));

    VkGplFsKey fk0 = {0}, fk1 = {0}, fk2 = {0};
    fk0.fs_module = 0xCC01; fk0.layout = 0xBB01; fk0.depth_fmt = 126; fk0.samples = 1; fk0.alpha_func = 0;
    fk1 = fk0; fk1.alpha_func = 5;
    fk2 = fk0; fk2.depth_fmt = 130;
    assert(vk_gpl_cache_put(&fs_cache, &fk0, 3001, &ev, &existed) == 3001);
    assert(vk_gpl_cache_put(&fs_cache, &fk1, 3002, &ev, &existed) == 3002);
    assert(vk_gpl_cache_put(&fs_cache, &fk2, 3003, &ev, &existed) == 3003);
    assert(vk_gpl_cache_get(&fs_cache, &fk1, &out) && out == 3002);
    assert(vk_gpl_cache_get(&fs_cache, &fk2, &out) && out == 3003);

    // 4. Fragment output cache: distinct color format, blend_on, blend equation, samples
    VkGplSlot fo_slots[8];
    VkGplFoKey fo_keys[8];
    int32_t fo_buckets[16];
    VkGplPartCache fo_cache;
    vk_gpl_cache_init(&fo_cache, fo_slots, fo_keys, fo_buckets, 8, 16, (uint32_t)sizeof(VkGplFoKey));

    VkGplFoKey ok0 = {0}, ok1 = {0}, ok2 = {0};
    ok0.ncolor = 1; ok0.samples = 1; ok0.color_fmt[0] = 37; ok0.write_mask[0] = 0xF;
    ok1 = ok0; ok1.blend_on = 1; ok1.blend[0][1] = 5;
    ok2 = ok0; ok2.color_fmt[0] = 43;
    assert(vk_gpl_cache_put(&fo_cache, &ok0, 4001, &ev, &existed) == 4001);
    assert(vk_gpl_cache_put(&fo_cache, &ok1, 4002, &ev, &existed) == 4002);
    assert(vk_gpl_cache_put(&fo_cache, &ok2, 4003, &ev, &existed) == 4003);
    assert(vk_gpl_cache_get(&fo_cache, &ok0, &out) && out == 4001);
    assert(vk_gpl_cache_get(&fo_cache, &ok1, &out) && out == 4002);
    assert(vk_gpl_cache_get(&fo_cache, &ok2, &out) && out == 4003);

    // LRU eviction test on cap=4 cache
    VkGplSlot lru_slots[4];
    VkGplPreKey lru_keys[4];
    int32_t lru_buckets[8];
    VkGplPartCache lru;
    vk_gpl_cache_init(&lru, lru_slots, lru_keys, lru_buckets, 4, 8, (uint32_t)sizeof(VkGplPreKey));

    VkGplPreKey k[6];
    for (int i = 0; i < 6; i++) {
        memset(&k[i], 0, sizeof k[i]);
        k[i].vs_module = 0x1000u + (uint64_t)i;
        k[i].layout = 0x50u;
    }
    // Insert 0, 1, 2, 3 -> MRU order: 3, 2, 1, 0 (LRU = 0)
    for (int i = 0; i < 4; i++) {
        assert(vk_gpl_cache_put(&lru, &k[i], 5000u + (uint64_t)i, &ev, &existed) == 5000u + (uint64_t)i);
        assert(ev == 0 && !existed);
    }
    // Touch 0 -> MRU order: 0, 3, 2, 1 (LRU = 1)
    assert(vk_gpl_cache_get(&lru, &k[0], &out) && out == 5000u);
    // Insert 4 -> must evict 1 (handle 5001)
    assert(vk_gpl_cache_put(&lru, &k[4], 5004u, &ev, &existed) == 5004u);
    assert(ev == 5001u && !existed && lru.evictions == 1 && lru.count == 4);
    assert(!vk_gpl_cache_get(&lru, &k[1], &out));
    assert(vk_gpl_cache_get(&lru, &k[0], &out) && out == 5000u);
    // Insert 5 -> LRU is now 2 (handle 5002)
    assert(vk_gpl_cache_put(&lru, &k[5], 5005u, &ev, &existed) == 5005u);
    assert(ev == 5002u && lru.evictions == 2 && lru.count == 4);

    // Clear / drain must return all 4 live handles (5000, 5003, 5004, 5005) and reset cache
    DrainLog dlog = {0};
    uint32_t drained = vk_gpl_cache_clear(&lru, drain_cb, &dlog);
    assert(drained == 4 && dlog.count == 4 && lru.count == 0);
    assert(!vk_gpl_cache_get(&lru, &k[0], &out));
    // Re-inserting after clear works cleanly
    assert(vk_gpl_cache_put(&lru, &k[0], 6000u, &ev, &existed) == 6000u);
    assert(ev == 0 && !existed && lru.count == 1);

    printf("  [PASS] 4 GPL part caches, key isolation, LRU eviction, and clear/drain\n");
}

static void test_pipe_state_transitions(void) {
    VkGplPipeState ps;
    vk_gpl_pipe_init(&ps);
    assert(vk_gpl_pipe_stage(&ps) == VK_GPL_PIPE_EMPTY);
    assert(vk_gpl_pipe_load(&ps) == 0);

    // Invalid transitions from EMPTY
    assert(!vk_gpl_pipe_mark_lto_queued(&ps));
    assert(vk_gpl_pipe_complete_lto(&ps, 0x200) == 0);
    assert(!vk_gpl_pipe_fail_lto(&ps));

    // EMPTY -> FAST_LINKED
    assert(vk_gpl_pipe_publish_fast(&ps, 0x100));
    assert(vk_gpl_pipe_stage(&ps) == VK_GPL_PIPE_FAST_LINKED);
    assert(vk_gpl_pipe_load(&ps) == 0x100);
    // Double publish rejected
    assert(!vk_gpl_pipe_publish_fast(&ps, 0x101));
    assert(vk_gpl_pipe_load(&ps) == 0x100);

    // FAST_LINKED -> LTO_QUEUED -> fail rollback -> FAST_LINKED
    assert(vk_gpl_pipe_mark_lto_queued(&ps));
    assert(vk_gpl_pipe_stage(&ps) == VK_GPL_PIPE_LTO_QUEUED);
    assert(!vk_gpl_pipe_mark_lto_queued(&ps));
    assert(vk_gpl_pipe_fail_lto(&ps));
    assert(vk_gpl_pipe_stage(&ps) == VK_GPL_PIPE_FAST_LINKED);
    assert(vk_gpl_pipe_load(&ps) == 0x100);

    // Re-queue and complete LTO -> returns superseded fast-link handle 0x100
    assert(vk_gpl_pipe_mark_lto_queued(&ps));
    uint64_t retired = vk_gpl_pipe_complete_lto(&ps, 0x200);
    assert(retired == 0x100);
    assert(vk_gpl_pipe_stage(&ps) == VK_GPL_PIPE_LTO_READY);
    assert(vk_gpl_pipe_load(&ps) == 0x200);

    // Further transitions after LTO_READY are rejected
    assert(vk_gpl_pipe_complete_lto(&ps, 0x300) == 0);
    assert(!vk_gpl_pipe_mark_lto_queued(&ps));
    assert(!vk_gpl_pipe_fail_lto(&ps));
    assert(vk_gpl_pipe_load(&ps) == 0x200);

    printf("  [PASS] fast-link -> LTO state machine and deferred retirement\n");
}

// ---- Multi-threaded contention stress test ----
#define MT_THREADS  8
#define MT_ITERS    4000
#define MT_CAP      64u
#define MT_BUCKETS  128u
#define MT_KEYSPACE 192u

typedef struct {
    pthread_mutex_t lock;
    VkGplSlot slots[MT_CAP];
    VkGplPreKey keys[MT_CAP];
    int32_t buckets[MT_BUCKETS];
    VkGplPartCache cache;
    _Atomic uint64_t next_handle;
    _Atomic uint64_t created;
    _Atomic uint64_t destroyed;
    // Track per-handle destruction count to prove zero double-frees / duplicate evictions
    _Atomic uint8_t *destroy_seen;
    uint32_t max_handles;
} MtCtx;

static void mt_mark_destroyed(MtCtx *ctx, uint64_t handle) {
    assert(handle >= 1 && handle < ctx->max_handles);
    uint8_t prev = atomic_fetch_add(&ctx->destroy_seen[handle], 1);
    assert(prev == 0);  // ZERO duplicate evictions or double destroys!
    atomic_fetch_add(&ctx->destroyed, 1);
}

static void mt_drain_cb(uint64_t handle, void *arg) {
    mt_mark_destroyed((MtCtx *)arg, handle);
}

typedef struct {
    MtCtx *ctx;
    uint32_t tid;
} MtArg;

static void *mt_worker(void *arg) {
    MtArg *a = (MtArg *)arg;
    MtCtx *ctx = a->ctx;
    uint32_t rng = 0x9E3779B9u ^ (a->tid * 0x85EBCA6Bu);
    for (int i = 0; i < MT_ITERS; i++) {
        rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
        uint32_t kid = rng % MT_KEYSPACE;
        VkGplPreKey key = {0};
        key.vs_module = 0x10000ull + kid;
        key.layout = 0x2000ull + (kid & 7u);
        key.poly_fill = (uint8_t)(kid & 1u);
        key.depth_clamp = (uint8_t)((kid >> 1) & 1u);

        uint64_t h = 0;
        pthread_mutex_lock(&ctx->lock);
        bool hit = vk_gpl_cache_get(&ctx->cache, &key, &h);
        pthread_mutex_unlock(&ctx->lock);
        if (hit) {
            assert(h >= 1 && h < ctx->max_handles);
            continue;
        }

        // Simulate building outside the lock
        uint64_t built = atomic_fetch_add(&ctx->next_handle, 1);
        atomic_fetch_add(&ctx->created, 1);

        uint64_t evicted = 0;
        bool existed = false;
        pthread_mutex_lock(&ctx->lock);
        uint64_t stored = vk_gpl_cache_put(&ctx->cache, &key, built, &evicted, &existed);
        pthread_mutex_unlock(&ctx->lock);

        assert(stored >= 1 && stored < ctx->max_handles);
        if (existed) mt_mark_destroyed(ctx, built);
        if (evicted) mt_mark_destroyed(ctx, evicted);
    }
    return NULL;
}

static void test_multithreaded_contention(void) {
    MtCtx ctx;
    memset(&ctx, 0, sizeof ctx);
    pthread_mutex_init(&ctx.lock, NULL);
    vk_gpl_cache_init(&ctx.cache, ctx.slots, ctx.keys, ctx.buckets, MT_CAP, MT_BUCKETS, (uint32_t)sizeof(VkGplPreKey));
    atomic_store(&ctx.next_handle, 1);
    ctx.max_handles = (uint32_t)(MT_THREADS * MT_ITERS + 16);
    ctx.destroy_seen = calloc(ctx.max_handles, sizeof(*ctx.destroy_seen));
    assert(ctx.destroy_seen != NULL);

    pthread_t th[MT_THREADS];
    MtArg args[MT_THREADS];
    for (uint32_t i = 0; i < MT_THREADS; i++) {
        args[i] = (MtArg){ .ctx = &ctx, .tid = i + 1 };
        assert(pthread_create(&th[i], NULL, mt_worker, &args[i]) == 0);
    }
    for (uint32_t i = 0; i < MT_THREADS; i++) {
        assert(pthread_join(th[i], NULL) == 0);
    }

    uint32_t drained = vk_gpl_cache_clear(&ctx.cache, mt_drain_cb, &ctx);
    uint64_t created = atomic_load(&ctx.created);
    uint64_t destroyed = atomic_load(&ctx.destroyed);
    assert(created == destroyed);
    assert(ctx.cache.count == 0);

    free(ctx.destroy_seen);
    pthread_mutex_destroy(&ctx.lock);
    printf("  [PASS] multi-threaded stress (%d threads x %d ops: created=%llu, drained=%u, evictions=%llu, zero leaks/dups)\n",
           MT_THREADS, MT_ITERS, (unsigned long long)created, drained, (unsigned long long)ctx.cache.evictions);
}

int main(void) {
    printf("Running test_vk_gpl...\n");
    test_env_and_enablement();
    test_four_part_caches_and_keys();
    test_pipe_state_transitions();
    test_multithreaded_contention();
    printf("All test_vk_gpl tests passed!\n");
    return 0;
}
