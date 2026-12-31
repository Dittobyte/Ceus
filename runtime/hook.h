// Hooks on recompiled game functions, by guest address: every way the game reaches the function is caught (direct
// calls, tail calls, rt_dispatch), without generating or compiling the game code again. (hle_override in
// runtime/dispatch.c only sees indirect calls.) x86-64 Windows and Linux; elsewhere game_hook returns false.
//
//     GAME_HOOK(my_hook, MAIN_BASE + 0x1234560) {  // (built in, for version 1.1.1 only)
//         if (LD32(c->x[0] + 8) == 3) { c->x[0] = 0; return; }        // replaced: an ARM64 `return 0`
//         __attribute__((musttail)) return my_hook_original(c);       // or run the game's own
//     }
//
// How (runtime/hook.c): the first bytes of the function's machine code become a jump to the hook; the instructions
// they held run from a copy (`original`), which jumps back behind them. Nothing is patched while no hook is asked for.
//
// A hook takes the function's place, so it follows the ARM64 calling convention on c:
//  - In: arguments in x0..x7 / v0..v7 (then the stack at c->sp), x8 the address of a struct result, x30 the return
//    address. c->pc is only set for indirect calls. Don't read the caller's x19..x28: recompiled callers keep them in
//    C locals (tools/regpromote.py), the ones in c may be old.
//  - Out: the result in x0 / v0. x19..x29, sp and the low halves of v8..v15 as they came in; `original` sees to that
//    itself. x0..x18, x30, v0..v7, v16..v31 and the flags are free to change - but `original` needs its arguments:
//    a hook that calls the game before it uses game_call, or GameRegs around guest_call.
//  - End with a musttail call of `original` when nothing is left to do after it: the game loops through tail calls,
//    and a hook that stays on the host stack would add a frame every time around.
//  - Code after `original` may never run: a guest longjmp and a reboot drop the hook's frame. Hold no lock across it.
//  - A function that never returns must not return from its hook either.
//  - It runs on whichever guest threads call the function, several at once.
//
// Not caught: a call the C compiler inlined into another function of the same file. The game code is built at -O1,
// which doesn't inline (a source build with GENOPT=-O2 does).
#pragma once
#include "rt.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*GameHookFn)(Cpu *c);

// Hooks the game function at guest_addr. *original runs it without this hook, on the Cpu it is given. Several hooks on
// one address chain: the last added runs first, its original is the one before. The same fn on the same address
// again changes nothing (true, with the same original). Call it between dispatch_init and the start of the guest's
// threads (boot, runtime/main.c). Hooks stay for the life of the process, an in-place reboot included.
// false, with a line in the log and *original NULL, when it can't: no function starts there, its code can't be
// moved, the game is already running, or not on this system.
bool game_hook(uint64_t guest_addr, GameHookFn fn, GuestFn *original, const char *name);
// The same without the line in the log: NULL, or why it can't
const char *game_hook_try(uint64_t guest_addr, GameHookFn fn, GuestFn *original);

// The caller's registers, for a hook that uses guest_call. guest_call itself only sets pc and restores x30; the
// callee preserves what an ARM64 callee does (x19..x29, sp, the low halves of v8..v15) and may change all the rest.
typedef struct { uint64_t x[31], sp, pc, nzcv; __uint128_t v[32]; } GameRegs;
static inline void game_regs_save(const Cpu *c, GameRegs *r) {
    memcpy(r->x, c->x, sizeof r->x);
    memcpy(r->v, c->v, sizeof r->v);
    r->sp = c->sp, r->pc = c->pc, r->nzcv = c->nzcv;
}
static inline void game_regs_restore(Cpu *c, const GameRegs *r) {
    memcpy(c->x, r->x, sizeof r->x);
    memcpy(c->v, r->v, sizeof r->v);
    c->sp = r->sp, c->pc = r->pc, c->nzcv = r->nzcv;
}

// Calls the game function at addr from a hook with n (up to 8) integer / pointer arguments and returns its x0. Every
// register of c is afterwards as before, so `original` can still run with its own arguments. (Floats: GameRegs, set
// c->v[], guest_call.) Hooks on that function run too.
uint64_t game_call(Cpu *c, uint64_t addr, const uint64_t *args, int n);

// ---- built-in hooks
// GAME_HOOK(fn, guest_addr) { ... } registers `fn` on an address of Pokémon Legends: Arceus 1.1.1 and declares
// `fn_original`. Installed at the first boot when the game code is that build's (main build ID aee8f150dda1b5a8), else
// never run. CEUS_GAME_HOOKS=0: none, to bisect.
typedef struct { uint64_t addr; GameHookFn fn; GuestFn *original; const char *name; } GameHookEntry;
#ifdef __APPLE__
#define GAME_HOOK_SECTION "__DATA,__game_hooks"
#elif defined(__linux__)
#define GAME_HOOK_SECTION "game_hooks"
#else
#define GAME_HOOK_SECTION ".ghk$m"  // between the .ghk$a / .ghk$z markers in runtime/hook.c
#endif
#define GAME_HOOK(fn_, guest_addr)                                                          \
    static void fn_(Cpu *c);                                                                \
    static GuestFn fn_##_original;                                                          \
    __attribute__((used, section(GAME_HOOK_SECTION))) static const GameHookEntry            \
        game_hook_entry_##fn_ = {guest_addr, fn_, &fn_##_original, #fn_};                   \
    static void fn_(Cpu *c)

// ---- for the runtime
void game_hooks_boot(void);          // main.c: installs the built-in hooks (once), then no more until a reboot
uint64_t game_hook_pc(uint64_t pc);  // a host pc in a hook's moved code -> its place in the function (crash reports)

#ifdef __cplusplus
}
#endif
