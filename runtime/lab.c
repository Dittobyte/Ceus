// The lab (runtime/lab.h, docs/testing/lab.md): the game's code without a window, picture, sound or main loop, so a
// test can call the game's own functions many times a second.
//
// Start: everything goes the way it always does (loader, SDK start, static constructors, nnMain) up to the call of the
// game's main loop. There a hook takes over and runs console commands on that thread, for ever.
//
// A called function may be wrong for the state it finds: it follows a null pointer, stops with a FATAL, or waits for a
// thread that isn't there. lab_protect turns each into an error for that call:
//  - a fault: a vectored handler ahead of the runtime's own sends the thread to lab_land, which jumps back. Outside
//    the lab a touch of any address in the guest window makes a zero page there; inside a protected call only memory
//    the game has mapped counts, so a wild pointer is an error and not a silent zero.
//  - a FATAL (abort, brk, an unknown call target): lab_fatal, from rt_fatal_msg.
//  - no end in sight: a watch thread stops the thread and sends it to lab_land when it is in game code, and gives up
//    its wait when it is in the kernel. In host code that never comes back it ends the process (exit code 70).
//
// The dropped call may have left guest memory half changed, so it is put back to its last kept state: at lab_keep all
// guest pages are write protected, the first write to each saves the page, and putting back copies only those. The HLE
// heap is left out: host code owns it. What host code keeps for the game (open files, kernel objects) isn't put back.
#include "lab.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gamelib.h"
#include "hle.h"
#include "hook.h"
#include "kernel.h"
#include "lab_internal.h"
#include "platform.h"

int g_lab;
int kernel_live_threads(void);  // runtime/kernel.c
bool kernel_lab_quiet(uint64_t *mark);
static const char *const level_names[] = {"off", "code", "frozen", "full"};

#ifndef _WIN32
// (the memory part needs the Windows calls; nothing else stands in the way of a Linux version)
bool lab_option(const char *arg) { (void)arg; return false; }
void lab_boot(void) {}
int lab_main(void) { return 2; }
unsigned lab_keep(void) { return 0; }
unsigned lab_generation(void) { return 0; }
bool lab_protect(ConsoleFn fn, ConsoleCall *call, char *json, size_t cap) { return fn(call, json, cap); }
#else
#include <windows.h>
#include <malloc.h>
#include <psapi.h>

static uint64_t t_start, t_ready;
uint64_t lab_ready_ns(void) { return t_ready; }

// ------------------------------------------------------------------ guest pages
// One byte for each 4 KB page of the guest window (64 GB: 16 MB of zero pages, of which only the touched ones cost).
enum { P_MAPPED = 1,   // in a region of the game's (or the runtime's) making
       P_HERE = 2,     // committed
       P_CLEAN = 4,    // write protected: as it was kept
       P_NEW = 8,      // committed since the last keep: goes away when memory is put back
       P_FILE = 16 };  // of a frozen world's file: shared with other labs until it is written
#define PAGE 4096ull
#define NPAGES ((GUEST_HI - GUEST_LO) / PAGE)
static uint8_t page_state[NPAGES];
static uint64_t page_hi;  // (above the last page in use, for the walks)
static SRWLOCK page_lock = SRWLOCK_INIT;

typedef struct { uint32_t page; uint32_t copy; } Changed;  // copy: its place in the store + 1, 0 for a new page
static Changed *changed;
static uint32_t nchanged, cap_changed;
static uint8_t **store;  // blocks of 256 pages
static uint32_t nstore, ncopies;
static bool keeping;
static unsigned generation, npages_here;

static bool in_window(uint64_t a) { return a >= GUEST_LO && a < GUEST_HI; }
static uint64_t page_addr(uint64_t p) { return GUEST_LO + p * PAGE; }
static bool host_owned(uint64_t a) { return a >= HLE_HEAP && a < HLE_HEAP + HLE_HEAP_SIZE + HLE_HEAP_MODS; }

static uint8_t *copy_at(uint32_t i) { return store[i / 256] + (i % 256) * PAGE; }

