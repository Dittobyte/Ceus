// The full game in the lab (--lab; docs/testing/lab.md): the whole game with its main loop, but without a window, a
// GPU and sound, and with a clock of its own. No game rule is here: this file only answers the questions the console's
// system answers (what time is it, whose turn is it, is the GPU done).
//
// Time and turns. One game thread runs at a time. It keeps its turn until it waits in the kernel; then the most urgent
// thread that can go on gets it. Only when all of them wait does time move, straight to the moment the next wait or timer
// ends. So a file is loaded in no time at all as far as the game can tell, no thread is ever late, and two runs with the
// same input take the same turns: they are equal because nothing in them depends on the PC.
// (A thread that spins without a kernel call would keep its turn for ever. The watch thread then lets a second one run
// and counts it in lab.info "slips": such a run is no longer sure to be equal to another.)
//
// The GPU: command lists are read for what the game's own code can see of them (copies between buffers, counters);
// drawing is left out. Every fence counts as done.
#include "lab.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hle.h"
#include "hook.h"
#include "kernel.h"
#include "lab_internal.h"
#include "platform.h"

#ifdef _WIN32
#include <windows.h>

#include "nvn/nvn.h"

// ------------------------------------------------------------------ turns
enum { FREE, READY, RUNNING, WAITING };
typedef struct {
    KThread *t;           // NULL: a thread of Ceus's own that takes part (sound)
    pthread_cond_t go;
    int state;
    uint64_t until, seq;  // WAITING: when the wait ends by itself (NEVER: it doesn't). READY: in which order
    bool timeout, polite; // polite: it gave up its turn by itself (yield), so anyone else goes first
    bool loose;           // it didn't let go of its turn and runs beside the others now (watch)
} Runner;
#define NEVER (~0ull)
#define VSYNC_NS 16666667ull  // (as in hle/vi.c)
#define MAX_RUNNERS 512
static Runner runners[MAX_RUNNERS];  // (g_klock for all of this)
static int nrunners, nrunning, joining;
static uint64_t vnow = 1000000000ull, order, turns, slips;
static bool picking, stuck;
static uint32_t idle_yields;
static uint64_t clock_reads;
static Runner *holder;
static __thread Runner *t_me;

typedef struct { void (*fn)(void); uint64_t period, next; } Timer;
static Timer timers[8];
static int ntimers;

static int urgency(const Runner *r) { return r->t ? r->t->prio : 0; }  // (small is urgent)

static void run(Runner *r) {
    r->state = RUNNING, holder = r;
    nrunning++, turns++, clock_reads = 0;
    pthread_cond_signal(&r->go);
}

static Runner *next_ready(bool polite_too) {
    Runner *best = NULL;
    for (int i = 0; i < nrunners; i++) {
        Runner *r = &runners[i];
        if (r->state != READY || (r->polite && !polite_too)) continue;
        if (!best || (r->polite != best->polite ? best->polite : urgency(r) != urgency(best) ? urgency(r) < urgency(best) : r->seq < best->seq)) best = r;
    }
    return best;
}

// Time goes on to the next thing that happens. false: nothing ever will
static bool advance(void) {
    uint64_t at = NEVER;
    for (int i = 0; i < nrunners; i++) if (runners[i].state == WAITING && runners[i].until < at) at = runners[i].until;
    for (int i = 0; i < ntimers; i++) if (timers[i].next < at) at = timers[i].next;
    if (at == NEVER) return false;
    if (at > vnow) __atomic_store_n(&vnow, at, __ATOMIC_RELAXED);
    for (int i = 0; i < ntimers; i++)
        if (timers[i].next <= vnow) timers[i].next += timers[i].period, timers[i].fn();
    for (int i = 0; i < nrunners; i++) {
        Runner *r = &runners[i];
        if (r->state == WAITING && r->until <= vnow) r->state = READY, r->timeout = true, r->seq = ++order;
    }
    return true;
}

