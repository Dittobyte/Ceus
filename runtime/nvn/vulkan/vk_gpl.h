// Pure-C11 helpers for VK_EXT_graphics_pipeline_library (GPL) active fast-link & async LTO upgrade.
// Self-contained (no Vulkan headers required) so tools/test_vk_gpl.c can exhaustively test env parsing,
// bounded LRU part caches, eviction retirement, atomic fast->LTO state transitions, and thread safety.
#pragma once

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

// ============================================================================
// 1. Environment parsing & enablement policy (CEUS_VK_GPL, CEUS_VK_GPL_LTO)
// ============================================================================
enum {
    VK_GPL_ENV_OFF  = 0,
    VK_GPL_ENV_ON   = 1,
    VK_GPL_ENV_AUTO = 2,
};

typedef struct {
    int gpl_mode;  // VK_GPL_ENV_AUTO (default), VK_GPL_ENV_OFF, or VK_GPL_ENV_ON
    bool lto;      // CEUS_VK_GPL_LTO: true by default; 0 disables background LTO upgrade
} VkGplEnv;

static inline VkGplEnv vk_gpl_parse_env(const char *gpl_val, const char *lto_val) {
    VkGplEnv r = { .gpl_mode = VK_GPL_ENV_AUTO, .lto = true };
    if (gpl_val && gpl_val[0]) {
        if (strcmp(gpl_val, "auto") == 0) r.gpl_mode = VK_GPL_ENV_AUTO;
        else r.gpl_mode = atoi(gpl_val) != 0 ? VK_GPL_ENV_ON : VK_GPL_ENV_OFF;
    }
    if (lto_val && lto_val[0]) {
        r.lto = atoi(lto_val) != 0;
    }
    return r;
}

static inline bool vk_gpl_should_enable(const VkGplEnv *env, bool has_ext, bool has_feature, bool fast_linking) {
    if (!env || !has_ext || !has_feature) return false;
    if (env->gpl_mode == VK_GPL_ENV_OFF) return false;
    if (env->gpl_mode == VK_GPL_ENV_ON) return true;
    return fast_linking;
}

// ============================================================================
// 2. 64-bit key hashing
// ============================================================================
static inline uint64_t vk_gpl_hash_bytes(const void *data, size_t len) {
    const uint8_t *b = (const uint8_t *)data;
    uint64_t h = 0xcbf29ce484222325ull;
    while (len >= 8) {
        uint64_t w;
        memcpy(&w, b, 8);
        h = (h ^ w) * 0x9E3779B97F4A7C15ull;
        h ^= h >> 29;
        b += 8;
        len -= 8;
    }
    while (len--) {
        h = (h ^ *b++) * 0x100000001B3ull;
    }
    h ^= h >> 32;
    return h ? h : 1ull;
}

// ============================================================================
// 3. Library part keys & default cache capacities
// ============================================================================
enum {
    VK_GPL_PART_VI  = 0,  // Vertex input interface
    VK_GPL_PART_PRE = 1,  // Pre-rasterization shaders
    VK_GPL_PART_FS  = 2,  // Fragment shader
    VK_GPL_PART_FO  = 3,  // Fragment output interface
    VK_GPL_PART_COUNT = 4,
};

#define VK_GPL_VI_CAP      256u
#define VK_GPL_VI_BUCKETS  512u
#define VK_GPL_PRE_CAP     2048u
#define VK_GPL_PRE_BUCKETS 4096u
#define VK_GPL_FS_CAP      2048u
#define VK_GPL_FS_BUCKETS  4096u
#define VK_GPL_FO_CAP      512u
#define VK_GPL_FO_BUCKETS  1024u

// Always zero-initialize key structs before populating so padding bytes are deterministic.
typedef struct {
    uint32_t attr_fmt[32];
    uint32_t attr_off[32];
    uint32_t attr_bind[32];
    uint32_t attr_mask;
    uint32_t stride[17];
    uint32_t divisor[17];
    uint32_t used_streams;
    uint8_t  topo_class;
    uint8_t  restart;
    uint8_t  fx_topo;
    uint8_t  vids;
} VkGplViKey;