// (page_lock held; VirtualAlloc and not malloc: this runs inside the fault handler, maybe in the middle of a malloc)
static void changed_add(uint32_t page, bool with_copy) {
    if (nchanged == cap_changed) {
        uint32_t cap = cap_changed ? cap_changed * 2 : 1 << 15;
        Changed *n = VirtualAlloc(NULL, cap * sizeof *n, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (!n) { fprintf(stderr, "[lab] out of memory\n"); TerminateProcess(GetCurrentProcess(), 71); }
        if (nchanged) memcpy(n, changed, nchanged * sizeof *n);
        if (changed) VirtualFree(changed, 0, MEM_RELEASE);
        changed = n, cap_changed = cap;
    }
    uint32_t c = 0;
    if (with_copy) {
        if (!store) store = VirtualAlloc(NULL, NPAGES / 256 * sizeof *store, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (ncopies == nstore * 256) {
            uint8_t *b = store ? VirtualAlloc(NULL, 256 * PAGE, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE) : NULL;
            if (!b) { fprintf(stderr, "[lab] out of memory\n"); TerminateProcess(GetCurrentProcess(), 71); }
            store[nstore++] = b;
        }
        memcpy(copy_at(ncopies), (void *)(uintptr_t)page_addr(page), PAGE);
        c = ++ncopies;
    }
    changed[nchanged++] = (Changed){page, c};
}

// (page_lock held) a kept page is about to change
static bool page_open(uint64_t p) {
    DWORD old;
    changed_add((uint32_t)p, true);
    if (!VirtualProtect((void *)(uintptr_t)page_addr(p), PAGE, page_state[p] & P_FILE ? PAGE_WRITECOPY : PAGE_READWRITE, &old)) return false;
    page_state[p] &= ~P_CLEAN;
    return true;
}

// (page_lock held) commits the pages [p, e) that aren't yet
static bool pages_commit(uint64_t p, uint64_t e) {
    while (p < e) {
        if (page_state[p] & P_HERE) {
            if ((page_state[p] & P_CLEAN) && !page_open(p)) return false;
            p++;
            continue;
        }
        uint64_t q = p;
        while (q < e && !(page_state[q] & P_HERE)) q++;
        if (!VirtualAlloc((void *)(uintptr_t)page_addr(p), (q - p) * PAGE, MEM_COMMIT, PAGE_READWRITE)) return false;
        npages_here += (unsigned)(q - p);
        for (; p < q; p++) {
            page_state[p] |= P_HERE;
            if (keeping && !host_owned(page_addr(p))) page_state[p] |= P_NEW, changed_add((uint32_t)p, false);
        }
        if (q > page_hi) page_hi = q;
    }
    return true;
}

static bool lab_commit(uint64_t addr, uint64_t size) {  // (plat_commit: the loader, the HLE heap, before a file read)
    if (!in_window(addr)) return false;
    AcquireSRWLockExclusive(&page_lock);
    uint64_t p = (addr - GUEST_LO) / PAGE, e = (addr + size - GUEST_LO + PAGE - 1) / PAGE;
    bool ok = pages_commit(p, e);
    for (uint64_t i = p; ok && i < e; i++) page_state[i] |= P_MAPPED;
    ReleaseSRWLockExclusive(&page_lock);
    return ok;
}

// The kernel's regions: only noted. The game maps a 2.6 GB heap and touches a small part of it.
static void lab_region(uint64_t addr, uint64_t size, bool mapped) {
    if (!in_window(addr)) return;
    AcquireSRWLockExclusive(&page_lock);
    uint64_t p = (addr - GUEST_LO) / PAGE, e = (addr + size - GUEST_LO + PAGE - 1) / PAGE;
    if (e > NPAGES) e = NPAGES;
    for (; p < e; p++) page_state[p] = mapped ? page_state[p] | P_MAPPED : page_state[p] & ~P_MAPPED;
    ReleaseSRWLockExclusive(&page_lock);
}

static bool read_only(uint64_t a) {  // a module's code or constants (everything else in the window can be written)
    for (int i = 0; i < g_nmodules; i++) {
        const Module *m = &g_modules[i];
        if (a >= m->base && a < m->base + m->data_off) return true;
    }
    return false;
}

// A fault at `a`: true if the access can be tried again
static bool page_fault(uint64_t a, bool write, bool strict) {
    uint64_t p = (a - GUEST_LO) / PAGE;
    bool ok;
    if (strict && write && read_only(a)) return false;  // (all of it is there and write protected once memory is kept)
    AcquireSRWLockExclusive(&page_lock);
    uint8_t s = page_state[p];
    if (s & P_CLEAN) ok = page_open(p);
    else if (s & P_HERE) {  // another thread was faster, or a page protected on purpose
        MEMORY_BASIC_INFORMATION mi;
        ok = VirtualQuery((void *)(uintptr_t)a, &mi, sizeof mi) && mi.State == MEM_COMMIT && (mi.Protect == PAGE_READWRITE || mi.Protect == PAGE_WRITECOPY);
    } else if (strict && !(s & P_MAPPED)) ok = false;
    else {  // the rest of the 64 KB around it that is alike comes along
        uint64_t lo = p & ~15ull, hi = lo + 16, b = p, e = p + 1;
        while (b > lo && page_state[b - 1] == s) b--;
        while (e < hi && page_state[e] == s) e++;
        ok = pages_commit(b, e);
    }
    ReleaseSRWLockExclusive(&page_lock);
    return ok;
}

void lab_pages_clear(void) { memset(page_state, 0, page_hi); page_hi = 0; npages_here = 0; }

void lab_pages_from_file(uint64_t addr, uint64_t size) {
    uint64_t p = (addr - GUEST_LO) / PAGE, e = p + size / PAGE;
    DWORD old;
    for (; p < e; p++) {
        page_state[p] = P_HERE | P_FILE;
        if (host_owned(page_addr(p))) VirtualProtect((void *)(uintptr_t)page_addr(p), PAGE, PAGE_WRITECOPY, &old);
        else page_state[p] |= P_CLEAN;
    }
    page_hi = e;
    keeping = true;
}

static void copies_drop(void) {
    nchanged = ncopies = 0;
    while (nstore > 64) VirtualFree(store[--nstore], 0, MEM_RELEASE);  // (16 MB stay for the next calls)
}

static const char *broken;  // why this process can't go on
static uint64_t kept_threads;

// The game's other threads (file reading, jobs) finish what they were given and wait again. Their stacks are guest
// memory: it can only be kept or put back while they do.
static bool settle(uint64_t *mark) {
    uint64_t last = 0, t0 = plat_now_ns();
    for (int same = 0; plat_now_ns() - t0 < 2000000000ull;) {
        bool quiet = kernel_lab_quiet(mark);
        same = quiet && *mark == last ? same + 1 : 0;
        last = *mark;
        if (same >= 2) return true;
        SwitchToThread();
        if (!quiet) Sleep(1);
    }
    return false;
}

unsigned lab_keep(void) {
    if (g_lab != LAB_CODE && g_lab != LAB_FROZEN) return 0;
    if (!settle(&kept_threads)) broken = "a game thread doesn't come to rest";
    AcquireSRWLockExclusive(&page_lock);
    unsigned n = nchanged;
    DWORD old;
    if (keeping) {
        for (uint32_t i = 0; i < nchanged; i++) {
            uint32_t p = changed[i].page;
            if (!(page_state[p] & P_HERE)) continue;
            VirtualProtect((void *)(uintptr_t)page_addr(p), PAGE, PAGE_READONLY, &old);
            page_state[p] = (page_state[p] | P_CLEAN) & ~P_NEW;
        }
    } else {
        for (uint64_t p = 0, q; p < page_hi; p = q) {
            q = p + 1;
            if (!(page_state[p] & P_HERE) || host_owned(page_addr(p))) continue;
            while (q < page_hi && (page_state[q] & P_HERE) && !host_owned(page_addr(q))) q++;
            VirtualProtect((void *)(uintptr_t)page_addr(p), (q - p) * PAGE, PAGE_READONLY, &old);
            for (uint64_t i = p; i < q; i++) page_state[i] |= P_CLEAN;
        }
        keeping = true;
    }
    copies_drop();
    ReleaseSRWLockExclusive(&page_lock);
    return n;
}

unsigned lab_generation(void) { return generation; }

// The game clears its heaps when it makes them: over 100 MB of zeros nothing has used yet. They go back to the system,
// 64 KB at a time; the next touch brings a zero page, as for any page of the game's that isn't there yet.
static void zeros_drop(void) {
    static const uint64_t zero[PAGE / 8];
    uint64_t mark;
    if (!settle(&mark)) return;
    AcquireSRWLockExclusive(&page_lock);
    for (uint64_t p = (0x7240000000ull - GUEST_LO) / PAGE; p + 16 <= page_hi; p += 16) {  // (above the stacks: the heaps)
        int i = 0;
        while (i < 16 && (page_state[p + i] & (P_HERE | P_MAPPED | P_FILE)) == (P_HERE | P_MAPPED) &&
               !memcmp((void *)(uintptr_t)page_addr(p + i), zero, PAGE)) i++;
        if (i < 16 || !VirtualFree((void *)(uintptr_t)page_addr(p), 16 * PAGE, MEM_DECOMMIT)) continue;
        for (i = 0; i < 16; i++) page_state[p + i] &= P_MAPPED;
        npages_here -= 16;
    }
    ReleaseSRWLockExclusive(&page_lock);
}

static unsigned put_back(void) {
    uint64_t mark;
    if (!settle(&mark)) broken = "a game thread doesn't come to rest";
    else if (mark != kept_threads) broken = "the dropped work started a thread, mapped memory or moved a waiting thread";
    AcquireSRWLockExclusive(&page_lock);
    unsigned n = nchanged;
    DWORD old;
    for (uint32_t i = 0; i < nchanged; i++) {
        uint32_t p = changed[i].page;
        void *a = (void *)(uintptr_t)page_addr(p);
        if (changed[i].copy) {
            memcpy(a, copy_at(changed[i].copy - 1), PAGE);
            VirtualProtect(a, PAGE, PAGE_READONLY, &old);
            page_state[p] |= P_CLEAN;
        } else {
            VirtualFree(a, PAGE, MEM_DECOMMIT);
            page_state[p] &= ~(P_HERE | P_NEW);
            npages_here--;
        }
    }
    copies_drop();
    generation++;
    ReleaseSRWLockExclusive(&page_lock);
    return n;
}

// ------------------------------------------------------------------ a protected call
// setjmp and longjmp without what Windows' do on top: they unwind the frames in between, which can't work here (the
// thread may have been stopped at any instruction of the game code). __builtin_setjmp isn't usable either: clang (22)
// brings the frame pointer back wrong on Win64 when a function has saved vector registers.
int lab_mark(uint64_t *jump) __attribute__((returns_twice));  // 0, and 1 again after lab_jump
void lab_jump(uint64_t *jump) __attribute__((noreturn));
#define VECTORS(op) op("6", "0x60") op("7", "0x70") op("8", "0x80") op("9", "0x90") op("10", "0xa0") op("11", "0xb0") \
                    op("12", "0xc0") op("13", "0xd0") op("14", "0xe0") op("15", "0xf0")
#define VECTOR_SAVE(n, at) "movups %xmm" n ", " at "(%rcx)\n"
#define VECTOR_LOAD(n, at) "movups " at "(%rcx), %xmm" n "\n"
__asm__(".text\n.globl lab_mark\n.p2align 4\nlab_mark:\n"
        "movq (%rsp), %rax\nmovq %rax, (%rcx)\nleaq 8(%rsp), %rax\nmovq %rax, 8(%rcx)\n"
        "movq %rbp, 16(%rcx)\nmovq %rbx, 24(%rcx)\nmovq %rsi, 32(%rcx)\nmovq %rdi, 40(%rcx)\n"
        "movq %r12, 48(%rcx)\nmovq %r13, 56(%rcx)\nmovq %r14, 64(%rcx)\nmovq %r15, 72(%rcx)\n"
        "stmxcsr 80(%rcx)\n" VECTORS(VECTOR_SAVE) "xorl %eax, %eax\nret\n"
        ".globl lab_jump\n.p2align 4\nlab_jump:\n" VECTORS(VECTOR_LOAD) "ldmxcsr 80(%rcx)\n"
        "movq 72(%rcx), %r15\nmovq 64(%rcx), %r14\nmovq 56(%rcx), %r13\nmovq 48(%rcx), %r12\n"
        "movq 40(%rcx), %rdi\nmovq 32(%rcx), %rsi\nmovq 24(%rcx), %rbx\nmovq 16(%rcx), %rbp\n"
        "movq 8(%rcx), %rsp\ncld\nmovl $1, %eax\njmpq *(%rcx)\n");

enum { END_FAULT = 1, END_FATAL, END_TIME };
static struct {
    volatile LONG64 serial;      // odd while a protected call runs
    volatile uint64_t deadline;  // plat_now_ns
    volatile LONG abandon;       // the watch thread asks the thread to leave at its next safe point
    volatile LONG64 ended_in;    // the serial the watch thread already ended
    DWORD tid;
    HANDLE thread;
    KThread *kt;
    uint64_t rsp;                // inside lab_protect: a safe place on the stack for the landing
    uint64_t jump[32];           // lab_mark
    int end;                     // why it ended early: END_*
    DWORD code;
    uint64_t kind, addr, pc;     // END_FAULT, END_TIME (pc)
    char line[400];              // END_FATAL
} g_call;
static uint64_t limit_ms = 5000, ncalls, nfailed;
static uint64_t code_lo, code_hi;  // the game code library

static bool protecting(void) { return (g_call.serial & 1) && GetCurrentThreadId() == g_call.tid; }

__attribute__((noreturn, noinline)) static void lab_land(void) { lab_jump(g_call.jump); }

static void land_with(CONTEXT *ctx) {
    ctx->Rip = (DWORD64)(uintptr_t)lab_land;
    ctx->Rsp = (g_call.rsp & ~15ull) - 1024 - 8;  // (as after a call; everything below lab_protect's frame is dropped)
}

static bool in_ntdll(uint64_t pc) {  // (the heap's code: its lock may be held)
    HMODULE m;
    return GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                              (LPCSTR)(uintptr_t)pc, &m) && m == GetModuleHandleA("ntdll.dll");
}

// (after a stack overflow only the guaranteed 64 KB are left here: no text is made, lab_protect does that)
static LONG CALLBACK lab_handler(EXCEPTION_POINTERS *ep) {
    EXCEPTION_RECORD *er = ep->ExceptionRecord;
    DWORD code = er->ExceptionCode;
    bool av = code == EXCEPTION_ACCESS_VIOLATION && er->NumberParameters >= 2;
    uint64_t fa = av ? er->ExceptionInformation[1] : 0;
    if (av && in_window(fa) && er->ExceptionInformation[0] != EXCEPTION_EXECUTE_FAULT &&
        page_fault(fa, er->ExceptionInformation[0] == 1, protecting())) return EXCEPTION_CONTINUE_EXECUTION;
    if (!av && code != EXCEPTION_STACK_OVERFLOW && code != EXCEPTION_ILLEGAL_INSTRUCTION &&
        code != EXCEPTION_PRIV_INSTRUCTION && code != EXCEPTION_INT_DIVIDE_BY_ZERO &&
        code != EXCEPTION_DATATYPE_MISALIGNMENT && code != EXCEPTION_IN_PAGE_ERROR) return EXCEPTION_CONTINUE_SEARCH;
    if (!protecting()) return EXCEPTION_CONTINUE_SEARCH;
    g_call.end = END_FAULT, g_call.code = code, g_call.addr = fa, g_call.pc = ep->ContextRecord->Rip;
    g_call.kind = av ? er->ExceptionInformation[0] : 0;
    if (in_ntdll(g_call.pc)) broken = "a crash inside the system's heap code";
    land_with(ep->ContextRecord);
    return EXCEPTION_CONTINUE_EXECUTION;
}

static void lab_fatal(const char *line) {
    if (!protecting()) return;
    g_call.end = END_FATAL;
    snprintf(g_call.line, sizeof g_call.line, "%s", line);
    lab_land();
}

static bool lab_abandoned(void) { return g_call.abandon && protecting(); }
static void lab_unwind(void) {
    if (!lab_abandoned()) return;
    g_call.end = END_TIME, g_call.pc = 0;
    lab_land();
}

static DWORD WINAPI watch(void *unused) {
    (void)unused;
    for (;;) {
        Sleep(10);
        LONG64 s = g_call.serial;
        uint64_t now = plat_now_ns();
        if (!(s & 1) || now < g_call.deadline || g_call.ended_in == s) continue;
        // in game code: it holds no host lock, so it can be sent home from any instruction
        if (SuspendThread(g_call.thread) != (DWORD)-1) {
            CONTEXT ctx = {.ContextFlags = CONTEXT_FULL};
            if (g_call.serial == s && GetThreadContext(g_call.thread, &ctx) && ctx.Rip >= code_lo && ctx.Rip < code_hi) {
                g_call.end = END_TIME, g_call.pc = ctx.Rip;
                land_with(&ctx);
                if (SetThreadContext(g_call.thread, &ctx)) g_call.ended_in = s;
            }
            ResumeThread(g_call.thread);
        }
        if (g_call.ended_in == s || g_call.serial != s) continue;
        // in host code: a kernel wait gives up and the thread leaves at its next safe point
        if (!g_call.abandon) {
            g_call.abandon = 1;
            if (!pthread_mutex_trylock(&g_klock)) {
                pthread_cond_signal(&g_call.kt->cond);
                pthread_mutex_unlock(&g_klock);
            } else g_call.abandon = 0;  // (busy: next time around)
        }
        if (now > g_call.deadline + 5000000000ull) {
            fprintf(stderr, "[lab] a call hangs in host code and can't be ended: the lab stops (exit code 70)\n");
            fflush(stderr);
            TerminateProcess(GetCurrentProcess(), 70);
        }
    }
}

static void where(char *out, size_t n, uint64_t pc) {
    extern const char *rt_host_fn_name(uint64_t pc, uint64_t *offset);
    uint64_t off = 0;
    pc = game_hook_pc(pc);
    const char *s = pc >= code_lo && pc < code_hi ? rt_host_fn_name(pc, &off) : NULL;
    if (s) { snprintf(out, n, "game function %s", s); return; }
    char mod[MAX_PATH] = "unknown code";
    plat_module_name(pc, mod, sizeof mod);
    const char *base = strrchr(mod, '\\');
    s = plat_symbol(pc, &off);
    snprintf(out, n, "%s%s%s", base ? base + 1 : mod, s ? " " : "", s ? s : "");
}

static void explain(char *out, size_t cap) {
    char at[200], what[260];
    where(at, sizeof at, g_call.pc);
    if (g_call.end == END_FATAL) {
        size_t n = strcspn(g_call.line, "\n");
        snprintf(out, cap, "The game stopped: %.*s", (int)n, g_call.line);
    } else if (g_call.end == END_TIME) {
        if (g_call.pc) snprintf(what, sizeof what, "in %s", at);
        else snprintf(what, sizeof what, "waiting for something that never comes");
        snprintf(out, cap, "Took too long: stopped after %llu ms, %s", (unsigned long long)limit_ms, what);
    } else if (g_call.code == EXCEPTION_STACK_OVERFLOW) snprintf(out, cap, "Crash: endless recursion in %s", at);
    else if (g_call.code == EXCEPTION_ACCESS_VIOLATION)
        snprintf(out, cap, "Crash: %s address 0x%llx in %s", g_call.kind == 1 ? "writing" : g_call.kind == 8 ? "running" : "reading",
                 (unsigned long long)g_call.addr, at);
    else snprintf(out, cap, "Crash: exception %08lx in %s", g_call.code, at);
}

bool lab_protect(ConsoleFn fn, ConsoleCall *call, char *json, size_t cap) {
    if ((g_lab != LAB_CODE && g_lab != LAB_FROZEN) || !call->cpu || protecting()) return fn(call, json, cap);
    if (broken) { snprintf(json, cap, "This lab can't go on (%s). Start a new one", broken); return false; }
    // (static: a register the jump doesn't bring back must not hold any of this)
    static ConsoleCall *s_call; static char *s_json; static size_t s_cap; static GameRegs regs;
    static uint64_t tpidr;
    s_call = call, s_json = json, s_cap = cap;
    game_regs_save(call->cpu, &regs);
    tpidr = call->cpu->tpidr;
    __asm__ volatile("mov %%rsp, %0" : "=r"(g_call.rsp));
    g_call.end = 0, g_call.abandon = 0;
    ncalls++;
    if (!lab_mark(g_call.jump)) {
        g_call.deadline = plat_now_ns() + limit_ms * 1000000;
        __atomic_fetch_add(&g_call.serial, 1, __ATOMIC_SEQ_CST);
        bool ok = fn(s_call, s_json, s_cap);
        __atomic_fetch_add(&g_call.serial, 1, __ATOMIC_SEQ_CST);
        g_call.abandon = 0;
        return ok;
    }
    __atomic_fetch_add(&g_call.serial, 1, __ATOMIC_SEQ_CST);
    g_call.abandon = 0;
    if (g_call.end == END_FAULT && g_call.code == EXCEPTION_STACK_OVERFLOW) _resetstkoflw();
    nfailed++;
    Cpu *c = s_call->cpu;
    game_regs_restore(c, &regs);
    c->tpidr = tpidr;
    c->excl_addr = ~0ull;
    if (pthread_mutex_trylock(&g_klock)) {
        Sleep(50);  // (another thread may just have it)
        if (pthread_mutex_trylock(&g_klock)) broken = "a crash inside the kernel";
        else pthread_mutex_unlock(&g_klock);
    } else pthread_mutex_unlock(&g_klock);
    explain(s_json, s_cap);
    fprintf(stderr, "[lab] %s: %s\n", s_call->argc ? s_call->argv[0] : "?", s_json);
    put_back();
    return false;
}

// ------------------------------------------------------------------ commands
static bool fail(char *out, size_t cap, const char *why) {
    snprintf(out, cap, "%s", why);
    return false;
}

static bool cmd_info(ConsoleCall *c, char *out, size_t cap) {
    (void)c;
    PROCESS_MEMORY_COUNTERS_EX pc = {.cb = sizeof pc};
    K32GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&pc, sizeof pc);
    char why[200] = "null", more[600] = "";
    if (g_lab == LAB_FULL) lab_full_info(more, sizeof more);
    if (broken) console_quote(why, sizeof why, broken);
    snprintf(out, cap, "{\"level\":\"%s\",\"ready\":%s,\"start_ms\":%llu,\"private_mb\":%llu,\"resident_mb\":%llu,\"guest_mb\":%u,"
             "\"changed_pages\":%u,\"generation\":%u,\"calls\":%llu,\"failed\":%llu,\"limit_ms\":%llu,\"threads\":%d,\"broken\":%s%s}",
             level_names[g_lab], t_ready ? "true" : "false", (unsigned long long)(((t_ready ? t_ready : plat_now_ns()) - t_start) / 1000000), (unsigned long long)(pc.PrivateUsage >> 20),
             (unsigned long long)(pc.WorkingSetSize >> 20), npages_here / 256, nchanged, generation,
             (unsigned long long)ncalls, (unsigned long long)nfailed, (unsigned long long)limit_ms, kernel_live_threads(), why, more);
    return true;
}

