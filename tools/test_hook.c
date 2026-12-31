// tools/test_hook.py: runtime/hook.c on a small library of generated-style functions.
// HOOK_LIB=1 / 2: the library's two files (calls within a file and across), else the test program: the real hook.c and
// dispatch.c, with the rest of the runtime stubbed.
#ifdef HOOK_LIB
#include "cpu.h"

#define TAIL __attribute__((musttail)) return
#define DECL(a) void f_##a(Cpu *c)
#ifdef _WIN32
#define ARG0 "%rcx"
#else
#define ARG0 "%rdi"
#endif
void host_thing(Cpu *c);
DECL(7000001000); DECL(7000001010); DECL(7000001080); DECL(70000010e0); DECL(7000001100);

#if HOOK_LIB == 1
DECL(7000001020) { FN_ENTER(0x7000001020ull); c->x[30] = 0x7000001024ull; f_7000001000(c); c->x[1] = c->x[0]; return; }
DECL(7000001030) { FN_ENTER(0x7000001030ull); TAIL f_7000001000(c); }
DECL(7000001040) { FN_ENTER(0x7000001040ull); c->pc = c->x[3]; TAIL rt_dispatch(c); }
DECL(7000001050) {  // (x19.. in locals, a loop, calls)
    FN_ENTER(0x7000001050ull);
    uint64_t xr_19 = c->x[19], xr_20 = c->x[20], xr_21 = c->x[21], xr_22 = c->x[22];
    uint64_t s19 = xr_19, s20 = xr_20, s21 = xr_21, s22 = xr_22;
    xr_19 = c->x[1]; xr_20 = c->x[2]; xr_21 = 0; xr_22 = 0;
L_7000001058:;
    xr_21 = xr_21 + LD64(xr_19); xr_19 = xr_19 + 8;
    c->x[0] = xr_22; c->x[30] = 0x7000001060ull; f_7000001000(c); xr_22 = c->x[0];
    if (xr_19 != xr_20) { goto L_7000001058; }
    c->x[0] = xr_21; c->x[1] = xr_22;
    xr_19 = s19; xr_20 = s20; xr_21 = s21; xr_22 = s22;
    c->x[19] = xr_19; c->x[20] = xr_20; c->x[21] = xr_21; c->x[22] = xr_22; return;
}
DECL(7000001060) {  // (a frame that needs a stack probe on Windows)
    FN_ENTER(0x7000001060ull);
    volatile uint64_t a[1200];
    a[c->x[0] % 1200] = c->x[0]; c->x[30] = 0x7000001064ull; f_7000001000(c); c->x[0] += a[(c->x[0] - 1) % 1200]; return;
}
DECL(7000001070) {  // (a guest setjmp site: f_7000001100 leaves by a guest longjmp)
    FN_ENTER(0x7000001070ull);
    c->x[30] = 0x7000001074ull; if (setjmp(rt_setjmp_site(c, 0x7000001074ull)->host)) goto L_7000001074; f_7000001010(c);
    c->x[30] = 0x7000001078ull; f_7000001100(c);
    c->x[0] = 1; return;
L_7000001074:;
    c->x[0] = 77; return;
}
DECL(70000010b0) {  // (calls itself)
    FN_ENTER(0x70000010b0ull);
    if (c->x[0] == 0) { goto L_70000010c0; }
    c->x[0] = c->x[0] - 1; c->x[1] = c->x[1] + 1; c->x[30] = 0x70000010bcull; f_70000010b0(c);
L_70000010c0:;
    c->x[2] = c->x[2] + 1; return;
}
DECL(70000010c0) {  // (keeps vectors across a call)
    FN_ENTER(0x70000010c0ull);
    __uint128_t a = c->v[0], b = c->v[1];
    c->x[30] = 0x70000010c4ull; f_7000001000(c); c->v[0] = a ^ b; c->v[1] = a + b; return;
}
DECL(70000010d0) {  // (a loop of tail calls through two functions)
    FN_ENTER(0x70000010d0ull);
    if (c->x[0] == 0) { return; }
    c->x[0] = c->x[0] - 1; TAIL f_70000010e0(c);
}
// Not made by the generator: first instructions that refer to rip, one of them with an immediate behind the address
int64_t rip_value __attribute__((visibility("hidden"))) = 0x1234567;
__attribute__((naked)) DECL(7000001200) { __asm__("mov rip_value(%rip), %rax\n mov %rax, (" ARG0 ")\n ret"); }
__attribute__((naked)) DECL(7000001210) { __asm__("cmpl $0x1234567, rip_value(%rip)\n sete %al\n movzbl %al, %eax\n mov %rax, (" ARG0 ")\n ret"); }
// and ones that must be refused: a branch, a bare return, a call, an instruction of no known kind
__attribute__((naked)) DECL(7000001220) { __asm__("test %rax, %rax\n jne 1f\n nop\n1: ret"); }
__attribute__((naked)) DECL(7000001230) { __asm__("ret\n .byte 0xcc, 0xcc, 0xcc, 0xcc, 0xcc"); }
__attribute__((naked)) DECL(7000001240) { __asm__("push %rax\n call 1f\n1: pop %rax\n pop %rax\n ret"); }
__attribute__((naked)) DECL(7000001250) { __asm__("rdtsc\n cpuid\n ud2"); }

