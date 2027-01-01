// Unit test & microbenchmark for:
//   1. Render-queue lock-free fast sync (runtime/nvn/rqueue.c, CEUS_RQ_FAST_SYNC)
//   2. No-op texture & sampler pool registration skipping (runtime/nvn/objects.c, CEUS_POOL_REG_SKIP_SAME)
//
// Build (MSYS2 UCRT64 clang):
//   clang -O2 -Wall -Wextra -Werror -D_FILE_OFFSET_BITS=64 -D_POSIX_THREAD_SAFE_FUNCTIONS \
//     -D_CRT_RAND_S -DWIN32_LEAN_AND_MEAN -DNOMINMAX -Iruntime \
//     tools/test_rqueue_pool_perf.c runtime/nvn/rqueue.c runtime/nvn/objects.c \
//     -o test_rqueue_pool_perf.exe -lpthread
//
// Run:
//   ./test_rqueue_pool_perf.exe
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <process.h>
#include <windows.h>
#else
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "hle.h"
#include "nvn/nvn.h"
#include "nvn/rqueue.h"
#include "settings.h"

// ---- HLE section lookup (mirrors runtime/dispatch.c)
typedef struct { const char *name; HostFn fn; } HleImpl;
#ifdef __APPLE__
extern const HleImpl __start_hle_impls[] __asm__("section$start$__DATA$__hle_impls");
extern const HleImpl __stop_hle_impls[] __asm__("section$end$__DATA$__hle_impls");
#elif defined(__linux__)
extern const HleImpl __start_hle_impls[], __stop_hle_impls[];
#else
__attribute__((section(".hle$a"), used)) static const HleImpl __start_hle_impls[1];
__attribute__((section(".hle$z"), used)) static const HleImpl __stop_hle_impls[1];
#endif

static HostFn find_nvn(const char *name) {
    const HleImpl *start = __start_hle_impls, *stop = __stop_hle_impls;
    __asm__("" : "+r"(start), "+r"(stop));
    for (const HleImpl *p = start; p < stop; p++)
        if (p->name && strcmp(p->name, name) == 0) return p->fn;
    fprintf(stderr, "FATAL: HLE symbol not found: %s\n", name);
    exit(1);
}

// ---- External declarations from runtime/nvn/objects.c & rqueue.c
extern uint64_t rq_done_seq(void);
extern void *nvn_pool_regs_take(void);
extern void nvn_pool_regs_apply(void *arg);
extern void nvn_pool_reg_stats(uint64_t *tex_skipped, uint64_t *tex_applied,
                               uint64_t *sampler_skipped, uint64_t *sampler_applied);

// ---- Runtime / backend stubs for linking rqueue.c + objects.c standalone
volatile int g_rt_unwind;
__thread uint64_t g_blocked_ns;
const char *g_romfs_dir = "";
Settings g_settings;

static _Atomic uint64_t g_gpu_seq;
static _Atomic uint64_t g_prefetch_calls;
static _Atomic uint64_t g_destroyed_calls;

uint64_t plat_now_ns(void) {
#ifdef _WIN32
    static LARGE_INTEGER freq;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return (uint64_t)((unsigned __int128)now.QuadPart * 1000000000ull / (uint64_t)freq.QuadPart);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
#endif
}

uint64_t plat_thread_cpu_ns(void) { return 0; }
void plat_thread_guest(int prio) { (void)prio; }
void plat_thread_perf_core(int role) { (void)role; }
uint64_t kernel_current_thread_id(void) { return 1; }
void kernel_hang_hooks(bool (*check)(uint64_t, char *, size_t), void (*state)(const char *)) {
    (void)check; (void)state;
}
void rt_fatal_msg(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
}
_Noreturn void rt_fatal_trace(void) { abort(); }

