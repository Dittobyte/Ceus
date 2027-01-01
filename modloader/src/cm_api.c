// What Ceus calls (cm_api.h): one loader per process, Modtopia's core behind it, the file list from cm_files.c.
#include "cm_files.h"

#ifndef CM_VERSION
#error "CM_VERSION: modloader/VERSION, from the Makefile"
#endif

static MtLoader *L;
static CmHostApi H;
static bool g_patched;

// ------------------------------------------------------------------ one-time legacy import
// Players upgrading from before the Ceus Mod Loader may have mods_order and mods_off in ceus.ini. When mods/mods.toml
// does not exist yet and either legacy setting is non-empty, import them once into mods/mods.toml so players keep their
// order and disabled mods. Once mods/mods.toml exists, it is the sole source of truth.
static bool in_list(const char *list, const char *name, int *at) {
    size_t k = strlen(name);
    int i = 0;
    for (const char *p = list; p && *p; i++) {
        const char *bar = strchr(p, '|');
        size_t n = bar ? (size_t)(bar - p) : strlen(p);
        if (n == k && !strncmp(p, name, k)) { if (at) *at = i; return true; }
        if (!bar) break;
        p = bar + 1;
    }
    return false;
}
static const char *g_sort_order;
static int legacy_cmp(const void *a, const void *b) {  // the last one wins now, the first one did in ceus.ini
    const MtModInfo *x = *(const MtModInfo *const *)a, *y = *(const MtModInfo *const *)b;
    int i = 1 << 20, j = 1 << 20;
    in_list(g_sort_order, x->source, &i), in_list(g_sort_order, y->source, &j);
    return i != j ? (i < j ? 1 : -1) : strcmp(y->source, x->source);
}
static void import_legacy_mods(MtLoader *l, void *user) {
    const char *order = H.launcher_order ? H.launcher_order : "", *off = H.launcher_off ? H.launcher_off : "";
    (void)user;
    if (!order[0] && !off[0]) return;
    char *toml = mt_path_join(l->mods_dir, "mods.toml");
    bool exists = mt_is_file(toml);
    free(toml);
    if (exists) return;
    int n = mt_loader_count(l);
    if (!n) return;
    const MtModInfo **m = mt_alloc(sizeof *m * (size_t)(n + 1));
    const char **ids = mt_alloc(sizeof *ids * (size_t)(n + 1));
    for (int i = 0; i < n; i++) m[i] = mt_loader_info(l, i);
    g_sort_order = order;
    qsort(m, (size_t)n, sizeof *m, legacy_cmp);
    for (int i = 0; i < n; i++) ids[i] = m[i]->id;
    mt_loader_set_order(l, ids, n);
    for (int i = 0; i < n; i++) {
        if (in_list(off, m[i]->source, NULL)) mt_loader_set_enabled(l, m[i]->id, 0);
    }
    mt_loader_save_list(l);
    mt_log(l, MT_LOG_INFO, "imported legacy mod order and switches from ceus.ini into mods/mods.toml");
    free(m), free(ids);
}

// ------------------------------------------------------------------ start
static int hook_built_in(void *user, uint64_t addr, int kind) {
    const char *why = H.hook ? H.hook(user, addr) : "this version of Ceus has no hooks for mods";
    (void)kind;
    if (why) snprintf(L->hook_why, sizeof L->hook_why, "%s", why);
    return !why;
}