static void pick(void) {  // (nobody runs) the next one's turn
    picking = true;
    stuck = false;
    while (!joining) {
        Runner *r = next_ready(false);
        if (r) idle_yields = 0;
        else if ((r = next_ready(true)) && ++idle_yields > 64) {  // (they only wait for each other, so for the time)
            idle_yields = 0;
            if (advance()) continue;
        }
        if (r) { run(r); break; }
        if (!advance()) { stuck = true; break; }
    }
    picking = false;
}

static Runner *runner_new(KThread *t) {
    Runner *r = NULL;
    for (int i = 0; i < nrunners && !r; i++) if (runners[i].state == FREE) r = &runners[i];
    if (!r) {
        if (nrunners == MAX_RUNNERS) FATAL("[lab] too many threads\n");
        r = &runners[nrunners++];
        pthread_cond_init(&r->go, NULL);
    }
    r->t = t, r->until = NEVER, r->timeout = r->polite = false, r->seq = ++order;
    return r;
}
static Runner *runner_of(KThread *t) {
    for (int i = 0; i < nrunners; i++) if (runners[i].state != FREE && runners[i].t == t) return &runners[i];
    return NULL;
}

static void let_go(Runner *r) {
    if (r->loose) r->loose = false;
    else nrunning--;
}

// The end of a turn: `r` is READY or WAITING now. Returns when it has its next one
static void turn_over(Runner *r) {
    let_go(r);
    if (!nrunning && !picking) pick();
    while (r->state != RUNNING) pthread_cond_wait(&r->go, &g_klock);
}

// ------------------------------------------------------------------ what the kernel asks (LabClock)
static uint64_t clock_now(void) {
    // A thread that only looks at the clock until some time has gone by: after many looks each one takes a microsecond
    if (t_me && __atomic_add_fetch(&clock_reads, 1, __ATOMIC_RELAXED) > 2000) __atomic_add_fetch(&vnow, 1000, __ATOMIC_RELAXED);
    return __atomic_load_n(&vnow, __ATOMIC_RELAXED);
}

static bool clock_wait(KThread *t, uint64_t until) {
    (void)t;
    Runner *r = t_me;
    r->state = WAITING, r->until = until, r->timeout = false;
    turn_over(r);
    return !r->timeout;
}

static void clock_wake(KThread *t) {
    Runner *r = runner_of(t);
    if (!r || r->state != WAITING) return;
    r->state = READY, r->seq = ++order;
    if (!nrunning && !picking) pick();  // (from a thread that takes no part)
}

static void clock_start(KThread *t) {  // (by the one who starts it; t NULL: a thread of Ceus's own)
    pthread_mutex_lock(&g_klock);
    if (t) runner_new(t)->state = READY;
    else joining++;
    pthread_mutex_unlock(&g_klock);
}

static void clock_enter(KThread *t) {  // (by the new thread) returns with its first turn
    pthread_mutex_lock(&g_klock);
    if (t) t_me = runner_of(t);
    else t_me = runner_new(NULL), t_me->state = READY, joining--;
    if (!nrunning && !picking) pick();
    while (t_me->state != RUNNING) pthread_cond_wait(&t_me->go, &g_klock);
    pthread_mutex_unlock(&g_klock);
}

static void clock_leave(void) {  // (g_klock held)
    if (!t_me) return;
    let_go(t_me);
    t_me->state = FREE, t_me->t = NULL, t_me = NULL;
    if (!nrunning && !picking) pick();
}

static void clock_sleep(int64_t ns) {
    if (!t_me) { if (ns > 0) plat_sleep_until_ns(plat_now_ns() + (uint64_t)ns); return; }
    pthread_mutex_lock(&g_klock);
    if (ns > 0) clock_wait(NULL, vnow + (uint64_t)ns);
    else {
        t_me->state = READY, t_me->polite = true, t_me->seq = ++order;
        turn_over(t_me);
        t_me->polite = false;
    }
    pthread_mutex_unlock(&g_klock);
}

