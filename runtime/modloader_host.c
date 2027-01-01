// See modloader_host.h. The library is looked for in <data>/modloader/ (a newer one than Ceus's, downloaded) and in
// modloader/ beside the program; the newer VERSION that fits this Ceus is used, else the other one.
// CEUS_MODLOADER=0: none, CEUS_MODLOADER=<file>: only that one. CEUS_MODS_DIR=<folder>: another mods folder.
// CEUS_MODS_SHOW=<path in the game>: the library writes the names and values of that file (docs/mods/changing-files.md).
// CEUS_MODS_OWNERSHIP=1: log a concise per-mod file ownership summary after building the resolved file list (docs/mods/ownership.md).
#include "modloader_host.h"

#include <SDL3/SDL.h>
#include <dirent.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#include "gamelib.h"
#include "hle.h"
#include "hook.h"
#include "paths.h"
#include "rt.h"
#include "settings.h"
#include "settings_api.h"

#ifdef _WIN32
#define LIB_FILE "ceus-modloader.dll"
#else
#define LIB_FILE "libceus-modloader.so"
#endif

static const CmLoaderApi *g_api;
static bool g_active;
static int g_file_count;

const char *modloader_mods_dir(void) {
    const char *e = getenv("CEUS_MODS_DIR");
    return e && *e ? e : "mods";
}
bool modloader_active(void) { return g_active; }

#define MODS_MEM_BASE (HLE_HEAP + HLE_HEAP_SIZE)
static uint64_t g_mod_mem_used;       // committed bytes from MODS_MEM_BASE (monotonic)
static void *g_mod_mem_saved;         // host copy held only across plat_reset_guest
static uint64_t g_mod_mem_saved_size;

// ------------------------------------------------------------------ the game's memory and registers
static bool mapped(uint64_t addr, uint64_t n) {
    extern bool kernel_guest_mapped(uint64_t addr, uint64_t size);  // kernel.c
    if (addr < GUEST_LO || addr >= GUEST_HI || n > GUEST_HI - addr) return false;
    uint64_t hle_end = hle_heap_end();
    if (addr >= HLE_HEAP && addr < hle_end && n <= hle_end - addr) return true;
    uint64_t mods_end = MODS_MEM_BASE + __atomic_load_n(&g_mod_mem_used, __ATOMIC_ACQUIRE);
    if (addr >= MODS_MEM_BASE && addr < mods_end && n <= mods_end - addr) return true;
    return kernel_guest_mapped(addr, n);
}
static int mem_read(void *u, uint64_t addr, void *out, size_t n) {
    if (!mapped(addr, n)) return MT_ERR_FAULT;
    if (n) memcpy(out, (const void *)(uintptr_t)addr, n);
    return MT_OK;
}
static int mem_write(void *u, uint64_t addr, const void *in, size_t n) {
    if (!mapped(addr, n)) return MT_ERR_FAULT;
    if (n) memcpy((void *)(uintptr_t)addr, in, n);
    return MT_OK;
}
static uint64_t module_base(void *u, const char *name) {
    for (int i = 0; i < g_nmodules; i++) if (!strcmp(g_modules[i].name, name)) return g_modules[i].base;
    return 0;
}

typedef struct { Cpu *c; uint64_t site; GuestFn original; } Stop;  // host_ctx: a hooked function was called