static int start(const CmHostApi *host) {
    if (L) return mt_loader_count(L);
    if (!host || host->size < offsetof(CmHostApi, hook) + sizeof host->hook || !host->backend || !host->mods_dir) return -1;
    memcpy(&H, host, host->size < sizeof H ? host->size : sizeof H);
    MtBackend be = {0};
    memcpy(&be, host->backend, host->backend->size < sizeof be ? host->backend->size : sizeof be);
    be.size = sizeof be;
    be.hook_built_in = hook_built_in;
    be.game_has_file = cm_original_has;
    be.game_file_size = cm_original_size;
    be.game_read = cm_original_read;
    MtOptions opt = {.mods_dir = H.mods_dir, .config_dir = H.config_dir, .allowed_code_only = 1, .found = import_legacy_mods};
    L = mt_loader_new(&opt, &be);
    H.backend = &L->be;
    cm_files_init(L, &H);
    if (mt_loader_scan(L)) return 0;
    mt_loader_start(L);
    for (int i = 0; i < mt_loader_count(L); i++) {
        const MtModInfo *m = mt_loader_info(L, i);
        if (m->state != MT_STATE_OK) mt_log(L, m->state == MT_STATE_OFF ? MT_LOG_INFO : MT_LOG_WARN, "%s (%s): %s", m->name, m->source, m->message);
    }
    return mt_loader_count(L);
}

static int files(const CmLayer *layers, int n) {
    if (!L) return 0;
    if (!g_patched) g_patched = true, mt_loader_apply_patches(L);  // (the first time the game's files can be read)
    n = cm_files_build(layers, n);
    const char *show = getenv("CEUS_MODS_SHOW");  // (for a mod's author)
    if (show && *show) {
        char *dir = mt_path_join(L->cache_dir, "names");
        cm_files_show(show, dir);
        free(dir);
    }
    return n;
}

static int dispatch(uint64_t site, void *host_ctx) { return L ? mt_hook_dispatch(L, site, host_ctx) : MT_CONTINUE; }
static void frame(void) { if (L) mt_loader_frame(L); }
static void save_written(void) { if (L) mt_loader_save_written(L); }

static int mod_count(void) { return L ? mt_loader_count(L) : 0; }
static const MtModInfo *mod(int i) { return L ? mt_loader_info(L, i) : NULL; }
static int mod_enable(const char *id, int on) { return L ? mt_loader_set_enabled(L, id, on) : MT_ERR_STATE; }
static int mod_allow(const char *id) { return L ? mt_loader_trust_mod(L, id) : MT_ERR_STATE; }
static int mod_move(const char *id, int delta) { return L ? mt_loader_move(L, id, delta) : MT_ERR_STATE; }

static int setting_count(int m) { return L ? mt_setting_count(L, m) : 0; }
static const MtSettingInfo *setting(int m, int i) { return L ? mt_setting_info(L, m, i) : NULL; }
static double setting_get(int m, int i) { return L ? mt_setting_get_number(L, m, i) : 0; }
static int setting_set(int m, int i, double v) { return L ? mt_setting_set_number(L, m, i, v) : MT_ERR_STATE; }
static double setting_default(int m, int i) {
    const Mod *x = L ? mt_mod_at(L, m) : NULL;
    return x && i >= 0 && i < x->m.nsettings ? x->m.settings[i].def_num : 0;
}

#ifdef _WIN32
#define CM_EXPORT __declspec(dllexport)
#else
#define CM_EXPORT __attribute__((visibility("default")))
#endif
CM_EXPORT const CmLoaderApi *ceus_modloader(uint32_t host_interface) {
    static const CmLoaderApi api = {
        .size = sizeof api, .interface_version = CM_INTERFACE, .version = CM_VERSION,
        .start = start, .files = files, .file = cm_files_at, .read = cm_files_read,
        .dispatch = dispatch, .frame = frame, .save_written = save_written,
        .mod_count = mod_count, .mod = mod, .mod_enable = mod_enable, .mod_allow = mod_allow, .mod_move = mod_move,
        .setting_count = setting_count, .setting = setting, .setting_get = setting_get, .setting_set = setting_set,
        .clash_count = cm_clash_count, .clash = cm_clash_at, .setting_default = setting_default,
        .file_owner = cm_file_owner_at, .mod_file_stats = cm_mod_file_stats,
    };
    return host_interface == CM_INTERFACE ? &api : NULL;
}
