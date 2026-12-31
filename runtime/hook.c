// Hooks on recompiled game functions (hook.h): an inline detour on the function's host code in ceusgame.dll / .so.
//
// The entry becomes `jmp stub` (5 bytes: rel32, so the stubs live within 2 GB of the library). The stub jumps through
// Slot.head, the newest hook; no register is touched, so tail calls and the host's arguments pass through. The
// instructions the jump overwrote go to Slot.moved, followed by a jump to the rest of the function.
// Generated functions begin with FN_ENTER (cpu.h), so the overwritten part is some of: the prologue's pushes, the frame
// setup, and the load of g_fnprof's address through the import table / GOT (relative to rip: adjusted for its new
// place). Its branches come later and nothing jumps back into it. Anything else is refused (insn_len).
// The moved code holds no call, so its address is never a return address: Windows' unwinder (longjmp, the crash
// report) only meets the function itself and the hook, which both have unwind data. Only jumps are added, which is
// also what CET's shadow stack allows; new executable memory is a valid Control Flow Guard target by default.
#include "hook.h"

#include <stdlib.h>
#include <string.h>

#include "gamelib.h"
#include "hle.h"

#define MAX_HOOKS 1024
#define BUILD_111 "-AEE8F150DDA1B5A8"  // in the library's id (gamelib_full_id): the main program it was made from

typedef struct {
    GuestFn head;       // the hook that runs first
    uint8_t stub[8];    // jmp *head(%rip)
    uint8_t moved[48];  // the function's first instructions, jmp to the rest: the first hook's original
} Slot;
_Static_assert(sizeof(Slot) == 64, "Slot");

static struct { uint64_t addr; GameHookFn fn; GuestFn original; Slot *slot; uint8_t *entry; } g_hooks[MAX_HOOKS];
static int g_nhooks;
static bool g_running;  // guest threads may be executing the code: nothing is patched
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

#if defined(__x86_64__) && (defined(_WIN32) || defined(__linux__))
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif

#define JMP_LEN 5
#define REGION 0x10000u  // (Windows' allocation granularity)

// The length of the instruction at p; 0: not one of those a function starts with. *rip: offset of its rip-relative
// disp32 (0: none). *jump: control doesn't come out behind it.
static int insn_len(const uint8_t *p, int *rip, bool *jump) {
    const uint8_t *s = p;
    bool w = false;
    int imm = 0, disp;
    *rip = 0, *jump = false;
    if ((*p & 0xF0) == 0x40) w = *p++ & 8;  // REX
    uint8_t op = *p++;
    if (op >= 0x50 && op <= 0x5F) return (int)(p - s);                        // push / pop
    if (op >= 0xB8 && op <= 0xBF) return (int)(p - s) + (w ? 8 : 4);          // mov $imm, reg (a big frame's size)
    if (op == 0xE9) { *rip = (int)(p - s), *jump = true; return *rip + 4; }   // jmp (an HLE wrapper)
    switch (op) {
    case 0x31: case 0x33: case 0x39: case 0x3B: case 0x85: case 0x89: case 0x8B: case 0x8D: break;  // xor cmp test mov lea
    case 0x83: imm = 1; break;                                                // add / sub / cmp $imm8
    case 0x81: case 0xC7: imm = 4; break;                                     // the same with $imm32, mov $imm32
    case 0xC5: p++;  /* fallthrough */                                        // (VEX: vmovaps...)
    case 0x0F: if ((*p & 0xFE) != 0x10 && (*p & 0xFE) != 0x28) return 0; p++; break;  // movups / movaps (saved xmm6..)
    case 0xFF: if (*p != 0x25) return 0; *jump = true; break;                 // jmp *import(%rip)
    default: return 0;
    }
    int mod = *p >> 6, rm = *p & 7;
    p++;
    disp = mod == 1 ? 1 : mod == 2 ? 4 : 0;
    if (mod != 3 && rm == 4) { if (!mod && (*p & 7) == 5) disp = 4; p++; }    // SIB
    else if (!mod && rm == 5) disp = 4, *rip = (int)(p - s);
    return (int)(p - s) + disp + imm;
}

static bool put_rel32(uint8_t *at, int64_t v) {
    int32_t d = (int32_t)v;
    memcpy(at, &d, 4);
    return d == v;
}