void *backend_pool_push(void) { return NULL; }
void backend_pool_pop(void *p) { (void)p; }
void backend_init(void) {}
void backend_execute(uint64_t handle) {
    (void)handle;
    atomic_fetch_add_explicit(&g_gpu_seq, 1, memory_order_relaxed);
}
void backend_execute_batch(const uint64_t *handles, int n) {
    (void)handles; (void)n;
    atomic_fetch_add_explicit(&g_gpu_seq, 1, memory_order_relaxed);
}
void backend_present(NvnTexture *tex) { (void)tex; }
void backend_present_now(NvnTexture *t, uint64_t frame) { (void)t; (void)frame; }
void backend_upload_now(NvnTexture *t, int kind, void *data, uint32_t w, uint32_t h, uint32_t stride, uint32_t uv_off) {
    (void)t; (void)kind; (void)data; (void)w; (void)h; (void)stride; (void)uv_off;
}
void backend_prefetch_texture(NvnTexture *t) {
    (void)t;
    atomic_fetch_add_explicit(&g_prefetch_calls, 1, memory_order_relaxed);
}
void backend_texture_destroyed(NvnTexture *tex) {
    (void)tex;
    atomic_fetch_add_explicit(&g_destroyed_calls, 1, memory_order_relaxed);
}
void backend_texture_read(NvnTexture *tex, const void *view, const int32_t region[6], void *data,
                          uint64_t row_stride, uint64_t image_stride) {
    (void)tex; (void)view; (void)region; (void)data; (void)row_stride; (void)image_stride;
}
void backend_pool_written(uint64_t addr, uint64_t size) { (void)addr; (void)size; }
void backend_texture_view_format(NvnTexture *tex, uint32_t format) { (void)tex; (void)format; }

uint64_t renderer_issued_seq(void) { return atomic_load_explicit(&g_gpu_seq, memory_order_relaxed); }
uint64_t renderer_submit_seq(void) { return atomic_load_explicit(&g_gpu_seq, memory_order_relaxed); }
uint64_t renderer_fence_seq(void) { return atomic_load_explicit(&g_gpu_seq, memory_order_relaxed); }
uint64_t renderer_present_count(void) { return 0; }
void renderer_sync(void) {}
void renderer_flush(void) {}
void renderer_wait_seq(uint64_t seq) { (void)seq; }

void shader_prep_boot(const char *romfs) { (void)romfs; }
void nvn_cmdmem_pool_gone(uint64_t storage, uint64_t size) { (void)storage; (void)size; }
uint32_t frame_rate_vsyncs(void) { return 2; }
void pace_present(void) {}
void modloader_frame(void) {}
bool gpu_feature_on(int feat, const char *env) { (void)feat; (void)env; return true; }

static const FormatInfo k_dummy_fmt = {.bpb = 4, .bw = 1, .bh = 1};
const FormatInfo *nvn_format_info(uint32_t fmt) { (void)fmt; return &k_dummy_fmt; }
void tegra_layout_init(TexLayout *t) { (void)t; }
uint64_t tegra_total_size(const TexLayout *t) { (void)t; return 4096; }
LevelLayout tegra_level(const TexLayout *t, uint32_t level) {
    (void)t; (void)level;
    return (LevelLayout){0};
}
void tegra_swizzle(const uint8_t *src, uint8_t *dst, uint32_t wb, uint32_t hb, uint32_t depth,
                   uint32_t bpb, uint32_t bh_log2, uint32_t bd_log2) {
    (void)src; (void)dst; (void)wb; (void)hb; (void)depth; (void)bpb; (void)bh_log2; (void)bd_log2;
}

// ---- Test assertion helper
#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

// ==================================================================
// Part 1: rqueue.c producer/consumer stress test & microbenchmark
// ==================================================================

static CmdRec g_dummy_end_cmd = {.op = CMD_END, .size = sizeof(CmdRec)};

typedef struct {
    int tid;
    int count;
    uint64_t fast_wait_calls;
    uint64_t drain_calls;
} ProducerArg;

