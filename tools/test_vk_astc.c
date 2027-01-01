// Standalone C11 unit tests for GPU compute ASTC helpers, SPIR-V payload, and CPU reference decoder.
// Build & run:
//   clang -std=c11 -O2 -Wall -Wextra -Werror -Iruntime tools/test_vk_astc.c runtime/nvn/astc.c -o test_vk_astc.exe
//   ./test_vk_astc.exe
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nvn/astc.h"
#include "nvn/vulkan/vk_astc.h"
#include "nvn/vulkan/astc_decode_spv.h"

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg) do { \
    if (cond) { g_pass++; } \
    else { g_fail++; fprintf(stderr, "FAIL (%s:%d): %s\n", __FILE__, __LINE__, (msg)); } \
} while (0)

static void test_parse_mode(void) {
    CHECK(vk_astc_parse_mode(NULL) == VK_ASTC_MODE_AUTO, "NULL -> auto");
    CHECK(vk_astc_parse_mode("") == VK_ASTC_MODE_AUTO, "empty -> auto");
    CHECK(vk_astc_parse_mode("auto") == VK_ASTC_MODE_AUTO, "auto -> auto");
    CHECK(vk_astc_parse_mode("gpu") == VK_ASTC_MODE_GPU, "gpu -> gpu");
    CHECK(vk_astc_parse_mode("cpu") == VK_ASTC_MODE_CPU, "cpu -> cpu");
    CHECK(vk_astc_parse_mode("check") == VK_ASTC_MODE_CHECK, "check -> check");
    CHECK(vk_astc_parse_mode("invalid") == VK_ASTC_MODE_AUTO, "invalid -> auto");
    CHECK(vk_astc_parse_mode("GPU") == VK_ASTC_MODE_AUTO, "case-sensitive fallback -> auto");
    CHECK(strcmp(vk_astc_mode_name(VK_ASTC_MODE_AUTO), "auto") == 0, "mode_name auto");
    CHECK(strcmp(vk_astc_mode_name(VK_ASTC_MODE_GPU), "gpu") == 0, "mode_name gpu");
    CHECK(strcmp(vk_astc_mode_name(VK_ASTC_MODE_CPU), "cpu") == 0, "mode_name cpu");
    CHECK(strcmp(vk_astc_mode_name(VK_ASTC_MODE_CHECK), "check") == 0, "mode_name check");
}

static void test_spv_header(void) {
    size_t nwords = sizeof(astc_decode_spv) / sizeof(astc_decode_spv[0]);
    CHECK(sizeof(astc_decode_spv) % 4u == 0, "SPIR-V byte size 4-byte aligned");
    CHECK(nwords >= 5u, "SPIR-V has header words");
    CHECK(astc_decode_spv[0] == 0x07230203u, "SPIR-V magic 0x07230203");
    CHECK(astc_decode_spv[1] == 0x00010300u, "SPIR-V version 1.3");
    CHECK(astc_decode_spv[3] > 0u, "SPIR-V bound > 0");
    CHECK(astc_decode_spv[4] == 0u, "SPIR-V schema == 0");
}

static void test_valid_blocks(void) {
    static const uint8_t valid[14][2] = {
        {4, 4}, {5, 4}, {5, 5}, {6, 5}, {6, 6}, {8, 5}, {8, 6},
        {8, 8}, {10, 5}, {10, 6}, {10, 8}, {10, 10}, {12, 10}, {12, 12},
    };
    int count = 0;
    for (int bw = 0; bw <= 16; bw++) {
        for (int bh = 0; bh <= 16; bh++) {
            bool expect = false;
            for (int k = 0; k < 14; k++) {
                if (valid[k][0] == bw && valid[k][1] == bh) { expect = true; break; }
            }
            bool got = vk_astc_valid_block((uint8_t)bw, (uint8_t)bh);
            CHECK(got == expect, "vk_astc_valid_block table match");
            if (got) count++;
        }
    }
    CHECK(count == 14, "exactly 14 valid ASTC 2D footprints");
    CHECK(!vk_astc_valid_block(0, 0), "0x0 invalid");
    CHECK(!vk_astc_valid_block(3, 3), "3x3 invalid");
    CHECK(!vk_astc_valid_block(7, 7), "7x7 invalid");
    CHECK(!vk_astc_valid_block(16, 16), "16x16 invalid");
}

