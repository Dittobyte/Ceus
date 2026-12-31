/* Quiet Menus: one hook and one setting. MIT.
   Windows: clang -O2 -shared -I<Ceus>/modloader/core/include -o bin/windows-x64/mod.dll src/mod.c
   Linux:   clang -O2 -shared -fPIC -I<Ceus>/modloader/core/include -o bin/linux-x64/mod.so src/mod.c */
#include <modtopia/modtopia.h>

MT_DECLARE_MOD()

static const MtHost *H;

/* Runs in place of the game's function. MT_CONTINUE: the game's function runs after all */
static int menu_sound(MtHookCtx *ctx, void *user) {
    MtMod *mod = user;
    if (!H->config_bool(mod, "quiet")) return MT_CONTINUE;
    H->reg_set(ctx, 0, 0);   /* the result: nothing was played */
    return MT_HANDLED;
}

/* The player changed a setting while the game runs. The hook reads the setting itself, so there is nothing to do but to say so */
static void changed(MtMod *mod, const char *key, void *user) {
    (void)user;
    mt_logf(H, mod, MT_LOG_INFO, "%s is now %s", key, H->config_bool(mod, key) ? "on" : "off");
}

MT_EXPORT int mod_init(const MtHost *host, MtMod *mod) {
    H = host;
    host->on_config_changed(mod, changed, NULL);
    return host->hook(mod, "menu_sound", menu_sound, mod);
}
