// Pure-C Vulkan replay CPU performance helpers (self-contained, unit-tested in tools/test_vk_exec_perf.c).
//
// Implements 4 replay optimizations for runtime/nvn/vulkan/exec.c:
//   1. Overflow-free 64-bit ns_to_gpu_ticks (avoids 128-bit __udivti3).
//   2. Selective range invalidation for guest_copy on CMD_UPDATE_UNIFORM_BUFFER (CEUS_VK_GCOPY_RANGE).
//   3. 4-way LRU SetCache, fragment descriptor fast-skip (CEUS_VK_FRAG_SKIP),
//      and redundant vkCmdBindDescriptorSets filter (CEUS_VK_BIND_FILTER).
//   4. Dirty-tracked draw_() shader key fields (CEUS_VK_DRAWCUT).
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum {
    VK_PERF_OFF   = 0,
    VK_PERF_ON    = 1,
    VK_PERF_CHECK = 2,
};

#define VK_PERF_GCOPY_RANGE_DEFAULT VK_PERF_OFF
#define VK_PERF_FRAG_SKIP_DEFAULT   VK_PERF_ON
#define VK_PERF_BIND_FILTER_DEFAULT VK_PERF_ON
#define VK_PERF_DRAWCUT_DEFAULT     VK_PERF_ON

static inline int vk_perf_parse_mode(const char *env_val, int default_mode) {
    if (!env_val || !env_val[0]) return default_mode;
    if (strcmp(env_val, "check") == 0) return VK_PERF_CHECK;
    return atoi(env_val) != 0 ? VK_PERF_ON : VK_PERF_OFF;
}

// ============================================================================
// 1. Fast GPU tick conversion (614.4 MHz Switch GPU clock: ns * 384 / 625)
// ============================================================================
// Exact for all uint64_t ns in [0, UINT64_MAX]:
//   (UINT64_MAX / 625) * 384 + ((624 * 384) / 625) = 11333679558887148671 < UINT64_MAX.
static inline uint64_t vk_exec_ns_to_gpu_ticks(uint64_t ns) {
    return (ns / 625ull) * 384ull + ((ns % 625ull) * 384ull) / 625ull;
}

// ============================================================================
// 2. Selective range invalidation for guest_copy (CEUS_VK_GCOPY_RANGE)
// ============================================================================
#define VK_PERF_GCOPY_TAB 4096

// Exact overflow-free overlap test for half-open intervals [a_addr, a_addr + a_size)
// and [b_addr, b_addr + b_size). Empty intervals (size == 0) never overlap.
static inline bool vk_perf_ranges_overlap(uint64_t a_addr, uint64_t a_size,
                                          uint64_t b_addr, uint64_t b_size) {
    if (a_size == 0 || b_size == 0) return false;
    if (a_addr <= b_addr) return (b_addr - a_addr) < a_size;
    return (a_addr - b_addr) < b_size;
}

static inline uint32_t vk_perf_gcopy_slot(uint64_t addr, uint64_t size) {
    uint64_t h = (addr * 0x9E3779B97F4A7C15ull) ^ (size * 0xC2B2AE3D27D4EB4Full);
    return (uint32_t)(h ^ (h >> 32)) & (VK_PERF_GCOPY_TAB - 1);
}

typedef struct {
    uint64_t addr, size, seq;
} VkPerfGcopyMeta;

typedef struct {
    VkPerfGcopyMeta meta[VK_PERF_GCOPY_TAB];
    uint64_t live_seq;
    uint32_t live_n;
    uint16_t live[VK_PERF_GCOPY_TAB];
    uint8_t  in_live[VK_PERF_GCOPY_TAB];
    uint64_t gcopy_writes;
    uint64_t stat_range_calls;
    uint64_t stat_range_invalidated;
    uint64_t stat_range_preserved;
} VkPerfGcopy;

static inline void vk_perf_gcopy_reset_live(VkPerfGcopy *gc, uint64_t seq) {
    for (uint32_t i = 0; i < gc->live_n; i++) gc->in_live[gc->live[i]] = 0;
    gc->live_n = 0;
    gc->live_seq = seq;
}

static inline bool vk_perf_gcopy_hit(const VkPerfGcopy *gc, uint32_t slot,
                                     uint64_t seq, uint64_t addr, uint64_t size) {
    const VkPerfGcopyMeta *m = &gc->meta[slot];
    return m->seq == seq && m->addr == addr && m->size == size;
}

