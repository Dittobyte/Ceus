// Standalone C11 unit test & microbenchmark for Ceus kernel & synchronization optimizations:
//   1. Targeted WaitSynchronization wakes (CEUS_TARGETED_SYNC_WAKE)
//   2. Deferred wake-after-unlock (CEUS_DEFERRED_WAKE)
//   3. Adaptive spin-before-sleep & ArbitrateLock pre-queue spin (CEUS_KSPIN_US)
//   4. KTrace off by default / opt-in (CEUS_KTRACE)
//   5. Precise plat_sleep_until_ns EWMA & svcSleepThread (CEUS_PRECISE_SLEEP)
//
// Build (Windows UCRT64):
//   clang -std=gnu11 -O2 -Wall -Wextra -Werror -D_FILE_OFFSET_BITS=64 -D_POSIX_THREAD_SAFE_FUNCTIONS \
//         -D_CRT_RAND_S -DWIN32_LEAN_AND_MEAN -DNOMINMAX -Iruntime \
//         -c tools/test_kernel_perf.c -o test_kernel_perf.o
//   clang -O2 -Wall -Wextra -D_FILE_OFFSET_BITS=64 -D_POSIX_THREAD_SAFE_FUNCTIONS \
//         -D_CRT_RAND_S -DWIN32_LEAN_AND_MEAN -DNOMINMAX -Iruntime \
//         -c runtime/platform/windows.c -o test_windows.o
//   clang test_kernel_perf.o test_windows.o -lwinmm -lpsapi -lgdi32 -lpthread -o test_kernel_perf.exe

#undef NDEBUG
#include <assert.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../runtime/hle.h"

// Instrument pthread_cond_wait calls inside kernel.c to count spurious wakes on WaitSynchronization.
static _Atomic uint64_t g_cond_wait_calls[16];
static _Thread_local int t_worker_idx = -1;

static int test_cond_wait_hook(pthread_cond_t *c, pthread_mutex_t *m) {
    if (t_worker_idx >= 0 && t_worker_idx < 16)
        atomic_fetch_add_explicit(&g_cond_wait_calls[t_worker_idx], 1, memory_order_relaxed);
    return pthread_cond_wait(c, m);
}

#define pthread_cond_wait test_cond_wait_hook
#undef RT_ON_RESET
#define RT_ON_RESET(fn) static void fn(void)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#include "../runtime/kernel.c"
#pragma GCC diagnostic pop
#undef pthread_cond_wait

// Stubs for runtime entry points not exercised by these unit tests.
Module g_modules[4];
int g_nmodules;
uint64_t g_watch_lo;
uint32_t vi_vsync_handle(void) { abort(); }
void rt_fatal_trace(void) { abort(); }
void rt_fatal_msg(const char *fmt, ...) { (void)fmt; abort(); }
void crash_handler_install(void) { abort(); }
void guest_call(Cpu *c, uint64_t addr) { (void)c; (void)addr; abort(); }
int ipc_handle_request(Cpu *c, uint32_t handle) { (void)c; (void)handle; abort(); }
uint32_t ipc_connect_named_port(const char *name) { (void)name; abort(); }
const char *hle_name_at(uint64_t pc) { (void)pc; return NULL; }
void audio_wait_dump(void) {}
void *hle_alloc(size_t n) { (void)n; abort(); }
void rt_crash_explain(char *out, size_t n, const char *log_path) { (void)out; (void)n; (void)log_path; abort(); }
void rt_crash_dialog(const char *text, const char *log_path) { (void)text; (void)log_path; abort(); }
bool rt_fault_watch(uint64_t fault_addr, uint64_t host_pc) { (void)fault_addr; (void)host_pc; abort(); }
void rt_fault_report(const char *what, uint64_t fault_addr, uint64_t host_pc, uint64_t host_lr) {
    (void)what; (void)fault_addr; (void)host_pc; (void)host_lr; abort();
}
const char *rt_host_fn_name(uint64_t pc, uint64_t *offset) { (void)pc; (void)offset; return NULL; }

