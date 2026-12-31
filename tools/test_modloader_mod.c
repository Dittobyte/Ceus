// The code mods of tools/test_modloader.py, made for the test: one source, MOD says which
#include <modtopia/modtopia.h>
#include <stdlib.h>

MT_DECLARE_MOD()
static const MtHost *H;
static uint64_t g_mine, g_mine2;

static int after(MtHookCtx *c, void *user) {  // replace: the game's own function runs, then its result changes
    if (H->call_original(c) != MT_OK) return MT_CONTINUE;
    H->reg_set(c, 0, H->reg_get(c, 0) + (uint64_t)H->config_number(user, "add"));
    return MT_HANDLED;
}
static int before(MtHookCtx *c, void *user) {  // take_over: the argument changes; the other function is called, with the registers kept
    MtCall r = {.x = {41}};
    uint64_t was = H->reg_get(c, 0);
    int ok = H->call_guest(H->module_base("main") + 0x1100, &r);
    mt_logf(H, user, MT_LOG_INFO, "guest call %d, 41 -> %d, kept %d, nowhere %d", ok, (int)r.x[0], H->reg_get(c, 0) == was, H->call_guest(0x7000005000ull, &r));
    H->reg_set(c, 0, was + 100);
    return MT_CONTINUE;
}
static int event(MtMod *mod, const MtEvent *e, void *user) {
    if (e->name[0] != 'F' || e->frame % 10 == 0) mt_logf(H, mod, MT_LOG_INFO, "event %s", e->name);
    if (e->name[0] == 'S' && g_mine && g_mine2) {
        uint64_t w1 = 0, w2 = 0, tmp = 0;
        int r1 = H->mem_read(g_mine, &w1, 8), r2 = H->mem_read(g_mine2, &w2, 8);
        int past = H->mem_read(g_mine2 + 32, &tmp, 8), hle = H->mem_read(0x7092000000ull, &tmp, 4);
        mt_logf(H, mod, MT_LOG_INFO, "saved_mem %d %d %d %d %d %d", r1, w1 == 0x1122334455667788ull, r2, w2 == 0xAABBCCDDEEFF0011ull, past, hle);
    }
    return MT_EVENT_CONTINUE;
}
static void changed(MtMod *mod, const char *key, void *user) { mt_logf(H, mod, MT_LOG_INFO, "changed %s: %g %s", key, H->config_number(mod, key), H->config_string(mod, key) ? H->config_string(mod, key) : "-"); }

static void memory(MtMod *mod) {  // mapped, across the end, not mapped, outside the game; and memory of its own
    uint64_t main = H->module_base("main"), v = 0, mine = H->guest_alloc(mod, 64), mine2 = H->guest_alloc(mod, 32);
    g_mine = mine, g_mine2 = mine2;
    int a = H->mem_read(main + 0x1000, &v, 4), b = H->mem_write(main + 0x2000, &v, 8), c = H->mem_read(main + 0xFFFC, &v, 8), d = H->mem_read(main + 0x20000, &v, 4);
    int e = H->mem_read(0x1000, &v, 4), f = H->mem_write((uint64_t)(uintptr_t)&v, &v, 4), g = H->mem_read(~0ull - 2, &v, 8);
    mt_logf(H, mod, MT_LOG_INFO, "memory %d %d %d %d %d %d %d", a, b, c, d, e, f, g);
    v = 5;
    uint64_t w = 0;
    a = H->mem_write(mine, &v, 8), b = H->mem_read(mine, &w, 8);
    mt_logf(H, mod, MT_LOG_INFO, "own memory %d %d %d %d", mine != 0 && !(mine & 15), a, b, (int)w);
    uint64_t p1 = 0x1122334455667788ull, p2 = 0xAABBCCDDEEFF0011ull;
    H->mem_write(mine, &p1, 8), H->mem_write(mine2, &p2, 8);
    uint8_t hb = 0;
    uint64_t hle = 0x7092000000ull;
    int h_ok = H->mem_read(hle, &hb, 1), h_str = H->mem_read(hle + 124, &w, 8), h_past = H->mem_read(hle + 128, &w, 4);
    int h_gap = H->mem_read(0x70a0000000ull - 8, &w, 8);
    int m_past = H->mem_read(mine2 + 32, &w, 4), m_str = H->mem_read(mine2 + 28, &w, 8);
    int ov1 = H->mem_read(mine, &w, ~(size_t)0), ov2 = H->mem_read(hle, &w, ~(size_t)0 - hle + 16);
    mt_logf(H, mod, MT_LOG_INFO, "hle_bounds %d %d %d %d %d %d %d %d %d", h_ok, hb, h_str, h_past, h_gap, m_past, m_str, ov1, ov2);
    mt_logf(H, mod, MT_LOG_INFO, "game %s on %s", H->game_version ? H->game_version : "?", H->platform);
}

MT_EXPORT int mod_init(const MtHost *host, MtMod *mod) {
    H = host;
#if MOD == 1
    memory(mod);
    H->subscribe(mod, "FrameStart", MT_PRIORITY_NORMAL, event, NULL);
    H->subscribe(mod, "SaveWritten", MT_PRIORITY_NORMAL, event, NULL);
    H->on_config_changed(mod, changed, NULL);
    return H->hook(mod, "double", after, mod);
#elif MOD == 2
    return H->hook(mod, "double", before, mod);
#elif MOD == 3
    _Exit(9);  // (stands for a crash)
#endif
}