static bool cmd_reset(ConsoleCall *c, char *out, size_t cap) {
    if (c->argc != 1) return fail(out, cap, "Use lab.reset");
    if (broken) { snprintf(out, cap, "This lab can't go on (%s). Start a new one", broken); return false; }
    uint64_t t0 = plat_now_ns();
    unsigned n = put_back();
    snprintf(out, cap, "{\"pages\":%u,\"us\":%llu}", n, (unsigned long long)((plat_now_ns() - t0) / 1000));
    return true;
}

static bool cmd_keep(ConsoleCall *c, char *out, size_t cap) {
    if (c->argc != 1) return fail(out, cap, "Use lab.keep");
    uint64_t t0 = plat_now_ns();
    unsigned n = lab_keep();
    snprintf(out, cap, "{\"pages\":%u,\"us\":%llu}", n, (unsigned long long)((plat_now_ns() - t0) / 1000));
    return true;
}

static bool cmd_limit(ConsoleCall *c, char *out, size_t cap) {
    char *end = "x";
    unsigned long long v = c->argc == 2 ? strtoull(c->argv[1], &end, 10) : 0;
    if (*end || v < 10 || v > 600000) return fail(out, cap, "Use lab.limit MS, 10 to 600000");
    limit_ms = v;
    snprintf(out, cap, "%llu", v);
    return true;
}

