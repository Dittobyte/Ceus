// GPU compute ASTC LDR texture decoding (CEUS_VK_ASTC=auto|gpu|cpu|check).
// Pure-C11 mode/footprint/dispatch/scratch helpers are always available (for standalone unit tests
// without Vulkan headers); Vulkan entry points are declared when included after vk.h.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

enum {
    VK_ASTC_MODE_CPU   = 0,
    VK_ASTC_MODE_AUTO  = 1,
    VK_ASTC_MODE_GPU   = 2,
    VK_ASTC_MODE_CHECK = 3,
};

// Bounded device-local RGBA8 scratch buffer size (32 MiB). Textures whose single-mip RGBA8 footprint
// exceeds this cap fall back to the CPU ASTC decoder; multi-mip/multi-texture batches wrap around
// inside this 32 MiB buffer with a TRANSFER_READ -> SHADER_WRITE barrier.
#define VK_ASTC_SCRATCH_BYTES (32ull << 20)

static inline int vk_astc_parse_mode(const char *env) {
    if (!env || !*env || !strcmp(env, "auto")) return VK_ASTC_MODE_AUTO;
    if (!strcmp(env, "gpu")) return VK_ASTC_MODE_GPU;
    if (!strcmp(env, "cpu")) return VK_ASTC_MODE_CPU;
    if (!strcmp(env, "check")) return VK_ASTC_MODE_CHECK;
    return VK_ASTC_MODE_AUTO;
}

static inline const char *vk_astc_mode_name(int mode) {
    switch (mode) {
    case VK_ASTC_MODE_CPU:   return "cpu";
    case VK_ASTC_MODE_GPU:   return "gpu";
    case VK_ASTC_MODE_CHECK: return "check";
    default:                 return "auto";
    }
}

// Validates all 14 standard ASTC 2D block footprints.
static inline bool vk_astc_valid_block(uint8_t bw, uint8_t bh) {
    switch (((uint16_t)bw << 8) | bh) {
    case (4u << 8) | 4u:
    case (5u << 8) | 4u:
    case (5u << 8) | 5u:
    case (6u << 8) | 5u:
    case (6u << 8) | 6u:
    case (8u << 8) | 5u:
    case (8u << 8) | 6u:
    case (8u << 8) | 8u:
    case (10u << 8) | 5u:
    case (10u << 8) | 6u:
    case (10u << 8) | 8u:
    case (10u << 8) | 10u:
    case (12u << 8) | 10u:
    case (12u << 8) | 12u:
        return true;
    default:
        return false;
    }
}

// Overflow-safe RGBA8 byte size calculation for a w x h mip level.
static inline bool vk_astc_rgba_bytes(uint32_t w, uint32_t h, uint64_t *out_bytes) {
    if (!w || !h || !out_bytes) return false;
    uint64_t px = (uint64_t)w * (uint64_t)h;
    if (px > UINT64_MAX / 4ull) return false;
    *out_bytes = px * 4ull;
    return true;
}

// True when a w x h RGBA8 decode fits within cap_bytes (e.g. VK_ASTC_SCRATCH_BYTES).
static inline bool vk_astc_fits_scratch(uint32_t w, uint32_t h, uint64_t cap_bytes) {
    uint64_t bytes = 0;
    return vk_astc_rgba_bytes(w, h, &bytes) && bytes <= cap_bytes;
}

// Compute shader workgroup dispatch dimensions matching astc_decode_spv.h
// (local_size_x = 64, packing floor(64 / (bw*bh)) blocks per workgroup when bw*bh <= 64).
static inline bool vk_astc_dispatch_dims(uint32_t w, uint32_t h, uint8_t bw, uint8_t bh,
                                         uint32_t *gx, uint32_t *gy) {
    if (!w || !h || !gx || !gy || !vk_astc_valid_block(bw, bh)) return false;
    uint64_t bx = ((uint64_t)w + (uint64_t)bw - 1ull) / (uint64_t)bw;
    uint64_t by = ((uint64_t)h + (uint64_t)bh - 1ull) / (uint64_t)bh;
    if (bx > UINT32_MAX || by > UINT32_MAX) return false;
    uint32_t area = (uint32_t)bw * (uint32_t)bh;
    uint32_t bpw = area <= 64u ? (64u / area) : 1u;
    uint64_t x = (bx + (uint64_t)bpw - 1ull) / (uint64_t)bpw;
    if (x > UINT32_MAX) return false;
    *gx = (uint32_t)x;
    *gy = (uint32_t)by;
    return true;
}

// Bump allocator with wraparound inside a bounded scratch buffer of size cap.
// Sets *need_wrap_barrier = true when wrapping back to offset 0 (caller must emit
// TRANSFER_READ -> SHADER_WRITE barrier before overwriting).
static inline bool vk_astc_scratch_alloc(uint64_t *used, uint64_t need, uint64_t cap,
                                         uint64_t align, uint64_t *out_off,
                                         bool *need_wrap_barrier) {
    if (!used || !out_off || !need_wrap_barrier || !need || need > cap) return false;
    if (align < 16ull) align = 16ull;
    uint64_t mask = align - 1ull;
    uint64_t cur = *used;
    bool wrap = false;
    uint64_t off = 0;
    if (cur > cap || cur > UINT64_MAX - mask) {
        wrap = true;
    } else {
        off = (cur + mask) & ~mask;
        if (off > cap || need > cap - off) wrap = true;
    }
    if (wrap) {
        *out_off = 0;
        *used = need;
        *need_wrap_barrier = true;
    } else {
        *out_off = off;
        *used = off + need;
        *need_wrap_barrier = false;
    }
    return true;
}

#ifdef VK_VERSION_1_0
int vk_astc_mode(void);
bool vk_astc_can_decode(uint32_t w, uint32_t h, uint8_t bw, uint8_t bh);
uint64_t vk_astc_input_align(void);
bool vk_astc_record_decode(VkCommandBuffer cb, VkBuffer src_buf, uint64_t src_off, uint64_t src_size,
                           VkImage dst_img, uint32_t dst_mip, uint32_t dst_layer,
                           uint32_t w, uint32_t h, uint32_t copy_w, uint32_t copy_h,
                           uint8_t bw, uint8_t bh, bool srgb,
                           VkBuffer readback_buf, uint64_t readback_off);
void vk_astc_reset_batch(void);
void vk_astc_shutdown(void);
#endif