#define FNS(X) X(7000001000) X(7000001010) X(7000001020) X(7000001030) X(7000001040) X(7000001050) X(7000001060) \
    X(7000001070) X(7000001080) X(70000010b0) X(70000010c0) X(70000010d0) X(70000010e0) X(7000001100) X(7000001200) \
    X(7000001210) X(7000001220) X(7000001230) X(7000001240) X(7000001250)
#define P(a) f_##a,
#define A(a) 0x##a##ull,
const uint64_t main_fn_addrs[] = {FNS(A)};
const GuestFn main_fn_ptrs[] = {FNS(P)};
const uint64_t main_fn_count = sizeof main_fn_addrs / sizeof main_fn_addrs[0];
// (two guest functions on one piece of code)
const uint64_t sdk_fn_addrs[] = {0x7008000000ull, 0x7008000010ull}, sdk_fn_count = 2;
extern void f_7008000000(Cpu *c);
const GuestFn sdk_fn_ptrs[] = {f_7008000000, f_7008000000};
#else
DECL(7000001000) { FN_ENTER(0x7000001000ull); c->x[0] = c->x[0] + 1; return; }
DECL(7000001010) { FN_ENTER(0x7000001010ull); return; }
DECL(7000001080) { host_thing(c); }  // (an HLE wrapper: no FN_ENTER)
DECL(70000010d0);
DECL(70000010e0) { FN_ENTER(0x70000010e0ull); c->x[1] = c->x[1] + 1; TAIL f_70000010d0(c); }
DECL(7000001100) { FN_ENTER(0x7000001100ull); c->pc = 0x7000001074ull; TAIL rt_dispatch(c); }
DECL(7008000000) { FN_ENTER(0x7008000000ull); c->x[0] = 9; return; }
#endif

#else  // ---- the test program
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gamelib.h"
#include "hle.h"
#include "hook.h"
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#include <execinfo.h>
#endif

// ---- the runtime around hook.c and dispatch.c
volatile int g_fnprof;
static uint64_t prof_addr;
static int prof_hits;
void fnprof_hit(uint64_t a, uint64_t lr, uint64_t x0) { (void)lr, (void)x0; prof_addr = a, prof_hits++; }
static GameLibTables lib;
const GameLibTables *gamelib_tables(void) { return lib.abi ? &lib : NULL; }
uint64_t loader_find_symbol(const char *n) { (void)n; return 0; }
const char *loader_symbol_at(uint64_t a, uint64_t *off) { (void)a; *off = 0; return NULL; }
void plat_commit(uint64_t a, uint64_t n) { (void)a, (void)n; }
int plat_protect(uint64_t a, uint64_t n, int p) { (void)a, (void)n, (void)p; return -1; }
const char *plat_symbol(uint64_t pc, uint64_t *off) { (void)pc, (void)off; return NULL; }
void plat_print_backtrace(void) {}
void plat_fatal_notice(void) {}
void plat_crash_handler_install(void) {}
void rt_fatal_msg(const char *f, ...) { fprintf(stderr, "FATAL %s", f); }
void rt_crash_fault(const char *w, uint64_t a, uint64_t b) { (void)w, (void)a, (void)b; }
void rt_unwind_point(void) {}
Cpu *kernel_current_cpu(void) { return NULL; }
uint64_t renderer_present_count(void) { return 0; }
const char *rt_host_fn_name(uint64_t pc, uint64_t *offset);