// Any function of the game: numbers, floats and buffers in, x0, s0 and the buffers out
typedef struct { uint64_t fn, x[8]; float s[8]; int nx, ns, nbuf; struct { uint8_t *p; size_t n; } buf[8]; } Direct;
static __attribute__((aligned(64))) uint8_t scratch[8][2048];

static const char *direct_parse(ConsoleCall *c, int i, Direct *d) {
    memset(d, 0, sizeof *d);
    char *end;
    if (i >= c->argc) return "Give the function's offset in main (hex)";
    if (!strncmp(c->argv[i], "sym:", 4)) d->fn = loader_find_symbol(c->argv[i] + 4);
    else {
        d->fn = strtoull(c->argv[i], &end, 16);
        if (*end) return "The function is a hex offset in main, or sym:NAME";
        d->fn += MAIN_BASE;
    }
    if (!d->fn || !dispatch_lookup(d->fn)) return "No game function starts there";
    for (i++; i < c->argc; i++) {
        const char *a = c->argv[i];
        if (!strncmp(a, "f:", 2)) {
            if (d->ns == 8) return "Too many floats";
            d->s[d->ns++] = strtof(a + 2, &end);
            if (*end || !a[2]) return "Bad float";
            continue;
        }
        if (d->nx == 8) return "At most 8 numbers and buffers";
        if (!strncmp(a, "b:", 2) || !strncmp(a, "z:", 2)) {
            uint8_t *p = scratch[d->nbuf];
            size_t n = 0;
            memset(p, 0, sizeof scratch[0]);
            if (*a == 'z') {
                n = strtoul(a + 2, &end, 0);
                if (*end || !n || n > sizeof scratch[0]) return "Use z:SIZE, 1 to 2048";
            } else for (a += 2; *a; a += 2, n++) {
                unsigned v;
                if (n == sizeof scratch[0] || !a[1] || strspn(a, "0123456789abcdefABCDEF") < 2 || sscanf(a, "%2x", &v) != 1)
                    return "Use b:HEXBYTES";
                p[n] = (uint8_t)v;
            }
            d->buf[d->nbuf].p = p, d->buf[d->nbuf++].n = n;
            d->x[d->nx++] = (uint64_t)(uintptr_t)p;
            continue;
        }
        d->x[d->nx++] = *a == '-' ? (uint64_t)strtoll(a, &end, 0) : strtoull(a, &end, 0);
        if (*end) return "Bad number (decimal, 0x hex, f:FLOAT, b:HEXBYTES or z:SIZE)";
    }
    return NULL;
}