static int reg_get(void *u, void *ctx, int reg, uint64_t *out) {
    const Stop *s = ctx;
    const Cpu *c = s->c;
    if (reg >= 0 && reg <= 30) *out = c->x[reg];
    else if (reg == 31) *out = c->sp;
    else if (reg == 32) *out = s->site;
    else if (reg == 33) *out = c->nzcv;
    else if (reg == 34) *out = c->fpcr;
    else if (reg == 35) *out = c->fpsr;
    else return MT_ERR_UNKNOWN;
    return MT_OK;
}
static int reg_set(void *u, void *ctx, int reg, uint64_t v) {
    Cpu *c = ((const Stop *)ctx)->c;
    if (reg >= 0 && reg <= 30) c->x[reg] = v;
    else if (reg == 31) c->sp = v;
    else if (reg == 33) c->nzcv = (uint32_t)v;
    else if (reg == 34) c->fpcr = (uint32_t)v;
    else if (reg == 35) c->fpsr = (uint32_t)v;
    else return MT_ERR_UNKNOWN;
    return MT_OK;
}
static int vreg_get(void *u, void *ctx, int v, void *out16) {
    if (v < 0 || v > 31) return MT_ERR_UNKNOWN;
    memcpy(out16, &((const Stop *)ctx)->c->v[v], 16);
    return MT_OK;
}
static int vreg_set(void *u, void *ctx, int v, const void *in16) {
    if (v < 0 || v > 31) return MT_ERR_UNKNOWN;
    memcpy(&((const Stop *)ctx)->c->v[v], in16, 16);
    return MT_OK;
}

static int call_guest(void *u, void *ctx, uint64_t addr, MtCall *r) {
    Cpu *c = ctx ? ((const Stop *)ctx)->c : kernel_current_cpu();
    if (!c || c != kernel_current_cpu()) return MT_ERR_STATE;
    if (!dispatch_lookup(addr)) return MT_ERR_FAULT;  // (guest_call would end the game)
    GameRegs saved;
    game_regs_save(c, &saved);
    memcpy(c->x, r->x, sizeof r->x);
    memcpy(c->v, r->v, sizeof r->v);
    guest_call(c, addr);
    memcpy(r->x, c->x, sizeof r->x);
    memcpy(r->v, c->v, sizeof r->v);
    game_regs_restore(c, &saved);
    return MT_OK;
}
static int call_original(void *u, void *ctx, uint64_t site) {
    const Stop *s = ctx;
    if (!s || s->site != site) return MT_ERR_STATE;
    s->original(s->c);
    return MT_OK;
}

// ------------------------------------------------------------------ hooks: one stop per game function, for all mods
// A hook function gets no address (hook.h), so each stop is a function of its own
#define MAX_STOPS 512
static struct { uint64_t addr; GuestFn original; } g_stops[MAX_STOPS];
static int g_nstops;