static void test_dispatch_and_scratch(void) {
    uint32_t gx = 0, gy = 0;
    uint64_t bytes = 0;

    // 1x1 with 4x4: bx=1, by=1, bpw=4 -> gx=1, gy=1
    CHECK(vk_astc_dispatch_dims(1, 1, 4, 4, &gx, &gy) && gx == 1 && gy == 1, "1x1 @ 4x4");
    CHECK(vk_astc_rgba_bytes(1, 1, &bytes) && bytes == 4ull, "1x1 rgba bytes");
    CHECK(vk_astc_fits_scratch(1, 1, VK_ASTC_SCRATCH_BYTES), "1x1 fits scratch");

    // 4x4 with 4x4: bx=1, by=1, bpw=4 -> gx=1, gy=1
    CHECK(vk_astc_dispatch_dims(4, 4, 4, 4, &gx, &gy) && gx == 1 && gy == 1, "4x4 @ 4x4");

    // 13x17 with 4x4: bx=4, by=5, bpw=4 -> gx=1, gy=5
    CHECK(vk_astc_dispatch_dims(13, 17, 4, 4, &gx, &gy) && gx == 1 && gy == 5, "13x17 @ 4x4");
    // 13x17 with 5x5: bx=3, by=4, bpw=floor(64/25)=2 -> gx=2, gy=4
    CHECK(vk_astc_dispatch_dims(13, 17, 5, 5, &gx, &gy) && gx == 2 && gy == 4, "13x17 @ 5x5");
    // 13x17 with 12x12: bx=2, by=2, bpw=1 -> gx=2, gy=2
    CHECK(vk_astc_dispatch_dims(13, 17, 12, 12, &gx, &gy) && gx == 2 && gy == 2, "13x17 @ 12x12");

    // 2048x2048 RGBA8 = 16 MiB <= 32 MiB
    CHECK(vk_astc_dispatch_dims(2048, 2048, 8, 8, &gx, &gy) && gx == 256 && gy == 256, "2048x2048 @ 8x8");
    CHECK(vk_astc_rgba_bytes(2048, 2048, &bytes) && bytes == (16ull << 20), "2048x2048 == 16 MiB");
    CHECK(vk_astc_fits_scratch(2048, 2048, VK_ASTC_SCRATCH_BYTES), "2048x2048 fits 32 MiB");

    // 4096x4096 RGBA8 = 64 MiB > 32 MiB -> falls back to CPU
    CHECK(vk_astc_rgba_bytes(4096, 4096, &bytes) && bytes == (64ull << 20), "4096x4096 == 64 MiB");
    CHECK(!vk_astc_fits_scratch(4096, 4096, VK_ASTC_SCRATCH_BYTES), "4096x4096 exceeds 32 MiB cap");

    // Overflow near UINT32_MAX
    CHECK(!vk_astc_rgba_bytes(UINT32_MAX, UINT32_MAX, &bytes), "UINT32_MAX^2 * 4 overflows safely");
    CHECK(!vk_astc_fits_scratch(UINT32_MAX, UINT32_MAX, VK_ASTC_SCRATCH_BYTES), "UINT32_MAX does not fit");
    CHECK(!vk_astc_dispatch_dims(0, 16, 4, 4, &gx, &gy), "zero width rejected");
    CHECK(!vk_astc_dispatch_dims(16, 0, 4, 4, &gx, &gy), "zero height rejected");
    CHECK(!vk_astc_dispatch_dims(16, 16, 7, 7, &gx, &gy), "invalid block rejected");

    // Bump allocator & wraparound math
    uint64_t used = 0, off = 0;
    bool wrapped = false;
    CHECK(vk_astc_scratch_alloc(&used, 16ull << 20, VK_ASTC_SCRATCH_BYTES, 16, &off, &wrapped) &&
          off == 0 && used == (16ull << 20) && !wrapped, "first 16 MiB alloc at 0");
    CHECK(vk_astc_scratch_alloc(&used, 16ull << 20, VK_ASTC_SCRATCH_BYTES, 16, &off, &wrapped) &&
          off == (16ull << 20) && used == (32ull << 20) && !wrapped, "second 16 MiB alloc at 16 MiB");
    CHECK(vk_astc_scratch_alloc(&used, 1024, VK_ASTC_SCRATCH_BYTES, 16, &off, &wrapped) &&
          off == 0 && used == 1024 && wrapped, "wraparound triggers barrier and resets to 0");
    CHECK(vk_astc_scratch_alloc(&used, 4, VK_ASTC_SCRATCH_BYTES, 16, &off, &wrapped) &&
          off == 1024 && used == 1028 && !wrapped, "aligned follow-up alloc");
    CHECK(vk_astc_scratch_alloc(&used, 4, VK_ASTC_SCRATCH_BYTES, 16, &off, &wrapped) &&
          off == 1040 && used == 1044 && !wrapped, "16-byte alignment rounds up 1028 -> 1040");
    CHECK(!vk_astc_scratch_alloc(&used, (32ull << 20) + 4, VK_ASTC_SCRATCH_BYTES, 16, &off, &wrapped),
          "oversized alloc > 32 MiB rejected");
    CHECK(!vk_astc_scratch_alloc(&used, 0, VK_ASTC_SCRATCH_BYTES, 16, &off, &wrapped),
          "zero-byte alloc rejected");
}