static float direct_call(Cpu *c, const Direct *d, uint64_t *x0) {
    GameRegs r;
    game_regs_save(c, &r);
    for (int i = 0; i < 8; i++) c->x[i] = d->x[i];
    for (int i = 0; i < d->ns; i++) { c->v[i] = 0; memcpy(&c->v[i], &d->s[i], 4); }
    guest_call(c, d->fn);
    *x0 = c->x[0];
    float s0;
    memcpy(&s0, &c->v[0], 4);
    game_regs_restore(c, &r);
    return s0;
}

static bool cmd_call(ConsoleCall *c, char *out, size_t cap) {
    Direct d;
    const char *why = direct_parse(c, 1, &d);
    if (why) return fail(out, cap, why);
    uint64_t x0;
    float s0 = direct_call(c->cpu, &d, &x0);
    size_t n = snprintf(out, cap, "{\"x0\":\"0x%llx\",\"w0\":%d,", (unsigned long long)x0, (int32_t)x0);
    if (s0 - s0 == 0) n += snprintf(out + n, cap - n, "\"s0\":%.9g,\"buffers\":[", s0);
    else n += snprintf(out + n, cap - n, "\"s0\":null,\"buffers\":[");
    for (int i = 0; i < d.nbuf; i++) {
        n += snprintf(out + n, cap - n, "%s\"", i ? "," : "");
        for (size_t k = 0; k < d.buf[i].n; k++) n += snprintf(out + n, cap - n, "%02x", d.buf[i].p[k]);
        n += snprintf(out + n, cap - n, "\"");
    }
    snprintf(out + n, cap - n, "]}");
    return true;
}