static bool stopped(Cpu *c, int i) {  // true: a mod did the function's work
    Stop s = {c, g_stops[i].addr, g_stops[i].original};
    return g_api->dispatch(s.site, &s) == MT_HANDLED;
}
#define STOP(i) static void stop_##i(Cpu *c) { if (stopped(c, 0x##i)) return; __attribute__((musttail)) return g_stops[0x##i].original(c); }
#define ROW(X, h) X(h##0) X(h##1) X(h##2) X(h##3) X(h##4) X(h##5) X(h##6) X(h##7) X(h##8) X(h##9) X(h##a) X(h##b) X(h##c) X(h##d) X(h##e) X(h##f)
#define PAGE(X, h) ROW(X, h##0) ROW(X, h##1) ROW(X, h##2) ROW(X, h##3) ROW(X, h##4) ROW(X, h##5) ROW(X, h##6) ROW(X, h##7) \
                   ROW(X, h##8) ROW(X, h##9) ROW(X, h##a) ROW(X, h##b) ROW(X, h##c) ROW(X, h##d) ROW(X, h##e) ROW(X, h##f)
PAGE(STOP, 0) PAGE(STOP, 1)
#define NAME(i) stop_##i,
static const GameHookFn k_stops[MAX_STOPS] = {PAGE(NAME, 0) PAGE(NAME, 1)};

static const char *hook(void *u, uint64_t addr) {
    for (int i = 0; i < g_nstops; i++) if (g_stops[i].addr == addr) return NULL;
    if (g_nstops == MAX_STOPS) return "the mods have too many hook points";
    const char *why = game_hook_try(addr, k_stops[g_nstops], &g_stops[g_nstops].original);
    if (why) return why;
    g_stops[g_nstops++].addr = addr;
    return NULL;
}

// ------------------------------------------------------------------ files
static int file_count(void *u) { return fs_game_file_count(); }
static const char *file_path(void *u, int i) { return fs_game_file_path(i); }
static uint64_t file_size(void *u, int i) { return fs_game_file_size(i); }
static bool file_read(void *u, int i, uint64_t off, void *buf, uint64_t n) { return fs_game_file_read(i, off, buf, n); }

// A pack's entry, by the game's own function for it: (address of the pack's address, entry, out). It takes any method.
#define FN_UNPACK 0x2975d5c
#define UNPACK (MAIN_BASE + FN_UNPACK)
#define UNPACK_WORD 0xF81C0FFCu  // its first instruction in version 1.1.1
static bool unpack(void *u, int type, const void *packed, uint64_t packed_size, void *out, uint64_t size) {
    return modloader_unpack(type,packed,packed_size,out,size);
}
bool modloader_unpack(int type, const void *packed, uint64_t packed_size, void *out, uint64_t size) {
    Cpu *c = kernel_current_cpu();
    if (!c || type > 7 || size > UINT32_MAX || packed_size > UINT32_MAX || !dispatch_lookup(UNPACK) || LD32(UNPACK) != UNPACK_WORD) return false;
    struct { uint16_t level, type; uint32_t size, packed, pad; uint64_t data; } entry =
        {1, (uint16_t)type, (uint32_t)size, (uint32_t)packed_size, 0, (uint64_t)(uintptr_t)packed};
    uint64_t pack[4] = {0, 0, 0, (uint64_t)(uintptr_t)&entry}, at = (uint64_t)(uintptr_t)pack;
    return game_call(c, UNPACK, (uint64_t[]){(uint64_t)(uintptr_t)&at, 0, (uint64_t)(uintptr_t)out}, 3) & 1;
}

// ------------------------------------------------------------------ the rest of what mods can use
static void log_line(void *u, int level, const char *line) { LOG("%s\n", line); }
static const char *save_dir(void *u) {
    static char dir[2200];
    extern const char *g_save_dir;  // services/fs.c
    const char *e = getenv("CEUS_SAVE_DIR"), *d = e ? e : g_save_dir;
    bool absolute = d[0] == '/' || d[0] == '\\' || (d[0] && d[1] == ':');
    snprintf(dir, sizeof dir, "%s%s%s", absolute ? "" : rt_data_root(), absolute ? "" : "/", d);
    return dir;
}
static int key_down(void *u, const char *key) {
    int n = 0;
    SDL_Scancode k = SDL_GetScancodeFromName(key);
    const bool *keys = SDL_GetKeyboardState(&n);
    return k != SDL_SCANCODE_UNKNOWN && (int)k < n && keys[k];
}
static int request_quit(void *u, const char *mod, int ask) {
    SDL_Event q = {.type = SDL_EVENT_QUIT};
    LOG("[loader] %s ends the game\n", mod);
    return SDL_PushEvent(&q) ? MT_OK : MT_ERR;
}
// Game memory for mods: a fixed piece at the end of the host's heap, so an in-place reboot never gives it to anyone else
static uint64_t guest_alloc(void *u, size_t n) {
    static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
    (void)u;
    if (!n) return 0;
    pthread_mutex_lock(&m);
    uint64_t cur = g_mod_mem_used;
    if (n > HLE_HEAP_MODS - cur) { pthread_mutex_unlock(&m); return 0; }
    uint64_t at = MODS_MEM_BASE + cur;
    plat_commit(at, n);
    __atomic_store_n(&g_mod_mem_used, cur + n, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&m);
    return at;
}

// Keep the used part of the mods' guest memory across plat_reset_guest (main.c teardown(), after all guest threads are
// stopped): mods stay loaded and mod_init doesn't run again, so their pointers must stay valid with the same bytes.
void modloader_guest_mem_save(void) {
    uint64_t used = __atomic_load_n(&g_mod_mem_used, __ATOMIC_ACQUIRE);
    free(g_mod_mem_saved);
    g_mod_mem_saved = NULL;
    g_mod_mem_saved_size = used;
    if (!used) return;
    g_mod_mem_saved = malloc((size_t)used);
    if (!g_mod_mem_saved) {
        LOG("[loader] out of memory saving %llu bytes of mod memory across restart: zeroing it\n", (unsigned long long)used);
        return;
    }
    memcpy(g_mod_mem_saved, (const void *)(uintptr_t)MODS_MEM_BASE, (size_t)used);
}
void modloader_guest_mem_restore(void) {
    uint64_t used = g_mod_mem_saved_size;
    if (!used) return;
    plat_commit(MODS_MEM_BASE, used);
    if (g_mod_mem_saved) {
        memcpy((void *)(uintptr_t)MODS_MEM_BASE, g_mod_mem_saved, (size_t)used);
        free(g_mod_mem_saved);
        g_mod_mem_saved = NULL;
    } else {
        memset((void *)(uintptr_t)MODS_MEM_BASE, 0, (size_t)used);
    }
    g_mod_mem_saved_size = 0;
}

// ------------------------------------------------------------------ the library
static const CmLoaderApi *lib_load(const char *file, const char **why) {
    CmLoaderFn fn = NULL;
#ifdef _WIN32
    wchar_t w[2200];
    HMODULE h = MultiByteToWideChar(CP_UTF8, 0, file, -1, w, 2200) ? LoadLibraryExW(w, NULL, LOAD_WITH_ALTERED_SEARCH_PATH) : NULL;
    if (h) fn = (CmLoaderFn)(void *)GetProcAddress(h, CM_LOADER_SYMBOL);
#else
    void *h = dlopen(file, RTLD_NOW | RTLD_LOCAL);
    if (h) fn = (CmLoaderFn)dlsym(h, CM_LOADER_SYMBOL);
#endif
    if (!h) { *why = "it can't be loaded"; return NULL; }
    const CmLoaderApi *api = fn ? fn(CM_INTERFACE) : NULL;
    // (at least all that this Ceus calls)
    if (!api || api->interface_version != CM_INTERFACE || api->size < offsetof(CmLoaderApi, setting_default) + sizeof api->setting_default) {
        *why = "it is made for another version of Ceus";
        return NULL;
    }
    return api;
}

// "1.10.2" after "1.9"; no file or something else in it: before everything
static uint64_t version_of(const char *dir) {
    char path[2200];
    unsigned a = 0, b = 0, c = 0;
    snprintf(path, sizeof path, "%s/VERSION", dir);
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    int n = fscanf(f, "%u.%u.%u", &a, &b, &c);
    fclose(f);
    return n < 1 ? 0 : 1 + ((uint64_t)(a & 0xFFFFF) << 40 | (uint64_t)(b & 0xFFFFF) << 20 | (c & 0xFFFFF));
}

static bool have_lib(const char *dir, char *file, size_t n) {
    snprintf(file, n, "%s/" LIB_FILE, dir);
    FILE *f = fopen(file, "rb");
    if (f) fclose(f);
    return f != NULL;
}

static const char *base_name(const char *p) {
    const char *s = strrchr(p, '/'), *b = strrchr(p, '\\');
    if (b > s) s = b;
    return s ? s + 1 : p;
}

static const CmLoaderApi *lib_find(void) {
    const char *e = getenv("CEUS_MODLOADER"), *why = "";
    const CmLoaderApi *api = NULL;
    char dir[2][2100] = {{0}}, file[2200];
    if (e && *e && strcmp(e, "1")) {
        const char *name = base_name(e);
        api = lib_load(e, &why);
        if (!api) LOG("[loader] %s: %s\n", name, why);
        else LOG("[loader] Ceus Mod Loader %s (%s)\n", api->version, name);
        return api;
    }
    static const char *const where[2] = {"from the data folder", "the one that came with Ceus"};
    snprintf(dir[0], sizeof dir[0], "%s/modloader", rt_data_root());
    if (!rt_resource("modloader", NULL, dir[1], sizeof dir[1])) dir[1][0] = 0;
    int first = version_of(dir[0]) > version_of(dir[1]) ? 0 : 1;  // (the same version: the one that came with Ceus)
    for (int i = 0; i < 2 && !api; i++) {
        int k = i ^ first;
        const char *d = dir[k];
        if (!*d || !have_lib(d, file, sizeof file)) continue;
        api = lib_load(file, &why);
        if (!api) LOG("[loader] %s (%s) is not used: %s\n", LIB_FILE, where[k], why);
        else LOG("[loader] Ceus Mod Loader %s (%s)\n", api->version, where[k]);
    }
    return api;
}

// Anything in the mods folder that could be a mod
static bool any_mods(const char *dir) {
    bool any = false;
    DIR *d = opendir(dir);
    if (!d) return false;
    for (struct dirent *e; !any && (e = readdir(d));) any = e->d_name[0] != '.' && e->d_name[0] != '_' && strcmp(e->d_name, "mods.toml");
    closedir(d);
    return any;
}

// ------------------------------------------------------------------ the "Mods" tab
typedef struct { const char *id; int mod, setting; bool allowed; } Row;  // (kept for the life of the entries: forever)

static double mod_on(void *u) { return g_api->mod(((Row *)u)->mod)->enabled; }
static void mod_set(double v, void *u) { g_api->mod_enable(((Row *)u)->id, v != 0); }
static double setting_get(void *u) { return g_api->setting_get(((Row *)u)->mod, ((Row *)u)->setting); }
static void setting_set(double v, void *u) { g_api->setting_set(((Row *)u)->mod, ((Row *)u)->setting, v); }
static void setting_press(const char *id, double v, void *u) { setting_set(1, u); }
static bool not_allowed(void *u) { return !((Row *)u)->allowed; }
static void mod_allow(const char *id, double v, void *u) {
    Row *r = u;
    r->allowed = g_api->mod_allow(r->id) == MT_OK;
    LOG("[loader] the player %s the code of %s: it runs from the next start on\n", r->allowed ? "allowed" : "couldn't allow", r->id);
}

// The info box holds two lines of 48 characters (settings_api.h), less what the screen adds itself
static void fit(char *out, size_t n, const char *text, size_t max) {
    size_t k = 0, chars = 0;
    for (; text[k] && k + 4 < n; k++) {
        chars += (text[k] & 0xC0) != 0x80;
        if (chars > max) break;
    }
    if (text[k]) {
        while (k && text[k] != ' ') k--;
        snprintf(out, n, "%.*s...", (int)k, text);
    } else snprintf(out, n, "%s", text);
    for (char *p = out; *p; p++) if (*p == '\n' || *p == '\r') *p = ' ';
}

static void settings_rows(void) {
    int order = 0, n = g_api->mod_count();
    char id[96], label[128], info[400];
    ceus_settings_add_tab("mods", "Mods");
    for (int i = 0; i < n; i++) {
        const MtModInfo *m = g_api->mod(i);
        Row *r = calloc(1, sizeof *r);
        r->id = strdup(m->id), r->mod = i;
        bool held = m->flags & MT_MOD_HELD;
        if (m->message[0] && !held && (m->state == MT_STATE_ERROR || m->enabled)) snprintf(info, sizeof info, "%s", m->message);
        else snprintf(info, sizeof info, "%s%s", m->description[0] ? m->description : "Version ", m->description[0] ? "" : m->version);
        fit(label, sizeof label, m->name, 60);
        char box[256];
        fit(box, sizeof box, info, 64);
        snprintf(id, sizeof id, "mods.on.%s", m->id);
        ceus_settings_add(&(CeusSetting){.size = sizeof(CeusSetting), .id = id, .tab = "mods", .label = label, .description = box,
            .type = CEUS_SETTING_TOGGLE, .flags = CEUS_SETTING_RESTART, .order = order++, .default_value = 1, .get = mod_on, .set = mod_set, .user = r});
        if (held) {
            snprintf(id, sizeof id, "mods.allow.%s", m->id);
            snprintf(info, sizeof info, "Allow the code of %s", m->name);
            fit(label, sizeof label, info, 60);
            ceus_settings_add(&(CeusSetting){.size = sizeof(CeusSetting), .id = id, .tab = "mods", .label = label,
                .description = "Only if you trust it: its programs run on this computer from the next start on.",
                .type = CEUS_SETTING_ACTION, .flags = CEUS_SETTING_CONFIRM, .order = order++, .enabled = not_allowed, .on_change = mod_allow, .user = r});
        }
        for (int k = 0; k < g_api->setting_count(i); k++) {
            const MtSettingInfo *s = g_api->setting(i, k);
            if (!s || s->hidden || s->type == MT_SET_TEXT || s->type == MT_SET_KEY) continue;  // (config/<id>.toml has those)
            Row *q = calloc(1, sizeof *q);
            *q = (Row){r->id, i, k, false};
            if (snprintf(id, sizeof id, "mods.set.%s.%s", m->id, s->key) >= (int)sizeof id) continue;
            fit(label, sizeof label, s->label && *s->label ? s->label : s->key, 60);
            fit(box, sizeof box, s->description && *s->description ? s->description : m->name, s->restart ? 64 : 92);
            CeusSetting c = {.size = sizeof c, .id = id, .tab = "mods", .label = label, .description = box, .order = order++,
                             .flags = s->restart ? CEUS_SETTING_RESTART : 0, .get = setting_get, .set = setting_set, .user = q};
            c.default_value = g_api->setting_default(i, k);
            if (s->type == MT_SET_BOOL) c.type = CEUS_SETTING_TOGGLE;
            else if (s->type == MT_SET_CHOICE) c.type = CEUS_SETTING_CHOICE, c.choices = s->choices, c.choice_count = s->nchoices;
            else if (s->type == MT_SET_NUMBER) c.type = CEUS_SETTING_SLIDER, c.min = s->min, c.max = s->max, c.step = s->step;
            else c.type = CEUS_SETTING_ACTION, c.get = NULL, c.set = NULL, c.on_change = setting_press;
            ceus_settings_add(&c);
        }
    }
}

// ------------------------------------------------------------------ boot and the running game
void modloader_boot(void) {
    static bool done;
    if (done) return;  // (an in-place reboot: the mods' code is loaded and their hooks are in place)
    done = true;
    const char *e = getenv("CEUS_MODLOADER"), *dir = modloader_mods_dir();
    if (g_game_is_la || !(any_mods(dir) || getenv("CEUS_MODS_SHOW"))) return;
    if (e && !strcmp(e, "0")) {
        LOG("[loader] mod loader disabled (CEUS_MODLOADER=0): starting without mods\n");
        LOG("[mods] on: none\n");
        return;
    }
    if (!(g_api = lib_find())) {
        LOG("[loader] mod loader missing or unusable: starting without mods\n");
        LOG("[mods] on: none\n");
        return;
    }
    static char build[24], name[64];
    const char *id = gamelib_tables() ? strrchr(gamelib_tables()->id, '-') : NULL;
    for (int i = 0; id && id[i + 1] && i < 16; i++) build[i] = (char)SDL_tolower(id[i + 1]);
    extern const char *ceus_version(void);  // ui/launcher.mm
    snprintf(name, sizeof name, "Ceus %s", ceus_version());
    static MtBackend be;
    be = (MtBackend){
        .size = sizeof be, .host_name = name, .game_build_id = build,
        .game_version = !strcmp(build, "aee8f150dda1b5a8") ? "1.1.1" : NULL,
        .log = log_line, .mem_read = mem_read, .mem_write = mem_write, .module_base = module_base,
        .reg_get = reg_get, .reg_set = reg_set, .vreg_get = vreg_get, .vreg_set = vreg_set,
        .call_guest = call_guest, .call_original = call_original,
        .save_dir = save_dir, .key_down = key_down, .guest_alloc = guest_alloc, .request_quit = request_quit,
    };
    static char config[2200];
    const char *over = getenv("CEUS_MODS_DIR");  // (a test's mods folder: its settings beside it, not in the player's config/)
    snprintf(config, sizeof config, "%s%sconfig", over && *over ? dir : rt_data_root(), over && *over ? "/../" : "/");
    CmHostApi host = {
        .size = sizeof host, .interface_version = CM_INTERFACE, .backend = &be, .mods_dir = dir, .config_dir = config,
        .launcher_order = g_settings.mods_order, .launcher_off = g_settings.mods_off,
        .file_count = file_count, .file_path = file_path, .file_size = file_size, .file_read = file_read, .unpack = unpack, .hook = hook,
    };
    int n = g_api->start(&host);
    g_active = n > 0 || (!n && getenv("CEUS_MODS_SHOW"));
    if (n < 0) {
        LOG("[loader] the mod loader could not start: starting without mods\n");
        LOG("[mods] on: none\n");
    }
    if (!g_active) return;
    // (one line, copied into a bug report's system.txt: runtime/crash_report.c)
    char on[1200] = "", off[700] = "";
    for (int i = 0; i < n; i++) {
        const MtModInfo *m = g_api->mod(i);
        char *to = m->state == MT_STATE_OK ? on : off;
        size_t l = strlen(to), size = to == on ? sizeof on : sizeof off;
        snprintf(to + l, size - l, "%s%s", l ? ", " : "", m->source);
    }
    LOG("[mods] on: %s%s%s\n", on[0] ? on : "none", off[0] ? " | off: " : "", off);
    settings_rows();
}

static bool api_has_file_owner(void) {
    return g_active && g_api && g_api->size >= offsetof(CmLoaderApi, file_owner) + sizeof g_api->file_owner && g_api->file_owner;
}
static bool api_has_mod_file_stats(void) {
    return g_active && g_api && g_api->size >= offsetof(CmLoaderApi, mod_file_stats) + sizeof g_api->mod_file_stats && g_api->mod_file_stats;
}

void modloader_frame(void) { if (g_active) g_api->frame(); }
void modloader_save_written(void) { if (g_active) g_api->save_written(); }
int modloader_files(const CmLayer *layers, int n) {
    if (!g_active) { g_file_count = 0; return 0; }
    g_file_count = g_api->files(layers, n);
    const char *own = getenv("CEUS_MODS_OWNERSHIP");
    if (own && *own && strcmp(own, "0")) modloader_log_ownership();
    return g_file_count;
}
const CmFile *modloader_file(int i) { return g_api->file(i); }
int64_t modloader_read(int i, uint64_t off, void *buf, uint64_t n) { return g_api->read(i, off, buf, n); }

int modloader_file_count(void) { return g_active ? g_file_count : 0; }
const CmFileOwner *modloader_file_owner(int i) { return api_has_file_owner() ? g_api->file_owner(i) : NULL; }
int modloader_mod_count(void) { return g_active && g_api ? g_api->mod_count() : 0; }
const MtModInfo *modloader_mod(int i) { return g_active && g_api ? g_api->mod(i) : NULL; }
bool modloader_mod_file_stats(int mod, CmModFileStats *out) {
    if (!out) return false;
    memset(out, 0, sizeof *out);
    if (!api_has_mod_file_stats()) return false;
    return g_api->mod_file_stats(mod, out);
}

void modloader_log_ownership(void) {
    if (!g_active || !g_api) return;
    if (!api_has_mod_file_stats() && !api_has_file_owner()) {
        LOG("[loader] ownership: unavailable (mod loader %s does not expose ownership API)\n", g_api->version ? g_api->version : "?");
        return;
    }
    int nmods = g_api->mod_count();
    for (int i = 0; i < nmods; i++) {
        const MtModInfo *m = g_api->mod(i);
        CmModFileStats s;
        if (!m || m->state != MT_STATE_OK || !modloader_mod_file_stats(i, &s)) continue;
        LOG("[loader] ownership: %s (%s): %d active, %d merged, %d shadowed, %d new\n",
            m->name, m->id, s.active, s.merged, s.shadowed, s.new_files);
    }
    if (api_has_file_owner()) {
        int merged = 0, from_layer = 0;
        for (int i = 0; i < g_file_count; i++) {
            const CmFileOwner *o = g_api->file_owner(i);
            if (!o) continue;
            if (o->merged) merged++;
            if (o->from_layer) from_layer++;
        }
        LOG("[loader] ownership: %d resolved files (%d merged, %d from Ceus layers)\n", g_file_count, merged, from_layer);
    }
}