typedef struct {
    uint64_t vs_module;
    uint64_t layout;
    uint8_t  poly_fill;
    uint8_t  depth_clamp;
    uint8_t  fx_cull;
    uint8_t  fx_ff;
    uint8_t  no_eds1;
    uint8_t  no_eds2;
    uint8_t  _pad[2];
} VkGplPreKey;

typedef struct {
    uint64_t fs_module;
    uint64_t layout;
    uint32_t depth_fmt;
    uint32_t stencil_fmt;
    uint32_t samples;
    uint8_t  a2c;
    uint8_t  alpha_func;
    uint8_t  no_eds1;
    uint8_t  fx_dt;
    uint8_t  fx_dw;
    uint8_t  fx_dop;
    uint8_t  fx_sten;
    uint8_t  _pad0;
    uint8_t  fx_sop[2][4];
} VkGplFsKey;

typedef struct {
    uint32_t color_fmt[8];
    uint32_t write_mask[8];
    uint32_t depth_fmt;
    uint32_t stencil_fmt;
    uint32_t ncolor;
    uint32_t samples;
    uint8_t  blend[8][8];
    uint8_t  blend_on;
    uint8_t  a2c;
    uint8_t  _pad[2];
} VkGplFoKey;

// ============================================================================
// 4. Bounded O(1) open-addressed LRU cache (backward-shift deletion, zero tombstones)
// ============================================================================
typedef struct {
    uint64_t hash;
    uint64_t handle;
    int32_t  prev;      // towards MRU (lru_head); -1 if head
    int32_t  next;      // towards LRU (lru_tail); -1 if tail
    uint8_t  occupied;
} VkGplSlot;

typedef struct {
    VkGplSlot *slots;
    uint8_t   *keys;
    int32_t   *buckets;    // power-of-2 size (bucket_cap), stores slot index or -1
    uint32_t   cap;
    uint32_t   bucket_cap; // must be power of 2 and > cap
    uint32_t   key_size;
    uint32_t   count;
    uint32_t   alloc_next;
    int32_t    lru_head;   // most recently used slot, or -1
    int32_t    lru_tail;   // least recently used slot, or -1
    uint64_t   hits;
    uint64_t   misses;
    uint64_t   evictions;
} VkGplPartCache;

typedef void (*VkGplDestroyFn)(uint64_t handle, void *ctx);

static inline void vk_gpl_cache_init(VkGplPartCache *c, VkGplSlot *slots, void *keys, int32_t *buckets,
                                     uint32_t cap, uint32_t bucket_cap, uint32_t key_size) {
    memset(c, 0, sizeof *c);
    c->slots = slots;
    c->keys = (uint8_t *)keys;
    c->buckets = buckets;
    c->cap = cap;
    c->bucket_cap = bucket_cap;
    c->key_size = key_size;
    c->lru_head = -1;
    c->lru_tail = -1;
    for (uint32_t i = 0; i < cap; i++) {
        c->slots[i].occupied = 0;
        c->slots[i].handle = 0;
        c->slots[i].prev = -1;
        c->slots[i].next = -1;
    }
    for (uint32_t i = 0; i < bucket_cap; i++) c->buckets[i] = -1;
}

static inline void vk_gpl_lru_unlink_(VkGplPartCache *c, int32_t idx) {
    VkGplSlot *s = &c->slots[idx];
    if (s->prev >= 0) c->slots[s->prev].next = s->next;
    else c->lru_head = s->next;
    if (s->next >= 0) c->slots[s->next].prev = s->prev;
    else c->lru_tail = s->prev;
    s->prev = -1;
    s->next = -1;
}

static inline void vk_gpl_lru_push_front_(VkGplPartCache *c, int32_t idx) {
    VkGplSlot *s = &c->slots[idx];
    s->prev = -1;
    s->next = c->lru_head;
    if (c->lru_head >= 0) c->slots[c->lru_head].prev = idx;
    else c->lru_tail = idx;
    c->lru_head = idx;
}

static inline void vk_gpl_lru_touch_(VkGplPartCache *c, int32_t idx) {
    if (c->lru_head == idx) return;
    vk_gpl_lru_unlink_(c, idx);
    vk_gpl_lru_push_front_(c, idx);
}