static bool cmd_bench(ConsoleCall *c, char *out, size_t cap) {
    char *end = "x";
    unsigned long count = c->argc > 2 ? strtoul(c->argv[1], &end, 10) : 0;
    if (*end || !count || count > 100000000) return fail(out, cap, "Use lab.bench COUNT FUNCTION [ARGUMENTS]");
    Direct d;
    const char *why = direct_parse(c, 2, &d);
    if (why) return fail(out, cap, why);
    uint64_t x0 = 0, first = 0, t0 = plat_now_ns(), other = 0;
    for (unsigned long i = 0; i < count; i++) {
        direct_call(c->cpu, &d, &x0);
        if (!i) first = x0;
        else if (x0 != first) other++;
    }
    uint64_t ns = plat_now_ns() - t0;
    snprintf(out, cap, "{\"calls\":%lu,\"ms\":%.3f,\"per_second\":%.0f,\"x0\":\"0x%llx\",\"different\":%llu}", count, ns / 1e6,
             count * 1e9 / (ns ? ns : 1), (unsigned long long)first, (unsigned long long)other);
    return true;
}

// ------------------------------------------------------------------ start
bool lab_option(const char *arg) {
    static const LabHooks hooks = {lab_commit, lab_region, lab_abandoned, lab_unwind, lab_fatal};
    if (!strcmp(arg, "--lab=code")) g_lab = LAB_CODE;
    else if (!strncmp(arg, "--lab=frozen:", 13)) {
        const char *why = lab_frozen_open(arg + 13);
        if (why) { fprintf(stderr, "[lab] frozen world: %s\n", why); exit(3); }
        g_lab = LAB_FROZEN;
    } else if (!strcmp(arg, "--lab")) {
        g_lab = LAB_FULL;
        t_start = t_ready = plat_now_ns();
        lab_full_option();
        return true;
    } else return false;
    g_platform_lab = g_kernel_lab = g_fatal_lab = &hooks;
    t_start = plat_now_ns();
    return true;
}