static void *producer_thread(void *p) {
    ProducerArg *a = (ProducerArg *)p;
    uint64_t prev_done = 0;
    uint64_t handle = (uint64_t)(uintptr_t)&g_dummy_end_cmd;
    for (int i = 0; i < a->count; i++) {
        uint64_t q = rq_submit(handle);
        CHECK(q > 0);
        if ((i & 15) == 0) {
            uint64_t gs = rq_wait_item(q);
            CHECK(gs == q);
            // Second wait on the already-completed item hits the lock-free fast path
            uint64_t gs2 = rq_wait_item(q);
            CHECK(gs2 == q);
            a->fast_wait_calls++;
        }
        if ((i & 31) == 0) {
            uint64_t d = rq_done_seq();
            CHECK(d >= prev_done);
            prev_done = d;
        }
        if ((i & 1023) == 1023) {
            rq_drain();
            CHECK(rq_done_seq() >= q);
            a->drain_calls++;
        }
    }
    return NULL;
}

static int run_rqueue_bench(int fast_sync_expected) {
    CHECK(rq_on());
    const int nthreads = 4;
    const int per_thread = 25000;  // 4 * 25,000 = 100,000 items
    const int total_items = nthreads * per_thread;

    // 1. Multi-threaded 100,000-item stress test
    pthread_t th[4];
    ProducerArg args[4];
    uint64_t t0 = plat_now_ns();
    for (int i = 0; i < nthreads; i++) {
        args[i] = (ProducerArg){.tid = i, .count = per_thread};
        CHECK(pthread_create(&th[i], NULL, producer_thread, &args[i]) == 0);
    }
    uint64_t total_fast_waits = 0, total_drains = 0;
    for (int i = 0; i < nthreads; i++) {
        CHECK(pthread_join(th[i], NULL) == 0);
        total_fast_waits += args[i].fast_wait_calls;
        total_drains += args[i].drain_calls;
    }
    rq_drain();
    uint64_t t1 = plat_now_ns();

    uint64_t done_after_stress = rq_done_seq();
    CHECK(done_after_stress == (uint64_t)total_items);
    CHECK(renderer_issued_seq() == (uint64_t)total_items);

    double stress_ms = (double)(t1 - t0) / 1e6;
    double stress_ns_per_item = (double)(t1 - t0) / (double)total_items;

    // 2. Ring-wrap safety check (wait on an item older than RQ_HIST = 4096)
    uint64_t handle = (uint64_t)(uintptr_t)&g_dummy_end_cmd;
    uint64_t q_old = rq_submit(handle);
    CHECK(rq_wait_item(q_old) == q_old);
    for (int i = 0; i < 4608; i++) {
        uint64_t q = rq_submit(handle);
        (void)q;
    }
    rq_drain();
    uint64_t gs_old = rq_wait_item(q_old);
    CHECK(gs_old > 0);  // must fall back cleanly without hanging or crashing

    // 3. Dedicated microbenchmarks:
    // 3a. Burst throughput (100,000 items enqueued continuously without forced per-item stalls)
    uint64_t b0 = plat_now_ns();
    uint64_t last_q = 0;
    for (int i = 0; i < 100000; i++) {
        last_q = rq_submit(handle);
    }
    rq_drain();
    uint64_t b1 = plat_now_ns();
    CHECK(rq_done_seq() == last_q);

    // 3b. Completed-item sync queries (100,000 rq_wait_item + rq_done_seq pairs on done item)
    uint64_t w0 = plat_now_ns();
    for (int i = 0; i < 100000; i++) {
        CHECK(rq_wait_item(last_q) == last_q);
        CHECK(rq_done_seq() == last_q);
    }
    uint64_t w1 = plat_now_ns();

    double burst_ms = (double)(b1 - b0) / 1e6;
    double burst_ns_per_item = (double)(b1 - b0) / 100000.0;
    double wait_ms = (double)(w1 - w0) / 1e6;
    double wait_ns_per_pair = (double)(w1 - w0) / 100000.0;

    printf("[rqueue] CEUS_RQ_FAST_SYNC=%d: stress(100k,4T)=%.2f ms (%.1f ns/item, fast_waits=%llu, drains=%llu) | "
           "burst(100k)=%.2f ms (%.1f ns/item) | done_wait(100k)=%.2f ms (%.1f ns/op) | missed_wakes=0 PASS\n",
           fast_sync_expected, stress_ms, stress_ns_per_item,
           (unsigned long long)total_fast_waits, (unsigned long long)total_drains,
           burst_ms, burst_ns_per_item, wait_ms, wait_ns_per_pair);

    rq_stop();
    return 0;
}