static void clock_timer(void (*fn)(void), uint64_t period) {
    pthread_mutex_lock(&g_klock);
    if (ntimers == 8) FATAL("[lab] too many timers\n");
    timers[ntimers++] = (Timer){fn, period, vnow + period};
    pthread_mutex_unlock(&g_klock);
}

static uint64_t seed = 1, randoms;
static uint64_t clock_random(void) {  // (splitmix64) in place of the system's random numbers
    __atomic_add_fetch(&randoms, 1, __ATOMIC_RELAXED);
    uint64_t z = __atomic_add_fetch(&seed, 0x9E3779B97F4A7C15ull, __ATOMIC_RELAXED);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

static int64_t clock_date(void) { return 1767225600 + (int64_t)(vnow / 1000000000ull); }  // (always the same day)

// Files are there at once, unless CEUS_LAB_DISK=<MB a second> asks for a slow disk (to find what only goes wrong while
// something is still loading). It is as slow in every run.
static double disk;
static void clock_read(uint64_t size) {
    if (disk > 0) clock_sleep((int64_t)(500000 + (double)size * 1000 / disk));  // (half a millisecond to find it)
}

// ------------------------------------------------------------------ the GPU that isn't there
uint64_t renderer_present_count(void);
void backend_present_none(void);  // runtime/nvn/vulkan/device.c
void modloader_frame(void);
static uint64_t gpu_lists;

static void list_read(uint64_t p, int depth) {
    for (int n = 0; n < 10000000; n++) {
        CmdRec *r = (CmdRec *)(uintptr_t)p;
        if (p < 0x10000 || r->size < sizeof(CmdRec) || (r->size & 7) || r->op >= CMD_COUNT) return;  // (as exec_list)
        switch (r->op) {
        case CMD_END: return;
        case CMD_JUMP: p = r->x[0]; continue;
        case CMD_CALL:
            for (uint64_t i = 0; i < r->x[0] && depth < 8; i++) list_read(((const uint64_t *)(const void *)r->extra)[i], depth + 1);
            break;
        case CMD_UPDATE_UNIFORM_BUFFER: memcpy((void *)(uintptr_t)(r->x[0] + r->x[2]), r->extra, r->x[3]); break;
        case CMD_COPY_BUFFER_TO_BUFFER: memmove((void *)(uintptr_t)r->x[1], (void *)(uintptr_t)r->x[0], r->x[2]); break;
        case CMD_REPORT_COUNTER: {  // (as in exec.c: type 1 counts samples, every object is visible)
            static uint64_t samples;
            uint64_t *out = (uint64_t *)(uintptr_t)r->x[1];
            if (!out) break;
            out[0] = (uint32_t)r->x[0] == 1 ? samples += 1u << 20 : 0;
            out[1] = (uint64_t)((unsigned __int128)vnow * 384 / 625);
            break;
        }
        default: break;
        }
        p += r->size;
    }
}

static void gpu_one(Cpu *c) { c->x[0] = 1; }
static void gpu_zero(Cpu *c) { c->x[0] = 0; }
static void gpu_nothing(Cpu *c) { (void)c; }
static void gpu_submit(Cpu *c) {
    const uint64_t *h = (const uint64_t *)(uintptr_t)c->x[2];
    for (int i = 0, n = (int)c->x[1]; i < n; i++) gpu_lists++, list_read(h[i], 0);
}
static void gpu_present(Cpu *c) {  // (every picture stays for two screen refreshes: the game's own 30 a second)
    (void)c;
    static uint64_t next;
    backend_present_none();
    modloader_frame();
    next = next + 2 * VSYNC_NS > vnow ? next + 2 * VSYNC_NS : vnow + 2 * VSYNC_NS;
    clock_sleep((int64_t)(next - vnow));
}
static void gpu_clock(Cpu *c) { c->x[0] = clock_now(); }

HostFn lab_gpu(const char *name) {  // (nvn_boot.c) what answers in place of the renderer's function, or NULL
    static const struct { const char *name; HostFn fn; } none[] = {
        {"nvnDeviceInitialize", gpu_one}, {"nvnQueueSubmitCommands", gpu_submit}, {"nvnQueueFinish", gpu_nothing},
        {"nvnSyncWait", gpu_zero}, {"nvnQueuePresentTexture", gpu_present}, {"nvnTextureReadTexels", gpu_nothing},
        {"nvnTextureReadTexelsStrided", gpu_nothing}, {"nvnDeviceGetCurrentTimestampInNanoseconds", gpu_clock},
    };
    for (size_t i = 0; i < sizeof none / sizeof *none; i++) if (!strcmp(name, none[i].name)) return none[i].fn;
    return NULL;
}

// ------------------------------------------------------------------ ticks
// The game's job graph runs once per tick on the main thread (console.c hooks it too, outside of this hook: the
// commands of a tick run after it). The place between two ticks is the start of the next one.
static GuestFn tick_original;
static pthread_mutex_t tick_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t tick_cond = PTHREAD_COND_INITIALIZER;
static bool paused, stepping, waiting;  // waiting: the main thread stands between two ticks
static uint64_t steps, nticks, tick_v0, tick_v, real_pause;
static double speed;       // 0: as fast as possible
static uint64_t pace_real, pace_v;

static void tick(Cpu *c) {
    if (!nticks) tick_v0 = tick_v = vnow;
    pthread_mutex_lock(&tick_lock);
    if (stepping && !steps) stepping = false, paused = true;
    if (paused && !steps) {
        uint64_t t0 = plat_now_ns();
        waiting = true;
        pthread_cond_broadcast(&tick_cond);
        while (paused && !steps) {
            pthread_mutex_unlock(&tick_lock);
            console_drain(c);
            Sleep(1);
            pthread_mutex_lock(&tick_lock);
        }
        waiting = false;
        real_pause += plat_now_ns() - t0;
        pace_real = 0;
    }
    if (steps) steps--;
    double x = speed;
    pthread_mutex_unlock(&tick_lock);
    if (x > 0) {
        uint64_t now = plat_now_ns();
        if (!pace_real) pace_real = now, pace_v = vnow;
        uint64_t due = pace_real + (uint64_t)((double)(vnow - pace_v) / x);
        if (due > now) plat_sleep_until_ns(due);
        else if (now - due > 200000000ull) pace_real = now, pace_v = vnow;  // (behind: no catching up)
    } else pace_real = 0;
    tick_v = vnow;
    nticks++;
    tick_original(c);
}

// Two places in the game look again and again whether something is loaded, without ever waiting. On the console the
// threads that load it run on other cores meanwhile; here each "not yet" ends the turn, or they would never have one.
static void give_way(Cpu *c) {
    uint64_t x0 = c->x[0];
    clock_sleep(0);
    c->x[0] = x0;
}
static GuestFn shaders_original, again_original;
static void shaders(Cpu *c) {  // (the main thread, while the game starts: are the shaders there?)
    shaders_original(c);
    if (!(c->x[0] & 1)) give_way(c);
}
static void again(Cpu *c) {    // (a loading job whose parts aren't all there puts itself back into its queue)
    again_original(c);
    give_way(c);
}

static bool said(char *out, size_t cap, const char *text) { snprintf(out, cap, "%s", text); return true; }
static bool fail(char *out, size_t cap, const char *why) { snprintf(out, cap, "%s", why); return false; }

// (these run on the asking client's thread: the main thread may stand still)
static bool cmd_pause(ConsoleCall *c, char *out, size_t cap) {
    if (c->argc != 1) return fail(out, cap, "Use lab.pause");
    if (c->cpu) return fail(out, cap, "Run separately");
    pthread_mutex_lock(&tick_lock);
    paused = true, stepping = false, steps = 0;
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += 60;
    int late = 0;
    while (!waiting && !late) late = pthread_cond_timedwait(&tick_cond, &tick_lock, &ts);
    uint64_t n = nticks;
    pthread_mutex_unlock(&tick_lock);
    if (late) return fail(out, cap, "The game didn't reach the end of a tick in 60 seconds. It pauses when it does");
    snprintf(out, cap, "{\"ticks\":%llu}", (unsigned long long)n);
    return true;
}

static bool cmd_run(ConsoleCall *c, char *out, size_t cap) {
    if (c->argc != 1) return fail(out, cap, "Use lab.run");
    pthread_mutex_lock(&tick_lock);
    paused = stepping = false, steps = 0;
    pthread_mutex_unlock(&tick_lock);
    return said(out, cap, "true");
}

static bool cmd_step(ConsoleCall *c, char *out, size_t cap) {
    char *end = "x";
    unsigned long long n = c->argc == 2 ? strtoull(c->argv[1], &end, 10) : 0;
    if (*end || !n || n > 1000000) return fail(out, cap, "Use lab.step N, 1 to 1000000");
    if (c->cpu) return fail(out, cap, "Run separately");
    pthread_mutex_lock(&tick_lock);
    if (stepping) { pthread_mutex_unlock(&tick_lock); return fail(out, cap, "Another lab.step is still running"); }
    if (!paused || !waiting) { pthread_mutex_unlock(&tick_lock); return fail(out, cap, "Use lab.pause first"); }
    uint64_t before = nticks, real = plat_now_ns();
    steps = n, stepping = true, waiting = false;
    while (!(waiting && paused)) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_sec += 10;
        uint64_t seen = nticks;
        if (pthread_cond_timedwait(&tick_cond, &tick_lock, &ts) && seen == nticks && !waiting) {
            pthread_mutex_unlock(&tick_lock);
            return fail(out, cap, "The game stands still: no tick for 10 seconds");
        }
        if (!stepping && !paused) { pthread_mutex_unlock(&tick_lock); return fail(out, cap, "Stopped by lab.run"); }
    }
    uint64_t done = nticks - before;
    pthread_mutex_unlock(&tick_lock);
    real = plat_now_ns() - real;
    if (done != n) return fail(out, cap, "Stopped by lab.pause");
    snprintf(out, cap, "{\"ticks\":%llu,\"stepped\":%llu,\"ms\":%.1f,\"per_second\":%.0f}", (unsigned long long)nticks,
             (unsigned long long)done, real / 1e6, done * 1e9 / (real ? real : 1));
    return true;
}