static inline int32_t vk_gpl_bucket_find_(const VkGplPartCache *c, uint64_t h, const void *key) {
    uint32_t mask = c->bucket_cap - 1u;
    uint32_t pos = (uint32_t)h & mask;
    for (;;) {
        int32_t idx = c->buckets[pos];
        if (idx < 0) return -1;
        if (c->slots[idx].hash == h &&
            memcmp(c->keys + (size_t)idx * c->key_size, key, c->key_size) == 0) {
            return idx;
        }
        pos = (pos + 1u) & mask;
    }
}

static inline void vk_gpl_bucket_insert_(VkGplPartCache *c, uint64_t h, int32_t idx) {
    uint32_t mask = c->bucket_cap - 1u;
    uint32_t pos = (uint32_t)h & mask;
    while (c->buckets[pos] >= 0) pos = (pos + 1u) & mask;
    c->buckets[pos] = idx;
}

// Backward-shift deletion preserves open-addressing probe chains with zero tombstones.
static inline void vk_gpl_bucket_remove_(VkGplPartCache *c, uint64_t h, int32_t idx) {
    uint32_t mask = c->bucket_cap - 1u;
    uint32_t pos = (uint32_t)h & mask;
    while (c->buckets[pos] != idx) pos = (pos + 1u) & mask;
    c->buckets[pos] = -1;
    uint32_t next = (pos + 1u) & mask;
    while (c->buckets[next] >= 0) {
        int32_t moved = c->buckets[next];
        uint32_t home = (uint32_t)c->slots[moved].hash & mask;
        if (((pos - home) & mask) < ((next - home) & mask)) {
            c->buckets[pos] = moved;
            c->buckets[next] = -1;
            pos = next;
        }
        next = (next + 1u) & mask;
    }
}

// Lookup by exact key. On hit, promotes entry to MRU and writes handle to *out_handle.
static inline bool vk_gpl_cache_get(VkGplPartCache *c, const void *key, uint64_t *out_handle) {
    uint64_t h = vk_gpl_hash_bytes(key, c->key_size);
    int32_t idx = vk_gpl_bucket_find_(c, h, key);
    if (idx < 0) {
        c->misses++;
        return false;
    }
    vk_gpl_lru_touch_(c, idx);
    c->hits++;
    if (out_handle) *out_handle = c->slots[idx].handle;
    return true;
}

// Insert handle for key.
// - If key already exists (e.g. concurrent build race), promotes it, sets *out_existed = true,
//   and returns the existing handle (caller should defer-destroy its duplicate 'handle').
// - Otherwise inserts 'handle'; if full, evicts the LRU entry and writes its handle to *out_evicted.
// - Returns the stored handle.
static inline uint64_t vk_gpl_cache_put(VkGplPartCache *c, const void *key, uint64_t handle,
                                        uint64_t *out_evicted, bool *out_existed) {
    if (out_evicted) *out_evicted = 0;
    if (out_existed) *out_existed = false;
    uint64_t h = vk_gpl_hash_bytes(key, c->key_size);
    int32_t existing = vk_gpl_bucket_find_(c, h, key);
    if (existing >= 0) {
        vk_gpl_lru_touch_(c, existing);
        if (out_existed) *out_existed = true;
        return c->slots[existing].handle;
    }
    int32_t slot;
    if (c->count < c->cap) {
        slot = (int32_t)c->alloc_next++;
        c->count++;
    } else {
        slot = c->lru_tail;
        if (out_evicted) *out_evicted = c->slots[slot].handle;
        vk_gpl_bucket_remove_(c, c->slots[slot].hash, slot);
        vk_gpl_lru_unlink_(c, slot);
        c->evictions++;
    }
    c->slots[slot].hash = h;
    c->slots[slot].handle = handle;
    c->slots[slot].occupied = 1;
    memcpy(c->keys + (size_t)slot * c->key_size, key, c->key_size);
    vk_gpl_bucket_insert_(c, h, slot);
    vk_gpl_lru_push_front_(c, slot);
    return handle;
}