#ifdef _WIN32
__attribute__((section(".rst$a"), used)) static const ResetFn __start_resets[1];
__attribute__((section(".rst$z"), used)) static const ResetFn __stop_resets[1];
#else
extern const ResetFn __start_resets[], __stop_resets[];
#endif
static void reboot(void) {  // (as runtime/main.c teardown + boot)
    const ResetFn *start = __start_resets, *stop = __stop_resets;
    __asm__("" : "+r"(start), "+r"(stop));
    for (const ResetFn *p = start; p < stop; p++) if (*p) (*p)();
    dispatch_init();
    game_hooks_boot();
}

static int bad, checks;
#define CHECK(e) do { checks++; if (!(e)) bad++, printf("%s:%d: %s\n", __FILE__, __LINE__, #e); } while (0)

static int frames, thing_mode;
static jmp_buf out;
void host_thing(Cpu *c) {  // (what the library's wrapper calls)
    void *f[62];
#ifdef _WIN32
    frames = CaptureStackBackTrace(0, 62, f, NULL);
#else
    frames = backtrace(f, 62);
#endif
    if (thing_mode) longjmp(out, 1);
    c->x[0] += 100;
}

static Cpu cpu;
static uint64_t stack[64];
static Cpu *fresh(void) {
    memset(&cpu, 0, sizeof cpu);
    for (int i = 0; i < 31; i++) cpu.x[i] = 0x100 + i;
    for (int i = 0; i < 32; i++) cpu.v[i] = ((__uint128_t)i << 70) + i;
    cpu.sp = (uint64_t)(uintptr_t)&stack[32];
    return &cpu;
}
static Cpu *run(uint64_t addr, uint64_t x0) { Cpu *c = fresh(); c->x[0] = x0; guest_call(c, addr); return c; }

// pass-through hooks, by kind of end
static int hits[3], pass_hits[64];  // (hits[0]: all of the pass-through ones)
static GuestFn orig[64], first_orig, second_orig, replaced_orig, reg_orig, late_orig, unused = host_thing;
#define PASS(n) static void pass_##n(Cpu *c) { hits[0]++, pass_hits[n]++; __attribute__((musttail)) return orig[n](c); }
PASS(0) PASS(1) PASS(2) PASS(3) PASS(4) PASS(5) PASS(6) PASS(7) PASS(8) PASS(9) PASS(10) PASS(11) PASS(12) PASS(13) PASS(14) PASS(15)
static const struct { uint64_t addr; GameHookFn fn; } pass[] = {
    {0x7000001000, pass_0}, {0x7000001010, pass_1}, {0x7000001020, pass_2}, {0x7000001030, pass_3}, {0x7000001040, pass_4},
    {0x7000001050, pass_5}, {0x7000001060, pass_6}, {0x7000001070, pass_7}, {0x7000001080, pass_8}, {0x70000010b0, pass_9},
    {0x70000010c0, pass_10}, {0x70000010d0, pass_11}, {0x70000010e0, pass_12}, {0x7000001100, pass_13},
    {0x7000001200, pass_14}, {0x7000001210, pass_15}};
enum { NPASS = sizeof pass / sizeof pass[0] };

static void first(Cpu *c) { hits[1]++; c->x[5] = c->x[5] * 10 + 1; first_orig(c); c->x[0] += 1000; }
static void second(Cpu *c) { hits[2]++; c->x[5] = c->x[5] * 10 + 2; second_orig(c); c->x[0] *= 2; }
static void replaced(Cpu *c) { c->x[0] = 4242; }
static void late(Cpu *c) { late_orig(c); }
static void keeps_regs(Cpu *c) {  // (calls another game function before the original: its arguments survive)
    Cpu *was = malloc(sizeof *was);
    memcpy(was, c, offsetof(Cpu, dcache));
    uint64_t arg = 6;
    CHECK(game_call(c, 0x7000001060, &arg, 1) == 7 + 6 + 1000 || !first_orig);
    CHECK(!memcmp(was->x, c->x, 31 * 8) && !memcmp(was->v, c->v, sizeof c->v) && was->sp == c->sp && was->pc == c->pc);
    free(was);
    __attribute__((musttail)) return reg_orig(c);
}