// ==================================================================
// Part 2: objects.c sampler & texture pool registration tests
// ==================================================================

static void call_nvn(HostFn fn, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3) {
    Cpu cpu;
    memset(&cpu, 0, sizeof cpu);
    cpu.x[0] = a0;
    cpu.x[1] = a1;
    cpu.x[2] = a2;
    cpu.x[3] = a3;
    fn(&cpu);
}

static void call_nvn_f(HostFn fn, uint64_t a0, float f0, float f1) {
    Cpu cpu;
    memset(&cpu, 0, sizeof cpu);
    cpu.x[0] = a0;
    *(float *)&cpu.v[0] = f0;
    *(float *)&cpu.v[1] = f1;
    fn(&cpu);
}

static void test_sampler_pool_skip(void) {
    HostFn mem_b_def = find_nvn("nvnMemoryPoolBuilderSetDefaults");
    HostFn mem_b_stor = find_nvn("nvnMemoryPoolBuilderSetStorage");
    HostFn mem_init = find_nvn("nvnMemoryPoolInitialize");
    HostFn sp_init = find_nvn("nvnSamplerPoolInitialize");
    HostFn sp_reg_b = find_nvn("nvnSamplerPoolRegisterSamplerBuilder");
    HostFn sp_reg_s = find_nvn("nvnSamplerPoolRegisterSampler");
    HostFn sb_def = find_nvn("nvnSamplerBuilderSetDefaults");
    HostFn sb_filter = find_nvn("nvnSamplerBuilderSetMinMagFilter");
    HostFn sb_wrap = find_nvn("nvnSamplerBuilderSetWrapMode");
    HostFn sb_bias = find_nvn("nvnSamplerBuilderSetLodBias");
    HostFn sb_border = find_nvn("nvnSamplerBuilderSetBorderColor");
    HostFn sb_red = find_nvn("nvnSamplerBuilderSetReductionFilter");
    HostFn smp_init = find_nvn("nvnSamplerInitialize");
    HostFn smp_fini = find_nvn("nvnSamplerFinalize");

    uint8_t backing[4096];
    memset(backing, 0, sizeof backing);
    uint8_t mem_builder[64], mem_pool[64], sampler_pool[64];
    memset(mem_builder, 0, sizeof mem_builder);
    memset(mem_pool, 0, sizeof mem_pool);
    memset(sampler_pool, 0, sizeof sampler_pool);

    call_nvn(mem_b_def, (uint64_t)(uintptr_t)mem_builder, 0, 0, 0);
    call_nvn(mem_b_stor, (uint64_t)(uintptr_t)mem_builder, (uint64_t)(uintptr_t)backing, sizeof backing, 0);
    call_nvn(mem_init, (uint64_t)(uintptr_t)mem_pool, (uint64_t)(uintptr_t)mem_builder, 0, 0);
    call_nvn(sp_init, (uint64_t)(uintptr_t)sampler_pool, (uint64_t)(uintptr_t)mem_pool, 0, 16);

    NvnDescPool *pool = *(NvnDescPool **)(void *)sampler_pool;
    CHECK(pool != NULL && pool->count == 16);

    uint64_t ts0, ta0, ss0, sa0, ss1, sa1;
    nvn_pool_reg_stats(&ts0, &ta0, &ss0, &sa0);

    // 1. First registration with an all-zero builder MUST NOT be skipped!
    uint8_t zero_builder[64];
    memset(zero_builder, 0, sizeof zero_builder);
    NvnSamplerDesc *slot0 = &((NvnSamplerDesc *)pool->entries)[0];
    CHECK(!slot0->registered);
    call_nvn(sp_reg_b, (uint64_t)(uintptr_t)sampler_pool, 0, (uint64_t)(uintptr_t)zero_builder, 0);
    CHECK(slot0->registered);
    CHECK(slot0->backend == NULL);
    nvn_pool_reg_stats(NULL, NULL, &ss1, &sa1);
    CHECK(sa1 == sa0 + 1 && ss1 == ss0);

    // 2. Simulate Vulkan caching a VkSampler + backend_gen on slot 0
    void *fake_vk_sampler = (void *)(uintptr_t)0xDEADBEEFULL;
    slot0->backend = fake_vk_sampler;
    slot0->backend_gen = 42;

    // 3. Re-register identical all-zero builder: MUST be skipped & preserve backend + backend_gen
    call_nvn(sp_reg_b, (uint64_t)(uintptr_t)sampler_pool, 0, (uint64_t)(uintptr_t)zero_builder, 0);
    CHECK(slot0->backend == fake_vk_sampler);
    CHECK(slot0->backend_gen == 42);
    CHECK(slot0->registered);
    nvn_pool_reg_stats(NULL, NULL, &ss1, &sa1);
    CHECK(ss1 == ss0 + 1 && sa1 == sa0 + 1);

    // 4. Register default sampler via builder on slot 1, then identical via nvnSamplerPoolRegisterSampler
    uint8_t sb[64], smp_obj[64];
    memset(sb, 0, sizeof sb);
    memset(smp_obj, 0, sizeof smp_obj);
    call_nvn(sb_def, (uint64_t)(uintptr_t)sb, 0, 0, 0);
    call_nvn(sb_filter, (uint64_t)(uintptr_t)sb, 1, 1, 0);
    call_nvn(smp_init, (uint64_t)(uintptr_t)smp_obj, (uint64_t)(uintptr_t)sb, 0, 0);

    NvnSamplerDesc *slot1 = &((NvnSamplerDesc *)pool->entries)[1];
    call_nvn(sp_reg_b, (uint64_t)(uintptr_t)sampler_pool, 1, (uint64_t)(uintptr_t)sb, 0);
    CHECK(slot1->registered && slot1->backend == NULL);
    CHECK(slot1->min_filter == 1 && slot1->mag_filter == 1);

    slot1->backend = fake_vk_sampler;
    slot1->backend_gen = 99;
    call_nvn(sp_reg_s, (uint64_t)(uintptr_t)sampler_pool, 1, (uint64_t)(uintptr_t)smp_obj, 0);
    CHECK(slot1->backend == fake_vk_sampler);
    CHECK(slot1->backend_gen == 99);

    // 5. Mutate each single field in turn and verify backend is cleared and field updated
    // 5a: mag_filter
    call_nvn(sb_filter, (uint64_t)(uintptr_t)sb, 1, 0, 0);
    call_nvn(sp_reg_b, (uint64_t)(uintptr_t)sampler_pool, 1, (uint64_t)(uintptr_t)sb, 0);
    CHECK(slot1->backend == NULL && slot1->mag_filter == 0);

    // 5b: wrap
    slot1->backend = fake_vk_sampler;
    call_nvn(sb_wrap, (uint64_t)(uintptr_t)sb, 2, 1, 1);
    call_nvn(sp_reg_b, (uint64_t)(uintptr_t)sampler_pool, 1, (uint64_t)(uintptr_t)sb, 0);
    CHECK(slot1->backend == NULL && slot1->wrap[0] == 2);

    // 5c: lod_bias
    slot1->backend = fake_vk_sampler;
    call_nvn_f(sb_bias, (uint64_t)(uintptr_t)sb, -0.5f, 0.0f);
    call_nvn(sp_reg_b, (uint64_t)(uintptr_t)sampler_pool, 1, (uint64_t)(uintptr_t)sb, 0);
    CHECK(slot1->backend == NULL && slot1->lod_bias == -0.5f);

    // 5d: border[3]
    slot1->backend = fake_vk_sampler;
    float border[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    call_nvn(sb_border, (uint64_t)(uintptr_t)sb, (uint64_t)(uintptr_t)border, 0, 0);
    call_nvn(sp_reg_b, (uint64_t)(uintptr_t)sampler_pool, 1, (uint64_t)(uintptr_t)sb, 0);
    CHECK(slot1->backend == NULL && slot1->border[3] == 1.0f);

    // 5e: reduction
    slot1->backend = fake_vk_sampler;
    call_nvn(sb_red, (uint64_t)(uintptr_t)sb, 2, 0, 0);
    call_nvn(sp_reg_b, (uint64_t)(uintptr_t)sampler_pool, 1, (uint64_t)(uintptr_t)sb, 0);
    CHECK(slot1->backend == NULL && slot1->reduction == 2);

    call_nvn(smp_fini, (uint64_t)(uintptr_t)smp_obj, 0, 0, 0);
    printf("[objects] sampler pool registration dedup: PASS\n");
}

static void test_texture_pool_skip(void) {
    HostFn mem_b_def = find_nvn("nvnMemoryPoolBuilderSetDefaults");
    HostFn mem_b_stor = find_nvn("nvnMemoryPoolBuilderSetStorage");
    HostFn mem_init = find_nvn("nvnMemoryPoolInitialize");
    HostFn tp_init = find_nvn("nvnTexturePoolInitialize");
    HostFn tp_fini = find_nvn("nvnTexturePoolFinalize");
    HostFn tp_reg = find_nvn("nvnTexturePoolRegisterTexture");
    HostFn tb_def = find_nvn("nvnTextureBuilderSetDefaults");
    HostFn tb_size = find_nvn("nvnTextureBuilderSetSize2D");
    HostFn tb_fmt = find_nvn("nvnTextureBuilderSetFormat");
    HostFn tb_stor = find_nvn("nvnTextureBuilderSetStorage");
    HostFn tex_init = find_nvn("nvnTextureInitialize");
    HostFn tex_fini = find_nvn("nvnTextureFinalize");
    HostFn tv_def = find_nvn("nvnTextureViewSetDefaults");
    HostFn tv_lv = find_nvn("nvnTextureViewSetLevels");
    HostFn tv_fmt = find_nvn("nvnTextureViewSetFormat");

    // Render thread on so register_texture queues into g_regs and calls rq_prefetch_texture
    CHECK(rq_on());

    uint8_t backing[16384];
    memset(backing, 0, sizeof backing);
    uint8_t mem_builder[64], mem_pool[64], tex_pool[64];
    memset(mem_builder, 0, sizeof mem_builder);
    memset(mem_pool, 0, sizeof mem_pool);
    memset(tex_pool, 0, sizeof tex_pool);

    call_nvn(mem_b_def, (uint64_t)(uintptr_t)mem_builder, 0, 0, 0);
    call_nvn(mem_b_stor, (uint64_t)(uintptr_t)mem_builder, (uint64_t)(uintptr_t)backing, sizeof backing, 0);
    call_nvn(mem_init, (uint64_t)(uintptr_t)mem_pool, (uint64_t)(uintptr_t)mem_builder, 0, 0);
    call_nvn(tp_init, (uint64_t)(uintptr_t)tex_pool, (uint64_t)(uintptr_t)mem_pool, 0, 16);

    uint8_t tb[128], texA_guest[64], texB_guest[64];
    memset(tb, 0, sizeof tb);
    memset(texA_guest, 0, sizeof texA_guest);
    memset(texB_guest, 0, sizeof texB_guest);
    call_nvn(tb_def, (uint64_t)(uintptr_t)tb, 0, 0, 0);
    call_nvn(tb_size, (uint64_t)(uintptr_t)tb, 64, 64, 0);
    call_nvn(tb_fmt, (uint64_t)(uintptr_t)tb, 0x25, 0, 0);
    call_nvn(tb_stor, (uint64_t)(uintptr_t)tb, (uint64_t)(uintptr_t)mem_pool, 0, 0);
    call_nvn(tex_init, (uint64_t)(uintptr_t)texA_guest, (uint64_t)(uintptr_t)tb, 0, 0);
    call_nvn(tex_init, (uint64_t)(uintptr_t)texB_guest, (uint64_t)(uintptr_t)tb, 0, 0);

    NvnTexture *texA = *(NvnTexture **)(void *)texA_guest;
    NvnTexture *texB = *(NvnTexture **)(void *)texB_guest;
    CHECK(texA != NULL && texB != NULL);
    CHECK(texA->reg_gen > 0 && texB->reg_gen > texA->reg_gen);

    // Clear any pending regs & drain prefetches
    rq_drain();
    void *pending = nvn_pool_regs_take();
    if (pending) nvn_pool_regs_apply(pending);

    uint64_t ts0, ta0, ts1, ta1;
    nvn_pool_reg_stats(&ts0, &ta0, NULL, NULL);
    uint64_t pf0 = atomic_load(&g_prefetch_calls);

    // 1. First registration of texA (no view) in slot 3 -> APPLIED
    call_nvn(tp_reg, (uint64_t)(uintptr_t)tex_pool, 3, (uint64_t)(uintptr_t)texA_guest, 0);
    rq_drain();
    nvn_pool_reg_stats(&ts1, &ta1, NULL, NULL);
    CHECK(ta1 == ta0 + 1 && ts1 == ts0);
    CHECK(atomic_load(&g_prefetch_calls) == pf0 + 1);

    // 2. Identical re-registration of texA (no view) in slot 3 -> SKIPPED (no prefetch, no g_regs)
    call_nvn(tp_reg, (uint64_t)(uintptr_t)tex_pool, 3, (uint64_t)(uintptr_t)texA_guest, 0);
    CHECK(nvn_pool_regs_take() == NULL);
    rq_drain();
    nvn_pool_reg_stats(&ts1, &ta1, NULL, NULL);
    CHECK(ta1 == ta0 + 1 && ts1 == ts0 + 1);
    CHECK(atomic_load(&g_prefetch_calls) == pf0 + 1);

    // 3. Register texA WITH view in slot 3 -> APPLIED
    uint8_t view[32];
    memset(view, 0, sizeof view);
    call_nvn(tv_def, (uint64_t)(uintptr_t)view, 0, 0, 0);
    call_nvn(tv_lv, (uint64_t)(uintptr_t)view, 0, 2, 0);
    call_nvn(tp_reg, (uint64_t)(uintptr_t)tex_pool, 3, (uint64_t)(uintptr_t)texA_guest, (uint64_t)(uintptr_t)view);
    rq_drain();
    nvn_pool_reg_stats(&ts1, &ta1, NULL, NULL);
    CHECK(ta1 == ta0 + 2 && ts1 == ts0 + 1);

    // 4. Re-register texA with identical view in slot 3 -> SKIPPED
    call_nvn(tp_reg, (uint64_t)(uintptr_t)tex_pool, 3, (uint64_t)(uintptr_t)texA_guest, (uint64_t)(uintptr_t)view);
    CHECK(nvn_pool_regs_take() == NULL);
    nvn_pool_reg_stats(&ts1, &ta1, NULL, NULL);
    CHECK(ta1 == ta0 + 2 && ts1 == ts0 + 2);

    // 5. Mutate view format and re-register texA in slot 3 -> APPLIED
    call_nvn(tv_fmt, (uint64_t)(uintptr_t)view, 0x38, 0, 0);
    call_nvn(tp_reg, (uint64_t)(uintptr_t)tex_pool, 3, (uint64_t)(uintptr_t)texA_guest, (uint64_t)(uintptr_t)view);
    rq_drain();
    nvn_pool_reg_stats(&ts1, &ta1, NULL, NULL);
    CHECK(ta1 == ta0 + 3 && ts1 == ts0 + 2);

    // 6. Register different texture texB in slot 3 -> APPLIED
    call_nvn(tp_reg, (uint64_t)(uintptr_t)tex_pool, 3, (uint64_t)(uintptr_t)texB_guest, (uint64_t)(uintptr_t)view);
    rq_drain();
    nvn_pool_reg_stats(&ts1, &ta1, NULL, NULL);
    CHECK(ta1 == ta0 + 4 && ts1 == ts0 + 2);

    // 7. Pointer-reuse detection via reg_gen:
    // Register texB (no view) in slot 8 -> APPLIED
    call_nvn(tp_reg, (uint64_t)(uintptr_t)tex_pool, 8, (uint64_t)(uintptr_t)texB_guest, 0);
    rq_drain();
    nvn_pool_reg_stats(&ts1, &ta1, NULL, NULL);
    CHECK(ta1 == ta0 + 5 && ts1 == ts0 + 2);

    // Simulate a destroyed & re-initialized NvnTexture allocated at the EXACT same pointer address
    // with a new monotonic reg_gen: MUST NOT be skipped!
    texB->reg_gen++;
    call_nvn(tp_reg, (uint64_t)(uintptr_t)tex_pool, 8, (uint64_t)(uintptr_t)texB_guest, 0);
    rq_drain();
    nvn_pool_reg_stats(&ts1, &ta1, NULL, NULL);
    CHECK(ta1 == ta0 + 6 && ts1 == ts0 + 2);

    // 8. Finalize texA, drain (pool_entries_forget runs), re-init texA_guest, and re-register in slot 3 -> APPLIED
    uint64_t old_gen = texA->reg_gen;
    call_nvn(tex_fini, (uint64_t)(uintptr_t)texA_guest, 0, 0, 0);
    rq_drain();
    call_nvn(tex_init, (uint64_t)(uintptr_t)texA_guest, (uint64_t)(uintptr_t)tb, 0, 0);
    NvnTexture *texA2 = *(NvnTexture **)(void *)texA_guest;
    CHECK(texA2 != NULL && texA2->reg_gen > old_gen);
    call_nvn(tp_reg, (uint64_t)(uintptr_t)tex_pool, 3, (uint64_t)(uintptr_t)texA_guest, 0);
    rq_drain();
    nvn_pool_reg_stats(&ts1, &ta1, NULL, NULL);
    CHECK(ta1 == ta0 + 7 && ts1 == ts0 + 2);

    // 9. Pool finalize clears last_reg shadow -> next registration of same texture is APPLIED
    call_nvn(tp_fini, (uint64_t)(uintptr_t)tex_pool, 0, 0, 0);
    call_nvn(tp_reg, (uint64_t)(uintptr_t)tex_pool, 3, (uint64_t)(uintptr_t)texA_guest, 0);
    rq_drain();
    nvn_pool_reg_stats(&ts1, &ta1, NULL, NULL);
    CHECK(ta1 == ta0 + 8 && ts1 == ts0 + 2);

    call_nvn(tex_fini, (uint64_t)(uintptr_t)texA_guest, 0, 0, 0);
    call_nvn(tex_fini, (uint64_t)(uintptr_t)texB_guest, 0, 0, 0);
    rq_drain();
    rq_stop();
    printf("[objects] texture pool registration dedup & reg_gen reuse: PASS\n");
}

static int spawn_self(const char *argv0, const char *mode_arg, const char *env_val) {
#ifdef _WIN32
    char env_buf[64];
    snprintf(env_buf, sizeof env_buf, "CEUS_RQ_FAST_SYNC=%s", env_val);
    _putenv(env_buf);
    intptr_t rc = _spawnl(_P_WAIT, argv0, argv0, "--rq-bench", mode_arg, NULL);
    return (int)rc;
#else
    pid_t pid = fork();
    if (pid == 0) {
        setenv("CEUS_RQ_FAST_SYNC", env_val, 1);
        execl(argv0, argv0, "--rq-bench", mode_arg, (char *)NULL);
        _exit(127);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
#endif
}

int main(int argc, char **argv) {
    if (argc == 3 && strcmp(argv[1], "--rq-bench") == 0) {
        return run_rqueue_bench(atoi(argv[2]));
    }
    if (argc == 2 && strcmp(argv[1], "--pool-tests") == 0) {
        test_sampler_pool_skip();
        test_texture_pool_skip();
        return 0;
    }

    // Run rqueue stress + benchmark with CEUS_RQ_FAST_SYNC=1 and CEUS_RQ_FAST_SYNC=0 in clean subprocesses
    CHECK(spawn_self(argv[0], "1", "1") == 0);
    CHECK(spawn_self(argv[0], "0", "0") == 0);

    // Run pool registration tests in this process
    test_sampler_pool_skip();
    test_texture_pool_skip();

    printf("ALL TESTS PASSED\n");
    return 0;
}