static inline void vk_perf_gcopy_store(VkPerfGcopy *gc, uint32_t slot,
                                       uint64_t seq, uint64_t addr, uint64_t size) {
    if (gc->live_seq != seq) vk_perf_gcopy_reset_live(gc, seq);
    gc->meta[slot].addr = addr;
    gc->meta[slot].size = size;
    gc->meta[slot].seq  = seq;
    gc->gcopy_writes++;
    if (!gc->in_live[slot]) {
        gc->in_live[slot] = 1;
        gc->live[gc->live_n++] = (uint16_t)slot;
    }
}

// Invalidate only live entries overlapping [addr, addr + size) for cur_seq.
// Returns the number of invalidated slots.
static inline uint32_t vk_perf_gcopy_invalidate_range(VkPerfGcopy *gc, uint64_t cur_seq,
                                                      uint64_t addr, uint64_t size) {
    gc->stat_range_calls++;
    if (size == 0) {
        if (gc->live_seq == cur_seq) gc->stat_range_preserved += gc->live_n;
        return 0;
    }
    if (gc->live_seq != cur_seq) {
        vk_perf_gcopy_reset_live(gc, cur_seq);
        return 0;
    }
    uint32_t inv = 0, pres = 0;
    uint32_t i = 0;
    while (i < gc->live_n) {
        uint16_t slot = gc->live[i];
        VkPerfGcopyMeta *m = &gc->meta[slot];
        if (m->seq != cur_seq) {
            gc->in_live[slot] = 0;
            gc->live[i] = gc->live[--gc->live_n];
            continue;
        }
        if (vk_perf_ranges_overlap(m->addr, m->size, addr, size)) {
            m->seq = cur_seq ^ 1ull;  // guaranteed != cur_seq
            gc->in_live[slot] = 0;
            gc->live[i] = gc->live[--gc->live_n];
            inv++;
        } else {
            pres++;
            i++;
        }
    }
    gc->stat_range_invalidated += inv;
    gc->stat_range_preserved += pres;
    return inv;
}

// ============================================================================
// 3A. 4-Way LRU SetCache
// ============================================================================
#define VK_PERF_SCACHE_WAYS 4
#define VK_PERF_MAX_BIND    96

typedef struct {
    uint32_t binding, type;
    uint64_t a, b, c;
} VkPerfSetEnt;

typedef struct {
    uint64_t seq;
    uint32_t view_gen, ds_gen;
    int      n;
    uint64_t set_handle;
    uint32_t lru_tick;
    VkPerfSetEnt e[VK_PERF_MAX_BIND];
} VkPerfSetCacheWay;

typedef struct {
    uint32_t clock;
    VkPerfSetCacheWay ways[VK_PERF_SCACHE_WAYS];
} VkPerfSetCache;

static inline uint64_t vk_perf_scache_lookup(VkPerfSetCache *sc, uint64_t seq,
                                             uint32_t view_gen, uint32_t ds_gen,
                                             int n, const VkPerfSetEnt *e) {
    for (int w = 0; w < VK_PERF_SCACHE_WAYS; w++) {
        VkPerfSetCacheWay *way = &sc->ways[w];
        if (way->set_handle && way->seq == seq && way->view_gen == view_gen &&
            way->ds_gen == ds_gen && way->n == n &&
            (n == 0 || memcmp(way->e, e, (size_t)n * sizeof e[0]) == 0)) {
            way->lru_tick = ++sc->clock;
            return way->set_handle;
        }
    }
    return 0;
}

static inline void vk_perf_scache_insert(VkPerfSetCache *sc, uint64_t seq,
                                         uint32_t view_gen, uint32_t ds_gen,
                                         int n, const VkPerfSetEnt *e, uint64_t set_handle) {
    int victim = 0;
    uint32_t best_age = 0;
    bool found_free = false;
    for (int w = 0; w < VK_PERF_SCACHE_WAYS; w++) {
        VkPerfSetCacheWay *way = &sc->ways[w];
        if (!way->set_handle || way->seq != seq || way->view_gen != view_gen || way->ds_gen != ds_gen) {
            victim = w;
            found_free = true;
            break;
        }
        uint32_t age = (uint32_t)(sc->clock - way->lru_tick);
        if (w == 0 || age > best_age) {
            best_age = age;
            victim = w;
        }
    }
    (void)found_free;
    VkPerfSetCacheWay *dst = &sc->ways[victim];
    dst->set_handle = set_handle;
    dst->seq        = seq;
    dst->view_gen   = view_gen;
    dst->ds_gen     = ds_gen;
    dst->n          = n;
    dst->lru_tick   = ++sc->clock;
    if (n > 0) memcpy(dst->e, e, (size_t)n * sizeof e[0]);
}

// ============================================================================
// 3B. Fragment Descriptor Fast-Skip (CEUS_VK_FRAG_SKIP)
// ============================================================================
#define VK_PERF_TINT_FLOATS 16

