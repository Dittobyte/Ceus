// A frozen world for the lab (docs/testing/lab.md, "How a frozen world works"): lab.freeze writes the game's memory and
// the kernel's own state to a file, between two ticks of a full run; --lab=frozen:FILE maps the file at the same
// addresses in a new process and goes on from there on the main thread, without ever running the game's start.
//
// File: a header page, then runs of guest memory (whole 64 KB chunks with something in them, zero chunks are left out),
// then the kernel's state, the run table and the names of Ceus's host functions in the order of their fake addresses.
#include "lab.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gamelib.h"
#include "hle.h"
#include "hook.h"
#include "kernel.h"
#include "lab_internal.h"
#include "platform.h"

#ifdef _WIN32
#include <windows.h>
#include <tlhelp32.h>

uint64_t kernel_frozen_size(void);
void kernel_frozen_lock(void);
void kernel_frozen_unlock(void);
int kernel_frozen_busy(uint64_t *entry, uint64_t *lr);
void kernel_frozen_save(void *out);
KThread *kernel_frozen_load(const void *in);
void kernel_frozen_start(KThread *t, uint64_t entry);
int kernel_frozen_spans(const void *in, uint64_t *addr, uint64_t *size, int max);
const char *hle_name_at(uint64_t pc);

#define CHUNK 0x10000ull
#define FROZEN_MAGIC 0x32304e455a4f5246ull  // "FROZEN02"
enum { MAX_RUNS = 16384, MAX_NAMES = 8192 };
typedef struct { uint64_t addr, size, at; } Run;
typedef struct {
    uint64_t magic, header_size, file_size;
    uint64_t build;                    // build_id
    char game[64];                     // gamelib_full_id
    uint64_t kernel_at, kernel_size, runs_at, nruns, names_at, names_size, nnames;
    uint64_t hle_end, tpidr, tpidrro, fpcr, fpsr;
    GameRegs regs;
} Header;

static bool fail(char *out, size_t cap, const char *why) { snprintf(out, cap, "%s", why); return false; }

// This Ceus.exe, exactly. The file has what host code left in the game's memory: only the build that wrote it knows
// what that means, so every other one refuses it, also when it looks alike. 0: can't be read.
static uint64_t build_id(void) {
    static uint64_t id;
    char path[1024];
    if (id || !GetModuleFileNameA(NULL, path, sizeof path)) return id;
    HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    LARGE_INTEGER size;
    HANDLE m = f != INVALID_HANDLE_VALUE && GetFileSizeEx(f, &size) ? CreateFileMappingA(f, NULL, PAGE_READONLY, 0, 0, NULL) : NULL;
    const uint64_t *p = m ? MapViewOfFile(m, FILE_MAP_READ, 0, 0, 0) : NULL;
    if (p) {
        uint64_t h = 0xcbf29ce484222645ull ^ (uint64_t)size.QuadPart;
        for (int64_t i = 0; i < size.QuadPart / 8; i++) h = (h ^ p[i]) * 0x100000001b3ull, h ^= h >> 32;
        id = h ? h : 1;
        UnmapViewOfFile(p);
    }
    if (m) CloseHandle(m);
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    return id;
}

// ------------------------------------------------------------------ freeze
static bool put(HANDLE f, const void *p, uint64_t n) {
    for (DWORD k; n; p = (const char *)p + k, n -= k)
        if (!WriteFile(f, p, n > (64u << 20) ? 64u << 20 : (DWORD)n, &k, NULL) || !k) return false;
    return true;
}

static bool chunk_empty(uint64_t a) {
    const uint64_t *p = (const uint64_t *)(uintptr_t)a, *e = p + CHUNK / 8;
    for (; p < e; p += 8) if (p[0] | p[1] | p[2] | p[3] | p[4] | p[5] | p[6] | p[7]) return false;
    return true;
}