// ---- Helpers
static void init_test_thread(KThread *t, uint32_t handle, int prio) {
    memset(t, 0, sizeof *t);
    t->obj.type = KOBJ_THREAD;
    t->handle = handle;
    t->id = handle;
    t->prio = prio;
    pthread_cond_init(&t->cond, NULL);
}

static void destroy_test_thread(KThread *t) {
    pthread_cond_destroy(&t->cond);
}

static int cmp_i64(const void *a, const void *b) {
    int64_t x = *(const int64_t *)a;
    int64_t y = *(const int64_t *)b;
    return (x > y) - (x < y);
}

// ============================================================================
// Test 1: Targeted WaitSynchronization wakes (16 threads on 16 distinct events)
// ============================================================================
#define SYNC_THREADS 16
#define SYNC_SIGNALS 20000

typedef struct {
    int idx;
    KThread kt;
    KObject ev;
    uint32_t h;
    _Atomic int ready;
    _Atomic int stop;
    _Atomic int wakes;
    _Atomic uint32_t last_rc;
} SyncWorker;

static SyncWorker g_sw[SYNC_THREADS];

static void *sync_worker_main(void *arg) {
    SyncWorker *w = (SyncWorker *)arg;
    t_cur = &w->kt;
    t_worker_idx = w->idx;
    if (w->idx == 0) {
        // Worker 0 loops waiting on event 0 and immediately clearing it.
        atomic_store(&w->ready, 1);
        for (;;) {
            int32_t idx = -1;
            uint32_t rc = svc_wait_synchronization((uint64_t)(uintptr_t)&w->h, 1, -1, &idx);
            assert(rc == R_OK && idx == 0);
            pthread_mutex_lock(&g_klock);
            w->ev.signaled = false;
            pthread_mutex_unlock(&g_klock);
            int n = atomic_fetch_add(&w->wakes, 1) + 1;
            if (n >= SYNC_SIGNALS) break;
        }
    } else {
        // Workers 1..15 block once on their own distinct event until shutdown.
        atomic_store(&w->ready, 1);
        int32_t idx = -1;
        uint32_t rc = svc_wait_synchronization((uint64_t)(uintptr_t)&w->h, 1, -1, &idx);
        atomic_store(&w->last_rc, rc);
        atomic_fetch_add(&w->wakes, 1);
    }
    t_worker_idx = -1;
    t_cur = NULL;
    return NULL;
}

static uint64_t run_targeted_sync_case(int targeted, uint64_t *out_spurious) {
    targeted_sync_wake = targeted;
    deferred_wake = 1;

    pthread_t th[SYNC_THREADS];
    for (int i = 0; i < SYNC_THREADS; i++) {
        memset(&g_sw[i], 0, sizeof g_sw[i]);
        g_sw[i].idx = i;
        init_test_thread(&g_sw[i].kt, 0x200u + (uint32_t)i, 44);
        g_sw[i].ev.type = KOBJ_EVENT;
        g_sw[i].ev.signaled = false;
        g_sw[i].h = kernel_new_handle(&g_sw[i].ev);
        atomic_store(&g_cond_wait_calls[i], 0);
        assert(pthread_create(&th[i], NULL, sync_worker_main, &g_sw[i]) == 0);
    }

    // Wait until workers 1..15 are all parked inside g_syncwaiters.
    for (;;) {
        int parked = 0;
        pthread_mutex_lock(&g_klock);
        for (int i = 1; i < SYNC_THREADS; i++) {
            if (g_sw[i].kt.in_sync_wait) parked++;
        }
        pthread_mutex_unlock(&g_klock);
        if (parked == SYNC_THREADS - 1 && atomic_load(&g_sw[0].ready)) break;
        sched_yield();
    }

    uint64_t t0 = plat_now_ns();
    for (int s = 0; s < SYNC_SIGNALS; s++) {
        // Wait until worker 0 has cleared the previous signal so every signal wakes it cleanly.
        while (atomic_load(&g_sw[0].wakes) < s) plat_pause();
        WakeBatch wb = {0};
        pthread_mutex_lock(&g_klock);
        kernel_signal_locked(&g_sw[0].ev, &wb);
        pthread_mutex_unlock(&g_klock);
        wake_flush(&wb);
    }
    assert(pthread_join(th[0], NULL) == 0);
    uint64_t dt = plat_now_ns() - t0;

    // Count spurious cond_wait re-entries on workers 1..15 (1 = initial park, >1 = spurious wake).
    uint64_t spurious = 0;
    for (int i = 1; i < SYNC_THREADS; i++) {
        uint64_t calls = atomic_load(&g_cond_wait_calls[i]);
        assert(calls >= 1);
        spurious += calls - 1;
    }
    *out_spurious = spurious;

    // Wake workers 1..15 cleanly and clean up handles.
    for (int i = 1; i < SYNC_THREADS; i++) {
        WakeBatch wb = {0};
        pthread_mutex_lock(&g_klock);
        kernel_signal_locked(&g_sw[i].ev, &wb);
        pthread_mutex_unlock(&g_klock);
        wake_flush(&wb);
        assert(pthread_join(th[i], NULL) == 0);
        assert(atomic_load(&g_sw[i].last_rc) == R_OK);
    }
    pthread_mutex_lock(&g_klock);
    for (int i = 0; i < SYNC_THREADS; i++) {
        handle_close(g_sw[i].h);
        destroy_test_thread(&g_sw[i].kt);
    }
    pthread_mutex_unlock(&g_klock);
    return dt;
}