HLE_FUNC("test", hle_test) { (void)c; }  // (ELF: the section dispatch.c looks through must exist)

static int built_in_hits;
GAME_HOOK(built_in, 0x7000001010) { built_in_hits++; __attribute__((musttail)) return built_in_original(c); }
GAME_HOOK(built_in_missing, 0x7000009990) { built_in_hits += 100; built_in_missing_original(c); }

static uint64_t data[4] = {5, 6, 7, 8};
static void behaviour(void) {  // every function's result, hooked or not
    Cpu *c = run(0x7000001000, 4);
    CHECK(c->x[0] == 5 && c->x[30] == 0x100 + 30);
    c = run(0x7000001010, 4); CHECK(c->x[0] == 4);
    c = run(0x7000001020, 4); CHECK(c->x[0] == 5 && c->x[1] == 5);
    c = run(0x7000001030, 4); CHECK(c->x[0] == 5);
    c = fresh(); c->x[0] = 4, c->x[3] = 0x7000001000; guest_call(c, 0x7000001040); CHECK(c->x[0] == 5);
    c = fresh(); c->x[1] = (uint64_t)(uintptr_t)data, c->x[2] = (uint64_t)(uintptr_t)(data + 4);
    guest_call(c, 0x7000001050);
    CHECK(c->x[0] == 26 && c->x[1] == 4 && c->x[19] == 0x113 && c->x[22] == 0x116);
    c = run(0x7000001060, 6); CHECK(c->x[0] == 13);
    c = run(0x7000001070, 6); CHECK(c->x[0] == 77);
    c = run(0x7000001080, 6); CHECK(c->x[0] == 106);
    c = fresh(); c->x[0] = 9, c->x[1] = c->x[2] = 0; guest_call(c, 0x70000010b0); CHECK(c->x[1] == 9 && c->x[2] == 10);
    c = fresh(); __uint128_t a = c->v[0], b = c->v[1]; guest_call(c, 0x70000010c0); CHECK(c->v[0] == (a ^ b) && c->v[1] == a + b);
    c = fresh(); c->x[0] = 3000000, c->x[1] = 0; guest_call(c, 0x70000010d0); CHECK(c->x[1] == 3000000);  // (no stack growth)
    c = run(0x7000001200, 0); CHECK(c->x[0] == 0x1234567);
    c = run(0x7000001210, 0); CHECK(c->x[0] == 1);
}