// Drain all live entries (invoking on_destroy for each non-zero handle) and reset the cache.
// Returns the number of drained live entries.
static inline uint32_t vk_gpl_cache_clear(VkGplPartCache *c, VkGplDestroyFn on_destroy, void *ctx) {
    uint32_t drained = 0;
    for (uint32_t i = 0; i < c->cap; i++) {
        if (c->slots[i].occupied) {
            uint64_t h = c->slots[i].handle;
            c->slots[i].occupied = 0;
            c->slots[i].handle = 0;
            c->slots[i].prev = -1;
            c->slots[i].next = -1;
            if (h) {
                drained++;
                if (on_destroy) on_destroy(h, ctx);
            }
        }
    }
    for (uint32_t i = 0; i < c->bucket_cap; i++) c->buckets[i] = -1;
    c->count = 0;
    c->alloc_next = 0;
    c->lru_head = -1;
    c->lru_tail = -1;
    return drained;
}

// ============================================================================
// 5. Fast-link / LTO upgrade state tracker (per-Pipe)
// ============================================================================
enum {
    VK_GPL_PIPE_EMPTY       = 0,
    VK_GPL_PIPE_FAST_LINKED = 1,
    VK_GPL_PIPE_LTO_QUEUED  = 2,
    VK_GPL_PIPE_LTO_READY   = 3,
};

typedef struct {
    _Atomic uint64_t handle;  // active VkPipeline handle (fast-linked, then atomically replaced by LTO)
    _Atomic int      stage;   // VK_GPL_PIPE_*
} VkGplPipeState;

static inline void vk_gpl_pipe_init(VkGplPipeState *ps) {
    atomic_store_explicit(&ps->handle, 0, memory_order_relaxed);
    atomic_store_explicit(&ps->stage, VK_GPL_PIPE_EMPTY, memory_order_relaxed);
}

static inline int vk_gpl_pipe_stage(const VkGplPipeState *ps) {
    return atomic_load_explicit(&ps->stage, memory_order_acquire);
}

static inline uint64_t vk_gpl_pipe_load(const VkGplPipeState *ps) {
    return atomic_load_explicit(&ps->handle, memory_order_acquire);
}

// Transition EMPTY -> FAST_LINKED and publish fast_handle.
static inline bool vk_gpl_pipe_publish_fast(VkGplPipeState *ps, uint64_t fast_handle) {
    if (!fast_handle) return false;
    uint64_t exp_h = 0;
    if (!atomic_compare_exchange_strong_explicit(&ps->handle, &exp_h, fast_handle,
                                                 memory_order_acq_rel, memory_order_acquire)) {
        return false;
    }
    int exp_s = VK_GPL_PIPE_EMPTY;
    if (!atomic_compare_exchange_strong_explicit(&ps->stage, &exp_s, VK_GPL_PIPE_FAST_LINKED,
                                                 memory_order_acq_rel, memory_order_acquire)) {
        return false;
    }
    return true;
}

// Transition FAST_LINKED -> LTO_QUEUED when enqueueing background LTO build.
static inline bool vk_gpl_pipe_mark_lto_queued(VkGplPipeState *ps) {
    int exp_s = VK_GPL_PIPE_FAST_LINKED;
    return atomic_compare_exchange_strong_explicit(&ps->stage, &exp_s, VK_GPL_PIPE_LTO_QUEUED,
                                                   memory_order_acq_rel, memory_order_acquire);
}

// Transition LTO_QUEUED -> LTO_READY and atomically swap handle.
// Returns the superseded fast-linked handle for deferred retirement, or 0 if not swapped.
static inline uint64_t vk_gpl_pipe_complete_lto(VkGplPipeState *ps, uint64_t lto_handle) {
    if (!lto_handle) return 0;
    int exp_s = VK_GPL_PIPE_LTO_QUEUED;
    if (!atomic_compare_exchange_strong_explicit(&ps->stage, &exp_s, VK_GPL_PIPE_LTO_READY,
                                                 memory_order_acq_rel, memory_order_acquire)) {
        return 0;
    }
    return atomic_exchange_explicit(&ps->handle, lto_handle, memory_order_acq_rel);
}

// Roll back LTO_QUEUED -> FAST_LINKED if the background LTO build fails (keeps fast-linked pipeline live).
static inline bool vk_gpl_pipe_fail_lto(VkGplPipeState *ps) {
    int exp_s = VK_GPL_PIPE_LTO_QUEUED;
    return atomic_compare_exchange_strong_explicit(&ps->stage, &exp_s, VK_GPL_PIPE_FAST_LINKED,
                                                   memory_order_acq_rel, memory_order_acquire);
}