static void test_targeted_sync_wake(void) {
    uint64_t sp_on = 0, sp_off = 0;
    uint64_t dt_on = run_targeted_sync_case(1, &sp_on);
    assert(sp_on == 0);

    uint64_t dt_off = run_targeted_sync_case(0, &sp_off);
    assert(sp_off > 0);

    // Also verify that closing a handle wakes a targeted waiter with R_INVALID_HANDLE
    // when another object is signaled.
    targeted_sync_wake = 1;
    SyncWorker w = {0};
    init_test_thread(&w.kt, 0x250, 44);
    w.ev.type = KOBJ_EVENT;
    w.h = kernel_new_handle(&w.ev);
    KObject other = {.type = KOBJ_EVENT};
    uint32_t h_other = kernel_new_handle(&other);
    w.idx = 1;
    pthread_t th;
    assert(pthread_create(&th, NULL, sync_worker_main, &w) == 0);
    for (;;) {
        pthread_mutex_lock(&g_klock);
        bool in = w.kt.in_sync_wait;
        pthread_mutex_unlock(&g_klock);
        if (in) break;
        sched_yield();
    }
    WakeBatch wb = {0};
    pthread_mutex_lock(&g_klock);
    handle_close(w.h);
    kernel_signal_locked(&other, &wb);
    pthread_mutex_unlock(&g_klock);
    wake_flush(&wb);
    assert(pthread_join(th, NULL) == 0);
    assert(atomic_load(&w.last_rc) == R_INVALID_HANDLE);
    pthread_mutex_lock(&g_klock);
    handle_close(h_other);
    destroy_test_thread(&w.kt);
    pthread_mutex_unlock(&g_klock);

    printf("[PASS] targeted WaitSynchronization (%d signals, 16 threads): "
           "targeted=%.2f ms (spurious=%llu), broadcast=%.2f ms (spurious=%llu), speedup=%.2fx\n",
           SYNC_SIGNALS, (double)dt_on / 1e6, (unsigned long long)sp_on,
           (double)dt_off / 1e6, (unsigned long long)sp_off,
           dt_on ? (double)dt_off / (double)dt_on : 0.0);
}

// ============================================================================
// Test 2: Contended mutex (ArbitrateLock/Unlock) + CV stress + spin budget decay
// ============================================================================
#define MTX_THREADS 4
#define MTX_ITERS   40000

static uint32_t g_test_mtx;
static uint64_t g_shared_counter;
static KThread g_mtx_kt[MTX_THREADS];

