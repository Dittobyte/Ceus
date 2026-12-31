// The mod loader as Ceus runs it: the production runtime/modloader_host.c, services/fs.c and settings_api.c with the built
// library (modloader/), a small game image made by tools/test_modloader.py, and a game of a few functions.
// Commands, in order: rows | image=FILE | set=ID=VALUE | press=ID | frame=N | saved | call=OFFSET=X0 | threads | reboot
#define TEST_MODLOADER
#define TEST_GAME_IS_LA 0
#include "test_host_fs.h"

#include <SDL3/SDL.h>
#include "../runtime/gamelib.h"
#include "../runtime/hook.h"
#include "../runtime/modloader_host.h"
#include "../runtime/settings_api.h"
#ifndef _WIN32
#include <sys/mman.h>
#endif

// ---- the game: functions at main + 0x1000 (x0 * 2) and main + 0x1100 (x0 + 1), and 64 KB of memory at main
#define GAME_SIZE 0x10000
#define UNPACK (MAIN_BASE + 0x2975d5c)  // (runtime/modloader_host.c)
Module g_modules[4] = {{.name = "main", .base = MAIN_BASE, .size = GAME_SIZE}};
int g_nmodules = 1;
static Cpu g_cpu;
static void game_double(Cpu *c) { c->x[0] *= 2; }
static void game_next(Cpu *c) { c->x[0] += 1; }
static struct { uint64_t addr; GuestFn game, now; } g_functions[] = {{MAIN_BASE + 0x1000, game_double, game_double}, {MAIN_BASE + 0x1100, game_next, game_next}};

static uint64_t g_hle_next = HLE_HEAP;
uint64_t hle_heap_end(void) { return g_hle_next; }
Cpu *kernel_current_cpu(void) { return &g_cpu; }
bool kernel_guest_mapped(uint64_t addr, uint64_t size) {
    return addr >= MAIN_BASE && addr < MAIN_BASE + GAME_SIZE && size <= MAIN_BASE + GAME_SIZE - addr;
}
GuestFn dispatch_lookup(uint64_t addr) {
    for (int i = 0; i < 2; i++) if (g_functions[i].addr == addr) return g_functions[i].now;
    return addr == UNPACK ? game_double : NULL;  // (only called through game_call)
}
void guest_call(Cpu *c, uint64_t addr) { dispatch_lookup(addr)(c); }
// The game's function that unpacks an entry, with the tests' own packing: a key, then every byte XOR it
static int g_unpacked;
uint64_t game_call(Cpu *c, uint64_t addr, const uint64_t *args, int n) {
    typedef struct { uint16_t level, type; uint32_t size, packed, pad; uint8_t *data; } Entry;
    assert(addr == UNPACK && n == 3);
    const uint64_t *pack = *(const uint64_t **)(uintptr_t)args[0];
    const Entry *e = (const Entry *)(uintptr_t)pack[3] + args[1];
    if (e->type != 3 || !e->level || e->packed != e->size + 1) return 0;
    for (uint32_t i = 0; i < e->size; i++) ((uint8_t *)(uintptr_t)args[2])[i] = e->data[1 + i] ^ e->data[0];
    g_unpacked++;
    return 1;
}
const char *game_hook_try(uint64_t addr, GameHookFn fn, GuestFn *original) {
    for (int i = 0; i < 2; i++) {
        if (g_functions[i].addr != addr) continue;
        *original = g_functions[i].now, g_functions[i].now = fn;
        printf("HOOK %llx\n", (unsigned long long)(addr - MAIN_BASE));
        return NULL;
    }
    return "no game function starts there";
}
void plat_commit(uint64_t addr, uint64_t size) {
    if (!size) return;
    bool in_hle = addr >= HLE_HEAP && addr + size <= HLE_HEAP + HLE_HEAP_SIZE + HLE_HEAP_MODS;
    uint64_t a = addr & ~0xFFFull, e = (addr + size + 0xFFF) & ~0xFFFull;
#ifdef _WIN32
    assert(VirtualAlloc((void *)(uintptr_t)a, e - a, in_hle ? MEM_COMMIT : (MEM_RESERVE | MEM_COMMIT), PAGE_READWRITE));
#else
    if (in_hle) assert(mprotect((void *)(uintptr_t)a, e - a, PROT_READ | PROT_WRITE) == 0);
    else assert(mmap((void *)(uintptr_t)a, e - a, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) != MAP_FAILED);
#endif
}

