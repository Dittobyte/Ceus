// What Ceus calls (cm_api.h): one loader per process, Modtopia's core behind it, the file list from cm_files.c.
#include "cm_files.h"

#ifndef CM_VERSION
#error "CM_VERSION: modloader/VERSION, from the Makefile"
#endif

static MtLoader *L;
static CmHostApi H;
static bool g_patched;

// ------------------------------------------------------------------ the launcher's choices
// ceus.ini's mods_order and mods_off are what the launcher knows. They are brought into mods/mods.toml when they differ from
// the last time (mods/.loader/launcher.txt), so a change in the launcher counts and so does one made in the game.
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
static void launcher_choices(MtLoader *l, void *user) {
    const char *order = H.launcher_order ? H.launcher_order : "", *off = H.launcher_off ? H.launcher_off : "";
    char *file = mt_path_join(l->cache_dir, "launcher.txt"), *now = mt_fmt("%s\n%s\n", order, off), *was = mt_read_file(file, NULL);
    (void)user;
    if (!was || strcmp(was, now)) {
        char *old_order = was ? was : mt_strdup("\n\n"), *old_off = strchr(old_order, '\n');
        old_off = old_off ? (*old_off = 0, old_off + 1) : old_order + strlen(old_order);
        old_off[strcspn(old_off, "\n")] = 0;
        was = old_order;
        int n = mt_loader_count(l);
        const MtModInfo **m = mt_alloc(sizeof *m * (size_t)(n + 1));
        const char **ids = mt_alloc(sizeof *ids * (size_t)(n + 1));
        for (int i = 0; i < n; i++) m[i] = mt_loader_info(l, i);
        if (strcmp(old_order, order) || !l->player_order.n) {
            g_sort_order = order;
            qsort(m, (size_t)n, sizeof *m, legacy_cmp);
            for (int i = 0; i < n; i++) ids[i] = m[i]->id;
            mt_loader_set_order(l, ids, n);
        }
        for (int i = 0; i < n; i++) {
            bool is = in_list(off, m[i]->source, NULL);
            if (is != in_list(old_off, m[i]->source, NULL)) mt_loader_set_enabled(l, m[i]->id, !is);
        }
        if (n) mt_loader_save_list(l), mt_mkdirs(l->cache_dir), mt_write_file(file, now, strlen(now));
        free(m), free(ids);
    }
    free(file), free(now), free(was);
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
    MtOptions opt = {.mods_dir = H.mods_dir, .config_dir = H.config_dir, .allowed_code_only = 1, .found = launcher_choices};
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
    };
    return host_interface == CM_INTERFACE ? &api : NULL;
}