static void guest_mutex_lock(uint32_t *m, uint32_t tag) {
    for (;;) {
        uint32_t expected = 0;
        if (__atomic_compare_exchange_n(m, &expected, tag, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
            return;
        if (!(expected & WAITERS_BIT)) {
            if (!__atomic_compare_exchange_n(m, &expected, expected | WAITERS_BIT, false,
                                             __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
                continue;
            expected |= WAITERS_BIT;
        }
        uint32_t r = svc_arbitrate_lock(expected & ~WAITERS_BIT, (uint64_t)(uintptr_t)m, tag);
        assert(r == R_OK);
        if ((__atomic_load_n(m, __ATOMIC_ACQUIRE) & ~WAITERS_BIT) == tag)
            return;
    }
}

static void guest_mutex_unlock(uint32_t *m, uint32_t tag) {
    uint32_t expected = tag;
    if (__atomic_compare_exchange_n(m, &expected, 0, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED))
        return;
    uint32_t r = svc_arbitrate_unlock((uint64_t)(uintptr_t)m);
    assert(r == R_OK);
}

static void *mtx_worker_main(void *arg) {
    int idx = (int)(intptr_t)arg;
    KThread *kt = &g_mtx_kt[idx];
    t_cur = kt;
    for (int i = 0; i < MTX_ITERS; i++) {
        guest_mutex_lock(&g_test_mtx, kt->handle);
        g_shared_counter++;
        // Tiny critical section to trigger realistic short-hold contention.
        for (int k = 0; k < 4; k++) plat_pause();
        guest_mutex_unlock(&g_test_mtx, kt->handle);
    }
    t_cur = NULL;
    return NULL;
}

static uint64_t run_mutex_stress(int64_t spin_us) {
    g_kspin_ns = spin_us * 1000;
    deferred_wake = 1;
    g_test_mtx = 0;
    g_shared_counter = 0;
    pthread_t th[MTX_THREADS];
    for (int i = 0; i < MTX_THREADS; i++)
        init_test_thread(&g_mtx_kt[i], 0x300u + (uint32_t)i, 44);
    uint64_t t0 = plat_now_ns();
    for (int i = 0; i < MTX_THREADS; i++)
        assert(pthread_create(&th[i], NULL, mtx_worker_main, (void *)(intptr_t)i) == 0);
    for (int i = 0; i < MTX_THREADS; i++)
        assert(pthread_join(th[i], NULL) == 0);
    uint64_t dt = plat_now_ns() - t0;
    assert(g_shared_counter == (uint64_t)MTX_THREADS * MTX_ITERS);
    assert(g_test_mtx == 0);
    assert(g_waitlist == NULL);
    for (int i = 0; i < MTX_THREADS; i++) destroy_test_thread(&g_mtx_kt[i]);
    return dt;
}

// CV stress with short timeouts (verify 0 lost wakes, 0 deadlocks).
#define CV_ITEMS 4000
static uint32_t g_cv_mtx;
static uint32_t g_cv_key;
static int g_cv_avail;
static int g_cv_done;
static int g_cv_consumed;
static KThread g_cv_prod_kt, g_cv_cons_kt[2];

static void *cv_consumer_main(void *arg) {
    int idx = (int)(intptr_t)arg;
    KThread *kt = &g_cv_cons_kt[idx];
    t_cur = kt;
    for (;;) {
        guest_mutex_lock(&g_cv_mtx, kt->handle);
        while (g_cv_avail == 0 && !g_cv_done) {
            uint32_t r = svc_wait_process_wide_key((uint64_t)(uintptr_t)&g_cv_mtx,
                                                   (uint64_t)(uintptr_t)&g_cv_key,
                                                   kt->handle, 200000);  // 200 us short timeout
            if (r == R_TIMEOUT) {
                guest_mutex_lock(&g_cv_mtx, kt->handle);
            } else {
                assert(r == R_OK);
            }
        }
        if (g_cv_avail > 0) {
            g_cv_avail--;
            g_cv_consumed++;
            guest_mutex_unlock(&g_cv_mtx, kt->handle);
        } else {
            guest_mutex_unlock(&g_cv_mtx, kt->handle);
            break;
        }
    }
    t_cur = NULL;
    return NULL;
}

static void test_mutex_and_cv_stress(void) {
    uint64_t dt_spin = run_mutex_stress(20);
    uint64_t dt_nospin = run_mutex_stress(0);

    // CV stress with adaptive spin enabled (20 us).
    g_kspin_ns = 20000;
    g_cv_mtx = 0;
    g_cv_key = 0;
    g_cv_avail = 0;
    g_cv_done = 0;
    g_cv_consumed = 0;
    init_test_thread(&g_cv_prod_kt, 0x350, 44);
    init_test_thread(&g_cv_cons_kt[0], 0x351, 44);
    init_test_thread(&g_cv_cons_kt[1], 0x352, 44);
    pthread_t cth[2];
    assert(pthread_create(&cth[0], NULL, cv_consumer_main, (void *)(intptr_t)0) == 0);
    assert(pthread_create(&cth[1], NULL, cv_consumer_main, (void *)(intptr_t)1) == 0);

    t_cur = &g_cv_prod_kt;
    for (int i = 0; i < CV_ITEMS; i++) {
        guest_mutex_lock(&g_cv_mtx, g_cv_prod_kt.handle);
        g_cv_avail++;
        guest_mutex_unlock(&g_cv_mtx, g_cv_prod_kt.handle);
        if (__atomic_load_n(&g_cv_key, __ATOMIC_SEQ_CST))
            svc_signal_process_wide_key((uint64_t)(uintptr_t)&g_cv_key, 1);
    }
    guest_mutex_lock(&g_cv_mtx, g_cv_prod_kt.handle);
    g_cv_done = 1;
    guest_mutex_unlock(&g_cv_mtx, g_cv_prod_kt.handle);
    svc_signal_process_wide_key((uint64_t)(uintptr_t)&g_cv_key, -1);

    assert(pthread_join(cth[0], NULL) == 0);
    assert(pthread_join(cth[1], NULL) == 0);
    t_cur = NULL;
    assert(g_cv_consumed == CV_ITEMS);
    assert(g_cv_mtx == 0);
    assert(g_waitlist == NULL);
    destroy_test_thread(&g_cv_prod_kt);
    destroy_test_thread(&g_cv_cons_kt[0]);
    destroy_test_thread(&g_cv_cons_kt[1]);

    // Idle thread spin budget decay test: repeated misses must halve spin_ns down to 0.
    g_kspin_ns = 20000;
    KThread idle_kt;
    init_test_thread(&idle_kt, 0x360, 44);
    t_cur = &idle_kt;
    uint32_t idle_mtx = 0, idle_key = 0;
    for (int i = 0; i < 8; i++) {
        idle_mtx = idle_kt.handle;
        uint32_t r = svc_wait_process_wide_key((uint64_t)(uintptr_t)&idle_mtx,
                                               (uint64_t)(uintptr_t)&idle_key,
                                               idle_kt.handle, 100000);
        assert(r == R_TIMEOUT);
    }
    assert(idle_kt.spin_inited);
    assert(idle_kt.spin_ns == 0);
    t_cur = NULL;
    destroy_test_thread(&idle_kt);

    printf("[PASS] contended mutex (%d threads x %d iters): spin20=%.2f ms, spin0=%.2f ms (%.2fx); "
           "CV stress (%d items, 0 lost wakes); idle spin decay -> 0 ns\n",
           MTX_THREADS, MTX_ITERS, (double)dt_spin / 1e6, (double)dt_nospin / 1e6,
           dt_spin ? (double)dt_nospin / (double)dt_spin : 0.0, CV_ITEMS);
}

// ============================================================================
// Test 3: CEUS_KTRACE=0 default vs CEUS_KTRACE=1 opt-in
// ============================================================================
static void test_ktrace_default_and_optin(void) {
    KThread kt;
    init_test_thread(&kt, 0x400, 44);
    t_cur = &kt;
    uint32_t m = kt.handle;

    // Default (unset): ktrace must stay off and record 0 entries.
    unsetenv("CEUS_KTRACE");
    ktrace_on = -1;
    __atomic_store_n(&ktrace_n, 0, __ATOMIC_RELAXED);
    svc_arbitrate_unlock((uint64_t)(uintptr_t)&m);
    assert(ktrace_on == 0);
    assert(__atomic_load_n(&ktrace_n, __ATOMIC_RELAXED) == 0);

    // Explicit opt-in (CEUS_KTRACE=1): ktrace must enable and record entries.
    setenv("CEUS_KTRACE", "1", 1);
    ktrace_on = -1;
    m = kt.handle;
    svc_arbitrate_unlock((uint64_t)(uintptr_t)&m);
    assert(ktrace_on == 1);
    assert(__atomic_load_n(&ktrace_n, __ATOMIC_RELAXED) == 1);

    // Restore off for remaining tests.
    unsetenv("CEUS_KTRACE");
    ktrace_on = 0;
    t_cur = NULL;
    destroy_test_thread(&kt);

    printf("[PASS] CEUS_KTRACE: default=0 (0 entries), CEUS_KTRACE=1 opt-in (1 entry)\n");
}

// ============================================================================
// Test 4: plat_sleep_until_ns precision benchmark (200 us, 1 ms, 4 ms)
// ============================================================================
static void bench_sleep_us(int target_us, int samples) {
    int64_t overs[64];
    assert(samples <= 64);
    // Warm up EWMA slightly before sampling.
    for (int i = 0; i < 8; i++)
        plat_sleep_until_ns(plat_now_ns() + (uint64_t)target_us * 1000ull);

    for (int i = 0; i < samples; i++) {
        uint64_t due = plat_now_ns() + (uint64_t)target_us * 1000ull;
        plat_sleep_until_ns(due);
        uint64_t after = plat_now_ns();
        assert(after >= due);
        overs[i] = (int64_t)(after - due);
    }
    qsort(overs, (size_t)samples, sizeof overs[0], cmp_i64);
    int64_t p50 = overs[samples / 2];
    int64_t p95 = overs[(samples * 95) / 100];
    int64_t max = overs[samples - 1];
    // Median overshoot must stay tightly bounded (< 500 us even under host scheduler jitter).
    assert(p50 < 500000);
    printf("  sleep %4d us (%d samples): p50=%5.1f us, p95=%6.1f us, max=%6.1f us\n",
           target_us, samples, (double)p50 / 1e3, (double)p95 / 1e3, (double)max / 1e3);
}

static void test_precise_sleep(void) {
    printf("[PASS] plat_sleep_until_ns precision (CEUS_PRECISE_SLEEP=1, cpus=%d):\n", plat_cpu_count());
    bench_sleep_us(200, 40);
    bench_sleep_us(1000, 40);
    bench_sleep_us(4000, 25);

    // Verify svc 0x0B (SleepThread) uses precise sleep and preserves ns <= 0 yield.
    KThread kt;
    init_test_thread(&kt, 0x410, 44);
    t_cur = &kt;
    Cpu cpu = {0};
    cpu.x[0] = 0;
    svc_impl(&cpu, 0x0B, 0);
    uint64_t t0 = plat_now_ns();
    cpu.x[0] = 1000000ull;  // 1 ms
    svc_impl(&cpu, 0x0B, 0);
    uint64_t dt = plat_now_ns() - t0;
    assert(dt >= 1000000ull);
    t_cur = NULL;
    destroy_test_thread(&kt);
    printf("  svcSleepThread(1000 us): actual=%.1f us\n", (double)dt / 1e3);
}

int main(void) {
    test_targeted_sync_wake();
    test_mutex_and_cv_stress();
    test_ktrace_default_and_optin();
    test_precise_sleep();
    puts("ALL KERNEL PERF TESTS PASSED");
    return 0;
}