static bool cmd_speed(ConsoleCall *c, char *out, size_t cap) {
    char *end = "x";
    double x = c->argc == 2 ? strtod(c->argv[1], &end) : -1;
    if (*end || !(x >= 0 && x <= 1000)) return fail(out, cap, "Use lab.speed X: 1 is the game's own speed, 0 as fast as possible");
    pthread_mutex_lock(&tick_lock);
    speed = x, pace_real = 0;
    pthread_mutex_unlock(&tick_lock);
    snprintf(out, cap, "%g", x);
    return true;
}

// Every random number generator of the game takes its first number from the system when it is made (cb84c4): a battle's
// when it begins, some when the game starts.
static bool cmd_seed(ConsoleCall *c, char *out, size_t cap) {
    char *end = "x";
    uint64_t n = c->argc == 2 && c->argv[1][0] != '-' ? strtoull(c->argv[1], &end, 0) : 0;
    if (*end || end == c->argv[1]) return fail(out, cap, "Use lab.seed N, a whole number");
    __atomic_store_n(&seed, n, __ATOMIC_RELAXED);
    snprintf(out, cap, "%llu", (unsigned long long)n);
    return true;
}

void lab_full_info(char *out, size_t cap) {  // (lab.info: more fields)
    uint64_t real = plat_now_ns() - lab_ready_ns() - real_pause;
    snprintf(out, cap, ",\"ticks\":%llu,\"paused\":%s,\"speed\":%g,\"game_ms\":%llu,\"ticks_per_second\":%.1f,\"presents\":%llu,"
             "\"turns\":%llu,\"slips\":%llu,\"stuck\":%s,\"gpu_lists\":%llu,\"randoms\":%llu",
             (unsigned long long)nticks, paused ? "true" : "false", speed, (unsigned long long)((tick_v - tick_v0) / 1000000),
             nticks && real ? nticks * 1e9 / (double)real : 0.0, (unsigned long long)renderer_present_count(),
             (unsigned long long)turns, (unsigned long long)slips, stuck ? "true" : "false", (unsigned long long)gpu_lists,
             (unsigned long long)randoms);
}