typedef struct {
    uint64_t prog;
    uint64_t seq;
    uint64_t frame;
    uint64_t water_depth;
    uint64_t rt_depth;
    uint64_t tpool;
    uint64_t spool;
    uint32_t bind_gen;
    uint32_t exec_gen;
    uint32_t view_gen;
    uint32_t ds_gen;
    uint32_t nfeedback;
    uint32_t naliases;
    int32_t  shadow_sharp;
    uint32_t _pad;
} VkPerfFragTexKey;

typedef struct {
    VkPerfFragTexKey tex;
    uint64_t set_seq;
    uint64_t code_addr;
    uint64_t gcopy_gen;
    uint64_t gcopy_inv;
    uint64_t gcopy_writes;
    uint64_t gmem_heap;
    uint64_t snap_copies;
    uint64_t gmem_buf;
    uint64_t gfast_buf;
    float    rs0[4];
    float    mirror_w;
    float    alpha_ref;
    int32_t  fov;
    uint8_t  lean;
    uint8_t  _pad[3];
    float    tint[VK_PERF_TINT_FLOATS];
} VkPerfFragSetKey;

typedef struct {
    bool valid;
    bool tex_valid;
    VkPerfFragSetKey key;
    uint64_t fset;
    uint32_t ndyn;
    uint32_t dyn[VK_PERF_MAX_BIND];
    uint64_t stat_tex_hits;
    uint64_t stat_tex_misses;
    uint64_t stat_set_hits;
    uint64_t stat_set_misses;
} VkPerfFragSkip;

static inline void vk_perf_frag_forget(VkPerfFragSkip *fs) {
    fs->valid = false;
    fs->tex_valid = false;
}

static inline bool vk_perf_frag_tex_match(const VkPerfFragSkip *fs, const VkPerfFragTexKey *k) {
    if (!fs->tex_valid || k->nfeedback != 0 || k->naliases != 0) return false;
    return memcmp(&fs->key.tex, k, sizeof *k) == 0;
}

static inline bool vk_perf_frag_set_match(const VkPerfFragSkip *fs, const VkPerfFragSetKey *k) {
    if (!fs->valid || k->tex.nfeedback != 0 || k->tex.naliases != 0) return false;
    return memcmp(&fs->key, k, sizeof *k) == 0;
}

static inline void vk_perf_frag_store_tex(VkPerfFragSkip *fs, const VkPerfFragTexKey *k, bool cacheable) {
    if (!cacheable || k->nfeedback != 0 || k->naliases != 0) {
        fs->tex_valid = false;
        fs->valid = false;
        return;
    }
    if (!fs->tex_valid || memcmp(&fs->key.tex, k, sizeof *k) != 0)
        fs->valid = false;
    fs->key.tex = *k;
    fs->tex_valid = true;
}

static inline void vk_perf_frag_store_set(VkPerfFragSkip *fs, const VkPerfFragSetKey *k,
                                          uint64_t fset, uint32_t ndyn, const uint32_t *dyn,
                                          bool cacheable) {
    if (!cacheable || k->tex.nfeedback != 0 || k->tex.naliases != 0 || ndyn > VK_PERF_MAX_BIND) {
        fs->valid = false;
        fs->tex_valid = false;
        return;
    }
    fs->key = *k;
    fs->fset = fset;
    fs->ndyn = ndyn;
    if (ndyn > 0) memcpy(fs->dyn, dyn, (size_t)ndyn * sizeof(uint32_t));
    fs->tex_valid = true;
    fs->valid = true;
}

// ============================================================================
// 3C. Redundant vkCmdBindDescriptorSets Filter (CEUS_VK_BIND_FILTER)
// ============================================================================
#define VK_PERF_MAX_DYN (2 * VK_PERF_MAX_BIND)

typedef struct {
    bool     valid;
    uint64_t layout;
    uint64_t ds[2];
    uint32_t ndyn;
    uint32_t dyn[VK_PERF_MAX_DYN];
    uint64_t stat_hits;
    uint64_t stat_misses;
} VkPerfBindFilter;

static inline void vk_perf_bind_filter_forget(VkPerfBindFilter *bf) {
    bf->valid = false;
}