static GuestFn main_loop_original;

// The part of the game's app_init (0x277c530, the first thing its main loop does) that needs neither a picture nor
// sound: the same functions with the same arguments in the same order. What is left out: the renderer (277d798), physics
// and effects (277da58, 277dcf4: they start with shaders), sound (277e5b0), fonts (fb4e8c), the game manager and all
// after it. The heaps are the game's, from its table.
static uint64_t code_step;
static uint64_t step(Cpu *c, uint64_t fn, uint64_t a, uint64_t b, uint64_t d) {
    code_step = fn;
    return game_call(c, MAIN_BASE + fn, (uint64_t[]){a, b, d}, 3);
}
static bool code_init(ConsoleCall *call, char *out, size_t cap) {
    Cpu *c = call->cpu;
    uint64_t heaps = LD64(MAIN_BASE + 0x42ab518);
    uint64_t common = LD64(heaps + 0x228), battle = LD64(heaps + 8), text = LD64(heaps + 0x308);
#define SINGLETON(at) LD64(MAIN_BASE + (at))
    step(c, 0x2780b50, LD64(heaps + 0xa8), 0, 0);
    step(c, 0x277d608, 0, 0, 0);                     // file manager and its threads, the RomFS
    step(c, 0x2cac138, LD64(heaps + 0xc8), 0, 0);
    step(c, 0x277d988, 0, 0, 0);                     // job scheduler
    step(c, 0x2bac328, 0, 0, 0);
    step(c, 0x277e4e8, common, 0, 0);                // app_config
    uint64_t *arg = hle_alloc(16);
    arg[0] = common;
    step(c, 0xc7d424, SINGLETON(0x42a6fd0), (uint64_t)(uintptr_t)arg, 0);  // and all its files
    step(c, 0x277efcc, common, 0, 0);
    arg[0] = 0;
    step(c, 0xc7e1e4, SINGLETON(0x42a9288), (uint64_t)(uintptr_t)arg, 0);
    step(c, 0x277f094, common, 0, 0);
    step(c, 0x277f104, text, 0, 0);
    step(c, 0x277f1cc, common, 0, 0);                // texts
    step(c, 0xfc4560, 0, 0, 0);                      // the language
    step(c, 0x277f294, battle, 0, 0);
    uint64_t pml = LD64(step(c, 0xc14a3c, 0, 0, 0));
    step(c, 0xc13200, pml, 0, 0);                    // moves, species, learnsets, evolutions
    step(c, 0xc143d8, pml, 0, 0);                    // items
    step(c, 0x277f304, common, 0, 0);
    step(c, 0xcb6ae4, SINGLETON(0x42ad1a0), 0, 0);
    step(c, 0x277f3cc, common, 0, 0);
    step(c, 0x277ff68, common, 0, 0);
    step(c, 0xfc87c4, SINGLETON(0x42ab548), common, 0);  // names of species, moves, items
    return snprintf(out, cap, "true") > 0;
}