// ------------------------------------------------------------------ a thread that doesn't let go
static DWORD WINAPI watch(void *unused) {
    (void)unused;
    uint64_t last = 0, since = plat_now_ns();
    for (;;) {
        Sleep(50);
        pthread_mutex_lock(&g_klock);
        uint64_t now = plat_now_ns();
        if (turns != last || waiting || !nrunning) last = turns, since = now;
        else if (now - since > 2000000000ull) {
            KThread *t = holder->t;
            if (slips++ < 20) LOG("[lab] thread %llu keeps its turn for 2 seconds: the others go on beside it\n", (unsigned long long)(t ? t->id : 0));
            if (slips <= 3 && getenv("CEUS_LAB_SLIPS")) plat_dump_threads();
            holder->loose = true;
            nrunning--;
            pick();
            last = turns, since = now;
        }
        pthread_mutex_unlock(&g_klock);
    }
    return 0;
}

static void no_region(uint64_t addr, uint64_t size, bool mapped) { (void)addr; (void)size; (void)mapped; }  // (backed when touched)
static bool not_abandoned(void) { return false; }
static void no_unwind(void) {}

void lab_full_option(void) {
    static const LabHooks hooks = {.region = no_region, .abandoned = not_abandoned, .unwind = no_unwind};
    static const LabClock clock = {clock_now, clock_wait, clock_wake, clock_start, clock_enter, clock_leave, clock_sleep,
                                   clock_timer, clock_random, clock_date, lab_gpu};
    g_kernel_lab = &hooks;
    g_lab_clock = &clock;
    g_fs_lab = clock_read;
    const char *s = getenv("CEUS_LAB_SEED");
    if (s && *s) seed = strtoull(s, NULL, 0);
    s = getenv("CEUS_LAB_DISK");
    if (s) disk = atof(s);
    _putenv_s("CEUS_NO_AUDIO", "1");       // (the mixer runs, in the lab's time: the game waits for sounds to end)
    _putenv_s("CEUS_RENDER_THREAD", "0");
    _putenv_s("CEUS_TEX_PREFETCH", "0");
    _putenv_s("CEUS_SMOOTH60", "0");
    _putenv_s("CEUS_HANG_DUMP", "0");      // (a pause isn't a hang)
}