// ---- the rest of the runtime
const GameLibTables *gamelib_tables(void) { static const GameLibTables t = {.id = "0011223344556677-AEE8F150DDA1B5A8"}; return &t; }
const char *ceus_version(void) { return "0.0-test"; }
const char *rt_data_root(void) { return "."; }
bool rt_resource(const char *name, const char *dev_rel, char *out, size_t n) {
    snprintf(out, n, "program/%s", name);
    return !access(out, F_OK);
}
void launcher_prompts_refresh(void) {}
void ceus_cheats_save(void) {}
void settings_save(void) {}
bool settings_ui_portuguese(void) { return false; }
bool settings_picture_apply(bool now) { return false; }
bool SDLCALL SDL_PushEvent(SDL_Event *e) { return true; }
SDL_Scancode SDLCALL SDL_GetScancodeFromName(const char *name) { return SDL_SCANCODE_UNKNOWN; }
const bool *SDLCALL SDL_GetKeyboardState(int *n) { static bool keys[1]; *n = 1; return keys; }
int SDLCALL SDL_tolower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

// ---- the commands
static uint64_t image_size(void) { return ov_end > base_size() ? ov_end : base_size(); }
static uint8_t *image_read(uint64_t step) {
    uint64_t size = image_size();
    uint8_t *d = malloc(size);
    for (uint64_t at = 0; at < size; at += step) {
        uint64_t n = size - at < step ? size - at : step;
        assert(romfs_read(d + at, n, at) == (ssize_t)n);
    }
    return d;
}
static uint8_t *g_whole;
static void *reader(void *arg) {
    uint64_t size = image_size(), r = (uintptr_t)arg * 7919 + 1;
    uint8_t *d = malloc(70000);
    for (int i = 0; i < 4000; i++) {
        r = r * 6364136223846793005ull + 1442695040888963407ull;
        uint64_t at = (r >> 20) % size, n = 1 + (r >> 44) % 70000;
        if (n > size - at) n = size - at;
        assert(romfs_read(d, n, at) == (ssize_t)n && !memcmp(d, g_whole + at, n));
    }
    free(d);
    return NULL;
}
static void open_image(void) { Service *s = open_romfs_storage(); free(s->state), free(s); }
static void rows(void) {
    CeusSettingInfo e;
    for (int i = 0; ceus_settings_entry_info("mods", i, &e); i++)
        printf("ROW %s|%s|%s|%d|%g|%g|%d|%d|%s\n", e.id, e.label, e.description, e.type, e.value, e.default_value, e.enabled, (e.flags & CEUS_SETTING_RESTART) != 0, e.value_text);
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
#ifdef _WIN32
    _set_fmode(_O_BINARY);
#endif
    plat_commit(MAIN_BASE, GAME_SIZE);
    *(uint32_t *)(uintptr_t)(MAIN_BASE + 0x1000) = 0xAA0003E1, *(uint32_t *)(uintptr_t)(MAIN_BASE + 0x1004) = 0xD65F03C0;
    *(uint32_t *)(uintptr_t)(MAIN_BASE + 0x1100) = 0x91000400;
    plat_commit(UNPACK & ~0xFFFull, 0x1000);
    *(uint32_t *)(uintptr_t)UNPACK = 0xF81C0FFC;
#ifdef _WIN32
    assert(VirtualAlloc((void *)(uintptr_t)HLE_HEAP, HLE_HEAP_SIZE + HLE_HEAP_MODS, MEM_RESERVE, PAGE_READWRITE));
#else
    assert(mmap((void *)(uintptr_t)HLE_HEAP, HLE_HEAP_SIZE + HLE_HEAP_MODS, PROT_NONE,
                MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0) != MAP_FAILED);
#endif
    const char *e = getenv("TEST_HLE_BYTES");
    if (e && *e) {
        uint64_t n = strtoull(e, NULL, 0);
        plat_commit(HLE_HEAP, n);
        memset((void *)(uintptr_t)HLE_HEAP, 0x5A, (size_t)n);
        g_hle_next = HLE_HEAP + n;
    }
    e = getenv("TEST_ORDER");
    snprintf(g_settings.mods_order, sizeof g_settings.mods_order, "%s", e ? e : "");
    snprintf(g_settings.mods_off, sizeof g_settings.mods_off, "%s", (e = getenv("TEST_OFF")) ? e : "");
    g_settings.draw_distance = (e = getenv("TEST_DRAW")) ? atoi(e) : 0;
    g_romfs_dir = "game";
    modloader_boot();
    printf("ACTIVE %d\n", modloader_active());
    for (int i = 1; i < argc; i++) {
        char cmd[512], *v;
        snprintf(cmd, sizeof cmd, "%s", argv[i]);
        if ((v = strchr(cmd, '='))) *v++ = 0;
        if (!strcmp(cmd, "rows")) rows();
        else if (!strcmp(cmd, "image")) {
            open_image();
            uint8_t *a = image_read(1 << 20), *b = image_read(37);  // (any way of reading gives the same bytes)
            assert(!memcmp(a, b, image_size()));
            FILE *f = fopen(v, "wb");
            assert(f && fwrite(a, 1, image_size(), f) == image_size() && !fclose(f));
            free(a), free(b);
        } else if (!strcmp(cmd, "threads")) {
            pthread_t t[6];
            open_image(), g_whole = image_read(1 << 20);
            for (int k = 0; k < 6; k++) pthread_create(&t[k], NULL, reader, (void *)(uintptr_t)k);
            for (int k = 0; k < 6; k++) pthread_join(t[k], NULL);
            free(g_whole);
        } else if (!strcmp(cmd, "set")) {
            char *x = strrchr(v, '=');
            *x++ = 0;
            printf("SET %s %d\n", v, ceus_settings_set(v, atof(x)));
        } else if (!strcmp(cmd, "press")) printf("PRESS %s %d\n", v, ceus_settings_activate(v));
        else if (!strcmp(cmd, "frame")) for (int k = atoi(v); k > 0; k--) modloader_frame();
        else if (!strcmp(cmd, "saved")) modloader_save_written();
        else if (!strcmp(cmd, "reboot")) {
            fs_reset();
            g_hle_next = HLE_HEAP;
            modloader_guest_mem_save();
#ifdef _WIN32
            assert(VirtualFree((void *)(uintptr_t)HLE_HEAP, HLE_HEAP_SIZE + HLE_HEAP_MODS, MEM_DECOMMIT));
#else
            assert(mmap((void *)(uintptr_t)HLE_HEAP, HLE_HEAP_SIZE + HLE_HEAP_MODS, PROT_NONE,
                        MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0) != MAP_FAILED);
#endif
            modloader_guest_mem_restore();
            modloader_boot();
        }
        else if (!strcmp(cmd, "call")) {
            char *x = strchr(v, '=');
            g_cpu.x[0] = strtoull(x + 1, NULL, 0), g_cpu.x[19] = 77;
            guest_call(&g_cpu, MAIN_BASE + strtoull(v, NULL, 16));
            assert(g_cpu.x[19] == 77);
            printf("CALL %llu\n", (unsigned long long)g_cpu.x[0]);
        } else abort();
    }
    printf("UNPACKED %d\n", g_unpacked);
    return 0;
}