// Writes into code. Writable and executable at once while it does: a system that forbids changed code (SELinux
// execmod) then says so before anything is written.
static bool code_write(void *dst, const void *src, size_t n) {
    uintptr_t a = (uintptr_t)dst & ~(uintptr_t)0xFFF;
    size_t size = (((uintptr_t)dst + n + 0xFFF) & ~(uintptr_t)0xFFF) - a;
#ifdef _WIN32
    DWORD old, prev;
    if (!VirtualProtect((void *)a, size, PAGE_EXECUTE_READWRITE, &old)) return false;
    memcpy(dst, src, n);
    VirtualProtect((void *)a, size, PAGE_EXECUTE_READ, &prev);
    FlushInstructionCache(GetCurrentProcess(), dst, n);
#else
    if (mprotect((void *)a, size, PROT_READ | PROT_WRITE | PROT_EXEC)) return false;
    memcpy(dst, src, n);
    mprotect((void *)a, size, PROT_READ | PROT_EXEC);
    __builtin___clear_cache((char *)dst, (char *)dst + n);
#endif
    return true;
}

static bool near_enough(const void *a, const void *b) {  // (a margin for what the code there refers to itself)
    int64_t d = (int64_t)((uintptr_t)a - (uintptr_t)b);
    return d > -0x70000000ll && d < 0x70000000ll;
}