// Returns true if vkCmdBindDescriptorSets must be emitted, false if redundant and skipped.
static inline bool vk_perf_bind_filter_need(VkPerfBindFilter *bf, int mode,
                                            uint64_t layout, uint64_t ds0, uint64_t ds1,
                                            uint32_t ndyn, const uint32_t *dyn) {
    if (mode == VK_PERF_OFF) {
        bf->valid = false;
        bf->stat_misses++;
        return true;
    }
    bool same = bf->valid &&
                bf->layout == layout &&
                bf->ds[0] == ds0 &&
                bf->ds[1] == ds1 &&
                bf->ndyn == ndyn &&
                (ndyn == 0 || (ndyn <= VK_PERF_MAX_DYN &&
                               memcmp(bf->dyn, dyn, (size_t)ndyn * sizeof(uint32_t)) == 0));
    if (same) {
        bf->stat_hits++;
        return mode == VK_PERF_CHECK;  // re-emit in check mode, skip in on mode
    }
    bf->stat_misses++;
    if (ndyn <= VK_PERF_MAX_DYN) {
        bf->valid = true;
        bf->layout = layout;
        bf->ds[0] = ds0;
        bf->ds[1] = ds1;
        bf->ndyn = ndyn;
        if (ndyn > 0) memcpy(bf->dyn, dyn, (size_t)ndyn * sizeof(uint32_t));
    } else {
        bf->valid = false;
    }
    return true;
}

// ============================================================================
// 4. Dirty-Tracked draw_() Keys (CEUS_VK_DRAWCUT)
// ============================================================================
typedef struct {
    bool     attr_valid;
    int      attr_n;
    uint8_t  attr_kind[16];

    bool     rt_valid;
    int      rt_n;
    uint8_t  rt_kind[8];

    bool     slots_valid[2];
    uint32_t slots_exec_gen[2];
    uint32_t slots_view_gen[2];
    uint64_t slots_tpool[2];
    uint32_t stencil_slots[2];
    uint32_t sint_slots[2];

    uint64_t stat_attr_hits,  stat_attr_misses;
    uint64_t stat_rt_hits,    stat_rt_misses;
    uint64_t stat_slots_hits, stat_slots_misses;
} VkPerfDrawCut;

static inline void vk_perf_drawcut_reset(VkPerfDrawCut *dc) {
    dc->attr_valid = false;
    dc->rt_valid = false;
    dc->slots_valid[0] = false;
    dc->slots_valid[1] = false;
}

static inline void vk_perf_drawcut_dirty_attr(VkPerfDrawCut *dc) {
    dc->attr_valid = false;
}

static inline void vk_perf_drawcut_dirty_rt(VkPerfDrawCut *dc) {
    dc->rt_valid = false;
}

static inline void vk_perf_drawcut_dirty_slots(VkPerfDrawCut *dc, int stage) {
    if (stage < 0) {
        dc->slots_valid[0] = false;
        dc->slots_valid[1] = false;
    } else if (stage < 2) {
        dc->slots_valid[stage] = false;
    }
}

static inline bool vk_perf_drawcut_attr_hit(const VkPerfDrawCut *dc, int nattrib) {
    return dc->attr_valid && dc->attr_n == nattrib;
}

static inline void vk_perf_drawcut_attr_store(VkPerfDrawCut *dc, int nattrib, const uint8_t kind[16]) {
    dc->attr_n = nattrib;
    memcpy(dc->attr_kind, kind, 16);
    dc->attr_valid = true;
}

static inline bool vk_perf_drawcut_rt_hit(const VkPerfDrawCut *dc, int ncolor) {
    return dc->rt_valid && dc->rt_n == ncolor;
}

static inline void vk_perf_drawcut_rt_store(VkPerfDrawCut *dc, int ncolor, const uint8_t kind[8]) {
    dc->rt_n = ncolor;
    memcpy(dc->rt_kind, kind, 8);
    dc->rt_valid = true;
}

static inline bool vk_perf_drawcut_slots_hit(const VkPerfDrawCut *dc, int stage,
                                             uint32_t exec_gen, uint32_t view_gen, uint64_t tpool) {
    if (stage < 0 || stage >= 2) return false;
    return dc->slots_valid[stage] &&
           dc->slots_exec_gen[stage] == exec_gen &&
           dc->slots_view_gen[stage] == view_gen &&
           dc->slots_tpool[stage] == tpool;
}

static inline void vk_perf_drawcut_slots_store(VkPerfDrawCut *dc, int stage,
                                               uint32_t exec_gen, uint32_t view_gen, uint64_t tpool,
                                               uint32_t stencil_mask, uint32_t sint_mask) {
    if (stage < 0 || stage >= 2) return;
    dc->slots_exec_gen[stage] = exec_gen;
    dc->slots_view_gen[stage] = view_gen;
    dc->slots_tpool[stage]    = tpool;
    dc->stencil_slots[stage]  = stencil_mask;
    dc->sint_slots[stage]     = sint_mask;
    dc->slots_valid[stage]    = true;
}
