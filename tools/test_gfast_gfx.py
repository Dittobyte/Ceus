"""The draws' device-local copies of guest memory (exec.c gfast_gfx_want / _emit / _back) against a small model of the GPU.

A copy may run while the draws recorded before it still read, unless a barrier waits for them: every fill used to start
at the buffer's first byte with no such barrier, and a text draw showed the next one's glyphs (#50, #67).
CC=<compiler> to choose one.
"""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
vk = (root / "runtime/nvn/vulkan/exec.c").read_text(encoding="utf-8")
sizes = vk[vk.index("#define GFAST_SIZE"):vk.index("static VkBuffer gfast_buf;")]
code = vk[vk.index("static uint64_t gfx_sig, gfx_seq"):vk.index("// After a storing dispatch: its ranges back")]

harness = r'''
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)
#define LOG(...) ((void)0)
#define ENV(n) NULL
#define GMAP_MAX 16
#define VK_STRUCTURE_TYPE_MEMORY_BARRIER_2 0
#define VK_STRUCTURE_TYPE_DEPENDENCY_INFO 0
#define VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT 1u
#define VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT 2u
#define VK_PIPELINE_STAGE_2_COPY_BIT 4u
#define VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT 7u
#define VK_ACCESS_2_MEMORY_READ_BIT 1u
#define VK_ACCESS_2_MEMORY_WRITE_BIT 2u
typedef int VkCommandBuffer, VkBuffer;
typedef uint32_t VkPipelineStageFlags2, VkAccessFlags2;
typedef struct { uint64_t srcOffset, dstOffset, size; } VkBufferCopy;
typedef struct { int sType; uint32_t srcStageMask, srcAccessMask, dstStageMask, dstAccessMask; } VkMemoryBarrier2;
typedef struct { int sType; uint32_t memoryBarrierCount; const VkMemoryBarrier2 *pMemoryBarriers; } VkDependencyInfo;
typedef struct { uint64_t addr, size; } Range;
''' + sizes + r'''
#define HEAP (96ull << 20)
#define WINDOW 0x7000000000ull
static VkBuffer gfast_buf = 1, gmem_buf = 2;
static bool maxwell_gmem_fast_gfx = true, gc_lazy, in_pass, gfx_back_pending;
static uint64_t gmem_lo, gmem_size = HEAP, gwin_base = WINDOW, gfast_gen, seq = 1;
static uint32_t gmap_tab[(GMAP_MAX + 1) * 4];
static struct { struct { struct { uint64_t code_addr; } stages[6]; } *program; } st;
static Range bound[2][16];
static const Range *sbufs(int stage) { return bound[stage]; }
static uint64_t vk_pending_seq(void) { return seq; }
static uint64_t gmem_heap_size(void) { return HEAP; }
static bool gmem_covers(uint64_t o, uint64_t n) { return o + n <= HEAP; }
static int gfast_info(void) { return 0; }
static void gw_note(const char *w, uint64_t a, uint64_t n, uint64_t c) { (void)w, (void)a, (void)n, (void)c; }

// The GPU: what the copy buffer holds, and which of its bytes the draws since the last barrier
// that waits for them may still read.
static uint32_t *dev, *heap;
static struct { uint64_t lo, hi; } reads[4096];
static int nreads, ncopies, nwaits;
static bool copied;  // (a copy no barrier has shown to the shaders yet)
static uint64_t dev_size;
static void rec_CmdPipelineBarrier2(VkCommandBuffer cb, const VkDependencyInfo *di) {
    const VkMemoryBarrier2 *b = di->pMemoryBarriers;
    (void)cb;
    CHECK(!in_pass);
    if ((b->srcStageMask & 1) && (b->dstStageMask & 4)) nreads = 0, nwaits++;
    if ((b->srcStageMask & 4) && (b->dstStageMask & 1)) copied = false;
}
static void gmem_copy(VkCommandBuffer cb, VkBuffer other, const VkBufferCopy *cp, int n, bool to_heap) {
    (void)cb;
    CHECK(!in_pass && other == gfast_buf);
    for (int i = 0; i < n; i++) {
        uint64_t h = to_heap ? cp[i].dstOffset : cp[i].srcOffset, d = to_heap ? cp[i].srcOffset : cp[i].dstOffset;
        CHECK(d + cp[i].size <= dev_size && h + cp[i].size <= HEAP);
        if (to_heap) { memcpy((char *)heap + h, (char *)dev + d, cp[i].size); continue; }
        CHECK(d >= dev_size - GFX_RING);  // (the dispatches' part is theirs)
        for (int k = 0; k < nreads; k++) CHECK(d + cp[i].size <= reads[k].lo || d >= reads[k].hi);  // (the bug)
        memcpy((char *)dev + d, (char *)heap + h, cp[i].size);
    }
    if (!to_heap) copied = true, ncopies++;
}
''' + code + r'''
static uint32_t *find(uint64_t addr) {  // (translate.c gfind)
    uint32_t g = (uint32_t)(addr - WINDOW);
    for (uint32_t i = 0; i < gmap_tab[GMAP_MAX * 4]; i++) {
        uint32_t o = g - gmap_tab[i * 4];
        if (g >= gmap_tab[i * 4] && o < gmap_tab[i * 4 + 1]) return dev + gmap_tab[i * 4 + 2] + (o >> 2);
    }
    return NULL;
}
static void draw(bool stores) {  // (draw_'s part)
    bool fill = gfast_gfx_want(3);
    if (gfx_back_pending || fill) {
        in_pass = false;
        if (gfx_back_pending) gfast_finish_gfx(0);
        gfast_gfx_emit(0);
    }
    in_pass = true;
    CHECK(!copied);
    for (int s = 0; s < 2; s++)
        for (int i = 0; i < 16; i++) {  // the draw reads its own data, all of it
            const Range *b = &bound[s][i];
            if (!b->size) continue;
            for (uint64_t o = 0; o < b->size; o += b->size > 65536 ? 65536 : 4) {
                uint32_t *p = find(b->addr + o);
                CHECK(p && *p == heap[(b->addr - WINDOW + o) / 4]);
            }
        }
    for (uint32_t i = 0; i < gmap_tab[GMAP_MAX * 4]; i++) {
        CHECK(nreads < 4096);
        uint64_t lo = 4ull * gmap_tab[i * 4 + 2];
        reads[nreads].lo = lo, reads[nreads++].hi = lo + gmap_tab[i * 4 + 1];
    }
    if (stores) gfast_gfx_back(3);
}
static void bind(int s, int i, uint64_t off, uint64_t size) { bound[s][i] = (Range){size ? WINDOW + off : 0, size}; }

int main(void) {
    dev_size = GFAST_SIZE + GFX_RING;
    dev = calloc(1, dev_size), heap = malloc(HEAP);
    CHECK(dev && heap);
    for (uint64_t i = 0; i < HEAP / 4; i++) heap[i] = (uint32_t)i * 2654435761u;

    // text: every draw its own glyph instances, one after the other, with no wait in between
    bind(1, 3, 0x100000, 64);
    for (int i = 0; i < 400; i++) { bind(0, 0, 0x4000 + (uint64_t)i * 0x340, 0x300 + (uint64_t)(i % 7) * 4); draw(false); }
    CHECK(ncopies == 400 && nwaits == 0);

    // the same ranges again in the same submission: no copy, and the table still finds them
    draw(false);
    CHECK(ncopies == 400);
    seq++; draw(false);        // (a new submission: copied again)
    gfast_gen++; draw(false);  // (after a dispatch, which may have stored to them)
    gfx_fill_invalid(); draw(false);
    CHECK(ncopies == 403 && nwaits == 0);

    // big ranges: the ring starts over, and only then a fill waits for the draws before it
    for (int i = 0; i < 40; i++) { bind(0, 1, (8ull << 20) + (uint64_t)(i % 5) * 0x500000, 0x4ffd00); draw(false); }
    CHECK(ncopies == 443 && nwaits >= 5 && nwaits <= 7);

    // a storing draw's result goes to the heap from where its fill was, the next draw's fill already asked for
    bind(0, 1, 0, 0);
    bind(1, 3, 0x200010, 16);
    draw(true);
    *find(WINDOW + 0x200014) = 0xC0DE;
    bind(1, 3, 0x300000, 16);
    draw(false);
    CHECK(heap[0x200014 / 4] == 0xC0DE && !gfx_back_pending);

    // more than the ring holds: the heap (an empty table), and the last fill is left alone
    int before = ncopies;
    bind(0, 2, 40ull << 20, GFX_RING + 4);
    CHECK(!gfast_gfx_want(3) && !gmap_tab[GMAP_MAX * 4] && !gfx_active);
    bind(0, 2, 0, 0);
    draw(false);
    CHECK(ncopies == before);
    puts("PASS: a draw's copy of guest memory is never overwritten while it may be read");
}
'''

with tempfile.TemporaryDirectory(prefix="ceus-gfast-") as tmp:
    src = Path(tmp) / "gfast.c"
    src.write_text(harness, encoding="utf-8")
    exe = Path(tmp) / ("gfast.exe" if os.name == "nt" else "gfast")
    subprocess.run(shlex.split(os.environ.get("CC", "clang")) + ["-std=gnu11", "-O1", "-Wall", "-Wno-unused",
                   str(src), "-o", str(exe)], check=True)
    raise SystemExit(subprocess.run([exe]).returncode)