void lab_full_boot(void) {
    if (!game_hook(MAIN_BASE + 0x296adc8, tick, &tick_original, "lab") ||
        !game_hook(MAIN_BASE + 0x274226c, shaders, &shaders_original, "lab") ||
        !game_hook(MAIN_BASE + 0x299de54, again, &again_original, "lab"))
        FATAL("[lab] can't hook the main loop\n");
    CloseHandle(CreateThread(NULL, 0, watch, NULL, 0, NULL));
    if (getenv("CEUS_LAB_PAUSED")) paused = true;
    console_register("lab.pause", "", "Stop the game between two ticks.", CONSOLE_ANY_THREAD | CONSOLE_NEEDS_TICKS, cmd_pause);
    console_register("lab.run", "", "Let the game go on.", CONSOLE_ANY_THREAD | CONSOLE_NEEDS_TICKS, cmd_run);
    console_register("lab.step", "N", "Run exactly N ticks and stop again.", CONSOLE_ANY_THREAD | CONSOLE_NEEDS_TICKS, cmd_step);
    console_register("lab.seed", "N", "The system's random numbers start again from N: for every generator the game makes from now on.", CONSOLE_NEEDS_TICKS, cmd_seed);
    console_register("lab.speed", "X", "1 is the game's own speed, 0 as fast as possible.", CONSOLE_ANY_THREAD | CONSOLE_NEEDS_TICKS, cmd_speed);
}
#endif