static void code_level(Cpu *c) {
    char text[600];
    limit_ms = 30000;
    if (!lab_protect(code_init, &(ConsoleCall){c, 1, (const char *[]){"start"}, ""}, text, sizeof text) || broken) {
        fprintf(stderr, "[lab] the game's data can't be loaded: function %llx: %s\n", (unsigned long long)code_step, g_call.end ? text : broken);
        fflush(stderr);
        TerminateProcess(GetCurrentProcess(), 3);
    }
    limit_ms = 5000, ncalls = 0;
    zeros_drop();
    lab_keep();
}

void lab_serve(Cpu *c) {
    extern void fs_romfs_open(void);
    fs_romfs_open();
    HANDLE self;
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &self, 0, FALSE, DUPLICATE_SAME_ACCESS);
    g_call.tid = GetCurrentThreadId(), g_call.thread = self, g_call.kt = kernel_current_thread();
    MODULEINFO mi;
    HMODULE game = NULL;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       (LPCSTR)(uintptr_t)gamelib_tables()->mods[0].fns[0], &game);
    if (!game || !K32GetModuleInformation(GetCurrentProcess(), game, &mi, sizeof mi)) FATAL("[lab] no game code library\n");
    code_lo = (uint64_t)(uintptr_t)mi.lpBaseOfDll, code_hi = code_lo + mi.SizeOfImage;
    CloseHandle(CreateThread(NULL, 0, watch, NULL, 0, NULL));
    lab_keep();
    if (g_lab == LAB_CODE) code_level(c);
    unsigned pages = npages_here;
    t_ready = plat_now_ns();
    fprintf(stderr, "[lab] ready: level %s, %llu ms, %u MB of guest memory in use\n", level_names[g_lab],
            (unsigned long long)((t_ready - t_start) / 1000000), pages / 256);
    fflush(stderr);
    // Commands come in bursts: stay awake for a moment after each, then sleep a millisecond at a time
    uint64_t seen = 0, last = 0;
    for (;;) {
        console_tick(c);
        if (ncalls != seen) seen = ncalls, last = plat_now_ns();
        if (plat_now_ns() - last < 2000000) SwitchToThread();
        else Sleep(1);
    }
}

// In place of the game's main loop (app_run_main_loop), called by nnMain with everything before it done
static void lab_loop(Cpu *c) { lab_serve(c); }

#define CALL_ARGS "FUNCTION [NUMBER f:FLOAT b:HEXBYTES z:SIZE]"
#define CALL_HELP "Call a function of the game by its hex offset in main."
void lab_boot(void) {
    if (g_lab) console_register("lab.info", "", "Show the lab's level, start time, memory and calls.", CONSOLE_ANY_THREAD, cmd_info);
    if (!g_lab || g_lab == LAB_FULL) {
        const char *dev = getenv("CEUS_DEV");
        // (the whole game, with a save: a crash in a called function ends the run. These two can call anything and
        // write a file: the bridge alone doesn't open them)
        if (dev && !strcmp(dev, "1") && getenv("CEUS_BRIDGE_PORT")) {
            lab_freeze_register();
            console_register("lab.call", CALL_ARGS, CALL_HELP, CONSOLE_GAME_THREAD, cmd_call);
        }
        if (g_lab) lab_full_boot();
        return;
    }
    console_register("lab.call", CALL_ARGS, CALL_HELP, CONSOLE_GAME_THREAD, cmd_call);
    console_register("lab.bench", "COUNT FUNCTION [ARGUMENTS]", "Call a function many times and show the speed.",
                     CONSOLE_GAME_THREAD, cmd_bench);
    AddVectoredExceptionHandler(1, lab_handler);  // (ahead of the platform layer's, which would commit any page)
    _putenv_s("CEUS_UNIT_HEAP_SCALE", "1");       // the pools stay in guest memory (runtime/hle/heaps.c)
    if (g_lab == LAB_CODE && !game_hook(MAIN_BASE + 0x27812dc, lab_loop, &main_loop_original, "lab")) FATAL("[lab] can't take over the main loop\n");
    console_register("lab.reset", "", "Put the game's memory back to where it was kept.", CONSOLE_GAME_THREAD, cmd_reset);
    console_register("lab.keep", "", "Keep the game's memory as it is now for lab.reset.", CONSOLE_GAME_THREAD, cmd_keep);
    console_register("lab.limit", "MS", "How long one call may take before it is stopped.", CONSOLE_GAME_THREAD, cmd_limit);
    console_set_level(g_lab);
}

int lab_main(void) {
    for (;;) {
        Sleep(200);
        if (!kernel_live_threads()) { fprintf(stderr, "[lab] the game's thread ended\n"); return 1; }
    }
}
#endif