static void test_cpu_astc_void_extent(void) {
    // Valid 2D LDR ASTC void-extent block (solid colour):
    // bits[0..8] = 0b111111100 (0x1FC), bit[9] = 0 (LDR), bits[10..11] = 0b11 (reserved 1s),
    // bits[12..63] = all 1s (0xFFFF for min_s, max_s, min_t, max_t => constant colour void-extent),
    // bytes[8..15] = uint16_le RGBA16 UNORM: R=0x2020 (~32), G=0x8080 (~128), B=0xC0C0 (~192), A=0xFFFF (255).
    uint8_t blk[16] = {
        0xFC, 0xFD, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0x20, 0x20, 0x80, 0x80, 0xC0, 0xC0, 0xFF, 0xFF,
    };
    uint8_t rgba[4 * 4 * 4];
    memset(rgba, 0, sizeof rgba);
    astc_decode_ldr(blk, 4, 4, 4, 4, false, rgba);
    bool exact = true;
    for (int i = 0; i < 16; i++) {
        if (rgba[i * 4 + 0] != 0x20 || rgba[i * 4 + 1] != 0x80 ||
            rgba[i * 4 + 2] != 0xC0 || rgba[i * 4 + 3] != 0xFF) {
            exact = false;
            break;
        }
    }
    CHECK(exact, "CPU astc_decode_ldr decodes solid-color 4x4 void-extent block bit-accurately");

    memset(rgba, 0, sizeof rgba);
    astc_decode_ldr(blk, 4, 4, 4, 4, true, rgba);
    bool exact_srgb = true;
    for (int i = 0; i < 16; i++) {
        if (rgba[i * 4 + 0] != 0x20 || rgba[i * 4 + 1] != 0x80 ||
            rgba[i * 4 + 2] != 0xC0 || rgba[i * 4 + 3] != 0xFF) {
            exact_srgb = false;
            break;
        }
    }
    CHECK(exact_srgb, "CPU astc_decode_ldr (sRGB) decodes solid-color 4x4 void-extent block bit-accurately");
}

int main(void) {
    test_parse_mode();
    test_spv_header();
    test_valid_blocks();
    test_dispatch_and_scratch();
    test_cpu_astc_void_extent();
    printf("test_vk_astc: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