typedef struct { HANDLE h[512]; int n; } Stopped;
static void others_stop(Stopped *s, const DWORD *ids, int nids) {  // (no allocation in here: a stopped thread may hold the heap's lock)
    s->n = 0;
    for (int i = 0; i < nids; i++) {
        HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, ids[i]);
        if (!h) continue;
        CONTEXT c = {.ContextFlags = CONTEXT_CONTROL};
        if (SuspendThread(h) == (DWORD)-1) { CloseHandle(h); continue; }
        GetThreadContext(h, &c);  // (SuspendThread only asks: this waits until it has stopped)
        s->h[s->n++] = h;
    }
}
static void others_go(Stopped *s) {
    for (int i = 0; i < s->n; i++) { ResumeThread(s->h[i]); CloseHandle(s->h[i]); }
    s->n = 0;
}
static int others_list(DWORD *ids, int max) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 t = {.dwSize = sizeof t};
    int n = 0;
    for (BOOL ok = Thread32First(snap, &t); ok && n < max; ok = Thread32Next(snap, &t))
        if (t.th32OwnerProcessID == GetCurrentProcessId() && t.th32ThreadID != GetCurrentThreadId()) ids[n++] = t.th32ThreadID;
    CloseHandle(snap);
    return n;
}

static bool cmd_freeze(ConsoleCall *call, char *out, size_t cap) {
    const char *path = call->argc == 2 ? call->argv[1] : "";
    const char *scale = getenv("CEUS_UNIT_HEAP_SCALE");
    if (!isalpha((unsigned char)path[0]) || path[1] != ':') return fail(out, cap, "Use lab.freeze FULL_PATH");
    if (!scale || strcmp(scale, "1")) return fail(out, cap, "Start the run with CEUS_UNIT_HEAP_SCALE=1 (docs/testing/lab.md)");
    if (!build_id()) return fail(out, cap, "Can't read Ceus.exe to mark the file with it");

    // everything that needs memory first
    uint64_t nk = kernel_frozen_size(), names_cap = 1 << 20;
    uint8_t *k = VirtualAlloc(NULL, nk, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    Run *runs = VirtualAlloc(NULL, MAX_RUNS * sizeof *runs, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    char *names = VirtualAlloc(NULL, names_cap, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    static uint64_t ra[1100], rs[1100];
    static DWORD ids[512];
    static Stopped stopped;
    char tmp[1100];
    snprintf(tmp, sizeof tmp, "%s.part", path);
    HANDLE f = CreateFileA(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    const char *why = NULL;
    if (!k || !runs || !names) why = "Out of memory";
    if (f == INVALID_HANDLE_VALUE) why = "Can't write that file";
    uint64_t t0 = plat_now_ns(), entry = 0, lr = 0, at = 0, nruns = 0;
    int busy = 0, nids = 0, tries = 0;
    bool locked = false;
    Header h = {.magic = FROZEN_MAGIC, .header_size = sizeof h, .build = build_id()};
    if (!why) {
        // The other threads at rest: a job or a file read cut in half would stay so for ever. The kernel's locks are
        // taken first, so no stopped thread has them.
        for (;; tries++) {
            nids = others_list(ids, 512);
            kernel_frozen_lock();
            others_stop(&stopped, ids, nids);
            busy = kernel_frozen_busy(&entry, &lr);
            if (!busy || tries == 400) { locked = true; break; }
            others_go(&stopped);
            kernel_frozen_unlock();
            if (g_lab_clock) g_lab_clock->sleep(1000000);  // (the full lab: they only go on when this thread waits)
            else Sleep(1);
        }
        h.hle_end = hle_heap_end();
        kernel_frozen_save(k);
    }
    int nr = 0;
    if (!why) {
        nr = kernel_frozen_spans(k, ra, rs, 1098);
        ra[nr] = HLE_HEAP, rs[nr++] = h.hle_end - HLE_HEAP;
        static const uint8_t zero[CHUNK];
        if (!put(f, zero, CHUNK)) why = "Can't write the file (disk full?)";
        at = CHUNK;
    }
    for (int i = 0; !why && i < nr; i++) {
        uint64_t a = ra[i] & ~(CHUNK - 1), end = (ra[i] + rs[i] + CHUNK - 1) & ~(CHUNK - 1);
        if (nruns && a < runs[nruns - 1].addr + runs[nruns - 1].size) a = runs[nruns - 1].addr + runs[nruns - 1].size;
        while (a < end && !why) {
            MEMORY_BASIC_INFORMATION mi;
            if (!VirtualQuery((void *)(uintptr_t)a, &mi, sizeof mi)) { why = "Can't read the memory map"; break; }
            uint64_t stop = (uint64_t)(uintptr_t)mi.BaseAddress + mi.RegionSize;
            if (mi.State != MEM_COMMIT) { a = stop & ~(CHUNK - 1); if (stop & (CHUNK - 1)) a += CHUNK; continue; }
            for (; a < end && a < stop && !why; a += CHUNK) {
                uint64_t in = a + CHUNK <= stop ? CHUNK : 0;  // (a chunk partly there: made whole)
                if (!in) VirtualAlloc((void *)(uintptr_t)a, CHUNK, MEM_COMMIT, PAGE_READWRITE);
                if (chunk_empty(a)) { VirtualUnlock((void *)(uintptr_t)a, CHUNK); continue; }  // (not kept in memory for having been read)
                if (!put(f, (void *)(uintptr_t)a, CHUNK)) { why = "Can't write the file (disk full?)"; break; }
                Run *r = nruns ? &runs[nruns - 1] : NULL;
                if (r && r->addr + r->size == a && r->at + r->size == at) r->size += CHUNK;
                else if (nruns == MAX_RUNS) why = "The memory is in too many pieces";
                else runs[nruns++] = (Run){a, CHUNK, at};
                at += CHUNK;
            }
        }
    }
    if (locked) { others_go(&stopped); kernel_frozen_unlock(); }
    if (!why) {
        for (uint64_t n = 0; ; n++) {
            const char *s = hle_name_at(HLE_BASE + 16 * n);
            if (!s) { h.nnames = n; break; }
            size_t l = strlen(s) + 1;
            if (h.names_size + l > names_cap) { why = "Too many names"; break; }
            memcpy(names + h.names_size, s, l);
            h.names_size += l;
        }
        Cpu *c = call->cpu;
        snprintf(h.game, sizeof h.game, "%s", gamelib_tables()->id);
        game_regs_save(c, &h.regs);
        h.tpidr = c->tpidr, h.tpidrro = c->tpidrro, h.fpcr = c->fpcr, h.fpsr = c->fpsr;
        h.kernel_at = at, h.kernel_size = nk, h.runs_at = at + nk, h.nruns = nruns;
        h.names_at = h.runs_at + nruns * sizeof *runs, h.file_size = h.names_at + h.names_size;
        LARGE_INTEGER zero = {0};
        if (!put(f, k, nk) || !put(f, runs, nruns * sizeof *runs) || !put(f, names, h.names_size) ||
            !SetFilePointerEx(f, zero, NULL, FILE_BEGIN) || !put(f, &h, sizeof h)) why = "Can't write the file (disk full?)";
    }
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    if (!why && !MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING)) why = "Can't replace the old file (a lab still uses it?)";
    if (why && f != INVALID_HANDLE_VALUE) DeleteFileA(tmp);
    if (k) VirtualFree(k, 0, MEM_RELEASE);
    if (runs) VirtualFree(runs, 0, MEM_RELEASE);
    if (names) VirtualFree(names, 0, MEM_RELEASE);
    if (why) return fail(out, cap, why);
    snprintf(out, cap, "{\"mb\":%llu,\"pieces\":%llu,\"ms\":%llu,\"busy_threads\":%d,\"busy_entry\":\"%llx\",\"busy_at\":\"%llx\",\"tries\":%d}",
             (unsigned long long)(at >> 20), (unsigned long long)nruns, (unsigned long long)((plat_now_ns() - t0) / 1000000),
             busy, (unsigned long long)entry, (unsigned long long)lr, tries);
    return true;
}

void lab_freeze_register(void) {
    console_register("lab.freeze", "FULL_PATH", "Write the world to a file for --lab=frozen:FILE.",
                     CONSOLE_GAME_THREAD | CONSOLE_NEEDS_TICKS, cmd_freeze);
}

// ------------------------------------------------------------------ thaw
static HANDLE g_file = INVALID_HANDLE_VALUE;
static Header g_h;

static bool get(uint64_t at, void *p, uint64_t n) {
    OVERLAPPED o = {.Offset = (DWORD)at, .OffsetHigh = (DWORD)(at >> 32)};
    DWORD k;
    return n < (1u << 31) && ReadFile(g_file, p, (DWORD)n, &k, &o) && k == n;
}

const char *lab_frozen_open(const char *path) {  // (at the option, before the folder changes)
    g_file = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    LARGE_INTEGER size;
    if (g_file == INVALID_HANDLE_VALUE) return "can't open the file";
    if (!get(0, &g_h, sizeof g_h) || g_h.magic != FROZEN_MAGIC || g_h.header_size != sizeof g_h ||
        !GetFileSizeEx(g_file, &size) || (uint64_t)size.QuadPart != g_h.file_size) return "not a frozen world of this version of Ceus";
    if (g_h.build != build_id()) return "made by another build of Ceus. Freeze it again with this one";
    return NULL;
}

static void missing_host_function(Cpu *c) {
    FATAL("the frozen world calls %s, which this Ceus doesn't have ready\n", hle_name_at(c->pc) ? hle_name_at(c->pc) : "?");
}

static void frozen_main(Cpu *c) {  // (the main thread's first and only call)
    game_regs_restore(c, &g_h.regs);
    c->tpidr = g_h.tpidr, c->tpidrro = g_h.tpidrro, c->fpcr = g_h.fpcr, c->fpsr = g_h.fpsr;
    lab_serve(c);
}

typedef PVOID(WINAPI *VirtualAlloc2Fn)(HANDLE, PVOID, SIZE_T, ULONG, ULONG, void *, ULONG);
typedef PVOID(WINAPI *MapViewOfFile3Fn)(HANDLE, HANDLE, PVOID, ULONG64, SIZE_T, ULONG, ULONG, void *, ULONG);
#ifndef MEM_RESERVE_PLACEHOLDER
#define MEM_RESERVE_PLACEHOLDER 0x00040000
#endif
#ifndef MEM_REPLACE_PLACEHOLDER
#define MEM_REPLACE_PLACEHOLDER 0x00004000
#endif
#ifndef MEM_PRESERVE_PLACEHOLDER
#define MEM_PRESERVE_PLACEHOLDER 0x00000002
#endif

#define STOP(...) do { fprintf(stderr, "[lab] frozen world: " __VA_ARGS__); fputc('\n', stderr); fflush(stderr); TerminateProcess(GetCurrentProcess(), 3); } while (0)

// In place of starting the main thread. The loader has run (it gives Ceus's functions their addresses); the guest
// window is then taken down as a whole and built from the file.
void lab_frozen_start(void) {
    if (strcmp(g_h.game, gamelib_tables()->id)) STOP("made with other game code (%s, this is %s)", g_h.game, gamelib_tables()->id);
    uint8_t *k = malloc(g_h.kernel_size);
    Run *runs = malloc(g_h.nruns * sizeof *runs);
    char *names = malloc(g_h.names_size + 1);
    if (g_h.nruns > MAX_RUNS || g_h.nnames > MAX_NAMES || g_h.kernel_size != kernel_frozen_size() || !k || !runs || !names ||
        !get(g_h.kernel_at, k, g_h.kernel_size) || !get(g_h.runs_at, runs, g_h.nruns * sizeof *runs) ||
        !get(g_h.names_at, names, g_h.names_size)) STOP("damaged");
    names[g_h.names_size] = 0;
    const char *s = names;
    for (uint64_t i = 0; i < g_h.nnames; i++, s += strlen(s) + 1) {
        const char *mine = hle_name_at(HLE_BASE + 16 * i);
        if (mine && strcmp(mine, s)) STOP("made by another build of Ceus (its function %llu is %s, here %s). Freeze it again", (unsigned long long)i, s, mine);
        if (!mine) { HostFn fn = hle_lookup_impl(s); hle_register(s, fn ? fn : missing_host_function); }
    }
    uint64_t entry = hle_register("<lab_frozen_main>", frozen_main);
    if (hle_heap_end() > g_h.hle_end) STOP("this Ceus uses more memory of its own at the start. Freeze it again");
    if (hle_heap_end() < g_h.hle_end) hle_alloc(g_h.hle_end - hle_heap_end());  // (what comes later goes behind the file's)

    HMODULE kb = GetModuleHandleA("kernelbase.dll");
    VirtualAlloc2Fn alloc2 = (VirtualAlloc2Fn)(void *)GetProcAddress(kb, "VirtualAlloc2");
    MapViewOfFile3Fn map3 = (MapViewOfFile3Fn)(void *)GetProcAddress(kb, "MapViewOfFile3");
    HANDLE section = CreateFileMappingA(g_file, NULL, PAGE_WRITECOPY, 0, 0, NULL);
    if (!alloc2 || !map3 || !section) STOP("needs Windows 10 version 1803 or newer");
    void *lo = (void *)(uintptr_t)GUEST_LO;
    if (!VirtualFree(lo, 0, MEM_RELEASE) ||
        alloc2(NULL, lo, GUEST_HI - GUEST_LO, MEM_RESERVE | MEM_RESERVE_PLACEHOLDER, PAGE_NOACCESS, NULL, 0) != lo)
        STOP("the game's address range was taken (error %lu). Start it again", GetLastError());
    lab_pages_clear();
    uint64_t pos = GUEST_LO;
    for (uint64_t i = 0; i <= g_h.nruns; i++) {
        uint64_t a = i < g_h.nruns ? runs[i].addr : GUEST_HI, n = i < g_h.nruns ? runs[i].size : 0;
        if (a < pos || (a | n) & (CHUNK - 1) || a + n > GUEST_HI) STOP("damaged");
        if (a > pos) {  // the gap: reserved as always
            void *p = (void *)(uintptr_t)pos;
            if (a < GUEST_HI) VirtualFree(p, a - pos, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER);
            if (alloc2(NULL, p, a - pos, MEM_RESERVE | MEM_REPLACE_PLACEHOLDER, PAGE_READWRITE, NULL, 0) != p)
                STOP("can't reserve %llx (error %lu)", (unsigned long long)pos, GetLastError());
        }
        if (!n) break;
        void *p = (void *)(uintptr_t)a;
        if (a + n < GUEST_HI) VirtualFree(p, n, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER);
        if (map3(section, NULL, p, runs[i].at, n, MEM_REPLACE_PLACEHOLDER, PAGE_READONLY, NULL, 0) != p)
            STOP("can't map %llx (error %lu)", (unsigned long long)a, GetLastError());
        lab_pages_from_file(a, n);
        pos = a + n;
    }
    KThread *t = kernel_frozen_load(k);
    int nr = 0;
    static uint64_t ra[1100], rs[1100];
    if (t) nr = kernel_frozen_spans(k, ra, rs, 1100);
    if (!t) STOP("damaged");
    for (int i = 0; i < nr; i++) g_kernel_lab->region(ra[i], rs[i], true);
    free(k), free(runs), free(names);
    kernel_frozen_start(t, entry);
}
#else
void lab_freeze_register(void) {}
void lab_frozen_start(void) {}
#endif