static void *region_at(uintptr_t a) {
#ifdef _WIN32
    return VirtualAlloc((void *)a, REGION, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READ);
#else
#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif
    void *p = mmap((void *)a, REGION, PROT_READ | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (p == MAP_FAILED) return NULL;
    if (p != (void *)a) { munmap(p, REGION); return NULL; }  // (before Linux 4.17: only a hint)
    return p;
#endif
}

static Slot *slot_new(const uint8_t *entry) {
    static Slot *region;
    static unsigned used;
    if (!region || used == REGION / sizeof(Slot) || !near_enough(region, entry)) {
        uintptr_t base = (uintptr_t)entry & ~(uintptr_t)(REGION - 1);
        Slot *r = NULL;
        for (uintptr_t d = 0x100000; !r && d < 0x70000000; d += 0x100000) {  // (the nearest free place)
            if (base > d) r = region_at(base - d);
            if (!r) r = region_at(base + d);
        }
        if (!r) return NULL;
        region = r, used = 0;
    }
    return &region[used++];
}

// The function at entry gets a slot whose head is fn. NULL: *why.
static Slot *detour(uint8_t *entry, GameHookFn fn, const char **why) {
    Slot s = {.head = fn, .stub = {0xFF, 0x25}};
    int rips[JMP_LEN], nrips = 0, n = 0;
    bool jump = false;
    while (n < JMP_LEN && !jump) {
        int rip, len = insn_len(entry + n, &rip, &jump);
        if (!len) { *why = "its first instructions aren't ones that can be moved"; return NULL; }
        if (rip) rips[nrips++] = n + rip;
        n += len;
    }
    Slot *slot = slot_new(entry);
    if (!slot) { *why = "no free memory near the game code"; return NULL; }
    bool ok = put_rel32(s.stub + 2, (int64_t)offsetof(Slot, head) - (int64_t)(offsetof(Slot, stub) + 6));
    memcpy(s.moved, entry, n);
    for (int i = 0; i < nrips; i++) {
        int32_t d;
        memcpy(&d, entry + rips[i], 4);
        ok &= put_rel32(s.moved + rips[i], d + (int64_t)(entry - slot->moved));
    }
    if (!jump) {
        s.moved[n] = 0xE9;
        ok &= put_rel32(s.moved + n + 1, (entry + n) - (slot->moved + n + JMP_LEN));
    }
    uint8_t patch[32];
    memset(patch, 0xCC, sizeof patch);  // (int3: nothing should ever land behind the jump)
    patch[0] = 0xE9;
    ok &= put_rel32(patch + 1, slot->stub - (entry + JMP_LEN));
    if (!ok) { *why = "its code is too far from what it refers to"; return NULL; }
    if (!code_write(slot, &s, sizeof s) || !code_write(entry, patch, n)) {
        *why = "the system doesn't let the game code be changed";
        return NULL;
    }
    return slot;
}

static bool set_head(Slot *slot, GameHookFn fn) { return code_write(&slot->head, &fn, sizeof fn); }
#else
static Slot *detour(uint8_t *entry, GameHookFn fn, const char **why) {
    (void)entry, (void)fn;
    *why = "hooks need an x86-64 Windows or Linux";
    return NULL;
}
static bool set_head(Slot *slot, GameHookFn fn) { (void)slot, (void)fn; return false; }
#endif

// Two guest functions on one piece of host code (a linker folding identical ones): a hook would catch both.
static bool shared_code(GuestFn f) {
    const GameLibTables *g = gamelib_tables();
    int n = 0;
    for (uint32_t m = 0; g && m < g->nmods; m++)
        for (uint64_t i = 0; i < *g->mods[m].count; i++) n += g->mods[m].fns[i] == f;
    return n > 1;
}

static const char *hook_add(uint64_t addr, GameHookFn fn, GuestFn *original) {  // (g_lock) NULL: done
    int last = -1;
    for (int i = 0; i < g_nhooks; i++) {
        if (g_hooks[i].addr != addr) continue;
        if (g_hooks[i].fn == fn) { *original = g_hooks[i].original; return NULL; }
        last = i;
    }
    if (g_running) return "the game is already running";
    if (g_nhooks == MAX_HOOKS) return "too many hooks";
    Slot *slot;
    uint8_t *entry;
    if (last >= 0) {  // on top of the earlier one
        slot = g_hooks[last].slot, entry = g_hooks[last].entry;
        *original = g_hooks[last].fn;
        if (!set_head(slot, fn)) return "the system doesn't let its code be changed";
    } else {
        GuestFn f = dispatch_lookup(addr);
        if (!f) return "no game function starts there";
        if (shared_code(f)) return "another game function shares its code";
        const char *why = NULL;
        entry = (uint8_t *)(uintptr_t)f;
        slot = detour(entry, fn, &why);
        if (!slot) return why;
        *original = (GuestFn)(uintptr_t)slot->moved;
    }
    g_hooks[g_nhooks].addr = addr, g_hooks[g_nhooks].fn = fn, g_hooks[g_nhooks].original = *original;
    g_hooks[g_nhooks].slot = slot, g_hooks[g_nhooks].entry = entry;
    g_nhooks++;
    return NULL;
}

const char *game_hook_try(uint64_t addr, GameHookFn fn, GuestFn *original) {
    GuestFn none;
    if (!original) original = &none;
    pthread_mutex_lock(&g_lock);
    const char *why = fn ? hook_add(addr, fn, original) : "no hook function";
    pthread_mutex_unlock(&g_lock);
    if (why) *original = NULL;
    return why;
}
bool game_hook(uint64_t addr, GameHookFn fn, GuestFn *original, const char *name) {
    const char *why = game_hook_try(addr, fn, original);
    if (!why) return true;
    LOG("[hook] %s: can't hook the game function at %llx: %s\n", name ? name : "?", (unsigned long long)addr, why);
    return false;
}

uint64_t game_call(Cpu *c, uint64_t addr, const uint64_t *args, int n) {
    GameRegs r;
    game_regs_save(c, &r);
    for (int i = 0; i < n && i < 8; i++) c->x[i] = args[i];
    guest_call(c, addr);
    uint64_t x0 = c->x[0];
    game_regs_restore(c, &r);
    return x0;
}

uint64_t game_hook_pc(uint64_t pc) {  // (no lock: the crash handler calls it)
    for (int i = 0; i < g_nhooks; i++) {
        uint64_t s = (uint64_t)(uintptr_t)g_hooks[i].slot;
        if (pc < s || pc >= s + sizeof(Slot)) continue;
        uint64_t moved = s + offsetof(Slot, moved);
        return (uint64_t)(uintptr_t)g_hooks[i].entry + (pc > moved ? pc - moved : 0);
    }
    return pc;
}

#ifdef __APPLE__
extern const GameHookEntry __start_game_hooks[] __asm__("section$start$__DATA$__game_hooks");
extern const GameHookEntry __stop_game_hooks[] __asm__("section$end$__DATA$__game_hooks");
#elif defined(__linux__)
extern const GameHookEntry __start_game_hooks[] __attribute__((weak));  // (ELF: defined by the linker; weak: a build
extern const GameHookEntry __stop_game_hooks[] __attribute__((weak));   // without a GAME_HOOK has no such section)
#else
// PE/COFF: .ghk$a < .ghk$m (entries, hook.h) < .ghk$z (the linker sorts by the text after '$')
__attribute__((section(".ghk$a"), used)) static const GameHookEntry __start_game_hooks[1];
__attribute__((section(".ghk$z"), used)) static const GameHookEntry __stop_game_hooks[1];
#endif

// The library stays loaded and patched through an in-place reboot (gamelib_load runs once), so the hooks do too.
RT_ON_RESET(game_hooks_reset) { g_running = false; }  // (every guest thread has stopped: more may be added)

void game_hooks_boot(void) {
    static bool done;
    if (!done) {
        done = true;
        const char *e = getenv("CEUS_GAME_HOOKS");
        const GameLibTables *g = gamelib_tables();
        const GameHookEntry *start = __start_game_hooks, *stop = __stop_game_hooks;
        __asm__("" : "+r"(start), "+r"(stop));  // separate objects: keep the compiler from reasoning about them
        int n = 0, all = 0;
        if (g && strstr(g->id, BUILD_111) && !(e && !strcmp(e, "0")))
            for (const GameHookEntry *p = start; p < stop; p++)
                if (p->fn) all++, n += game_hook(p->addr, p->fn, p->original, p->name);
        if (all) LOG("[hook] %d of %d built-in game function hooks installed\n", n, all);
    }
    pthread_mutex_lock(&g_lock);
    g_running = true;
    pthread_mutex_unlock(&g_lock);
}