int main(int argc, char **argv) {
    bool inlined = argc > 2 && !strcmp(argv[2], "inlined"), other = argc > 2 && !strcmp(argv[2], "other");
    bool off = getenv("CEUS_GAME_HOOKS") != NULL;
    setvbuf(stdout, NULL, _IONBF, 0);
#ifdef _WIN32
    HMODULE h = LoadLibraryA(argv[1]);
    GameLibEntry entry = h ? (GameLibEntry)(void *)GetProcAddress(h, GAMELIB_ENTRY) : NULL;
#else
    void *h = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    GameLibEntry entry = h ? (GameLibEntry)dlsym(h, GAMELIB_ENTRY) : NULL;
#endif
    if (!entry) { printf("can't load %s\n", argv[1]); return 1; }
    lib = *entry();
    if (other) lib.id = "dev-0123456789ABCDEF";
    dispatch_init();
    behaviour();
    run(0x7000001080, 0);
    int plain_frames = frames;

    if (other || off) {  // another game version, or switched off: the built-in hooks stay out, nothing is patched
        game_hooks_boot();
        behaviour();
        CHECK(!built_in_hits && !built_in_original);
        printf("%d of %d checks passed\n", checks - bad, checks);
        return bad != 0;
    }

    // refused, untouched and still running
    const uint64_t refuse[] = {0x7000001220, 0x7000001230, 0x7000001240, 0x7000001250, 0x7000001004, 0x7008000000};
    for (unsigned i = 0; i < sizeof refuse / sizeof refuse[0]; i++) {
        uint8_t before[16];
        GuestFn f = dispatch_lookup(refuse[i]);
        if (f) memcpy(before, (void *)(uintptr_t)f, 16);
        unused = host_thing;
        CHECK(!game_hook(refuse[i], replaced, &unused, "refused") && !unused);
        CHECK(!f || !memcmp(before, (void *)(uintptr_t)f, 16));
    }
    CHECK(run(0x7000001220, 3)->x[0] == 3 && run(0x7000001230, 3)->x[0] == 3 && run(0x7000001240, 3)->x[0] == 3);

    // a hook on every function that changes nothing: the moved instructions do what they did
    for (int i = 0; i < NPASS; i++) CHECK(game_hook(pass[i].addr, pass[i].fn, &orig[i], "pass"));
    behaviour();
    for (int i = 0; i < NPASS; i++) CHECK(pass_hits[i] > 0);
    hits[0] = 0; run(0x7000001020, 4); CHECK(hits[0] == 2);  // (direct)
    hits[0] = 0; run(0x7000001030, 4); CHECK(hits[0] == 2);  // (tail)
    hits[0] = 0; fresh()->x[3] = 0x7000001000; guest_call(&cpu, 0x7000001040); CHECK(hits[0] == 2);  // (indirect)
    hits[0] = 0; run(0x70000010b0, 9); CHECK(inlined ? hits[0] >= 1 : hits[0] == 10);  // (from its own file)
    run(0x7000001080, 0); CHECK(frames >= plain_frames);  // (the stack can be walked through a hook)
    g_fnprof = 1; prof_hits = 0; run(0x7000001000, 4); CHECK(prof_hits == 1 && prof_addr == 0x7000001000); g_fnprof = 0;

    // crash reports: a pc in the moved instructions is the function's
    for (int i = 0; i < NPASS; i++) {
        char want[32];
        uint64_t off_ = 99;
        snprintf(want, sizeof want, "f_%llx", (unsigned long long)pass[i].addr);
        const char *got = rt_host_fn_name((uint64_t)(uintptr_t)orig[i] + 1, &off_);
        CHECK(got && !strcmp(got, want) && off_ == 1);
    }

    // host longjmp out of a hooked function through a hook that waits for its original (a reboot's way out)
    CHECK(game_hook(0x7000001080, late, &late_orig, "late"));
    thing_mode = 1;
    if (!setjmp(out)) { run(0x7000001080, 0); CHECK(!"longjmp"); }
    thing_mode = 0;
    CHECK(run(0x7000001080, 1)->x[0] == 101);

    // chaining: the last added first; the same one again changes nothing; a replacement hides the rest
    CHECK(game_hook(0x7000001000, first, &first_orig, "first") && game_hook(0x7000001000, second, &second_orig, "second"));
    GuestFn again = NULL;
    CHECK(game_hook(0x7000001000, first, &again, "first") && again == first_orig && second_orig == first);
    fresh()->x[0] = 4, cpu.x[5] = 0; guest_call(&cpu, 0x7000001020);
    CHECK(cpu.x[5] == 21 && cpu.x[0] == 2010 && cpu.x[1] == 2010 && hits[1] == 1 && hits[2] == 1);
    fresh()->x[0] = 4; first_orig(&cpu); CHECK(cpu.x[0] == 5);
    CHECK(game_hook(0x7000001000, replaced, &replaced_orig, "replaced") && run(0x7000001030, 1)->x[0] == 4242);
    fresh()->x[0] = 4; replaced_orig(&cpu); CHECK(cpu.x[0] == 2010);

    // a game call from a hook
    first_orig = NULL;  // (the replacement above stays: only the registers matter here)
    CHECK(game_hook(0x7000001200, keeps_regs, &reg_orig, "regs") && run(0x7000001200, 3)->x[0] == 0x1234567);

    // built-in hooks, no patching once the game runs, an in-place reboot
    game_hooks_boot();
    CHECK(built_in_original && !built_in_missing_original);
    run(0x7000001010, 0); CHECK(built_in_hits == 1);
    GuestFn o = NULL;
    CHECK(!game_hook(0x7000001010, replaced, &o, "too late") && !o);
    reboot();
    run(0x7000001010, 0); CHECK(built_in_hits == 2);
    for (int i = 0; i < NPASS; i++) { GuestFn was = orig[i]; CHECK(game_hook(pass[i].addr, pass[i].fn, &orig[i], "pass") && orig[i] == was); }
    hits[0] = 0; run(0x7000001010, 0); CHECK(hits[0] == 1);

    printf("%d of %d checks passed\n", checks - bad, checks);
    return bad != 0;
}
#endif
