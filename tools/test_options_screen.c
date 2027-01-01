// tools/test_options_screen.py: runtime/hle/options_screen.c and the real settings_api.c on a stand-in for the game's
// settings screen. The fakes below keep the screen's objects at real guest addresses, call back into the hooks as the
// game does, and fill every register a callee may change with junk.
#include <pthread.h>
#include <math.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif

#include "hle.h"
#include "hook.h"
#include "settings.h"
#include "settings_api.h"

static void screen_dump(void);
static void failed(int line, const char *got, const char *want) {
    fprintf(stderr, "line %d: [%s]%s%s%s\n", line, got, want ? ", not [" : "", want ? want : "", want ? "]" : "");
    screen_dump();
    exit(1);
}
#define CHECK(x) ((x) ? (void)0 : failed(__LINE__, #x, NULL))
#define SAME(got, want) (!strcmp(got, want) ? (void)0 : failed(__LINE__, got, want))

static bool g_pt;
bool settings_ui_portuguese(void) { return g_pt; }
// (settings_api.c's background work, but for its own file)
void settings_save(void) {}
void ceus_cheats_save(void) {}
void launcher_prompts_refresh(void) {}
void ceus_draw_distance_apply_live(bool (*stop)(void)) {}
bool settings_picture_apply(bool now) { return false; }
static double g_still;  // what the screen said last about the picture behind the menu
void settings_picture_still(double seconds) { g_still = seconds; }

// ------------------------------------------------------------------ guest memory
#define ARENA HEAP_BASE
#define ARENA_SIZE 0x1000000u
static uint64_t g_brk;
static uint64_t take(uint64_t n) {
    uint64_t p = g_brk;
    g_brk += (n + 15) & ~15ull;
    CHECK(g_brk < ARENA + ARENA_SIZE - 0x100000);
    memset((void *)(uintptr_t)p, 0, n);
    return p;
}
static void arena(void) {
#ifdef _WIN32
    void *p = VirtualAlloc((void *)(uintptr_t)ARENA, ARENA_SIZE, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
#else
    void *p = mmap((void *)(uintptr_t)ARENA, ARENA_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
#endif
    CHECK(p == (void *)(uintptr_t)ARENA);
}

// ------------------------------------------------------------------ the hooks' table, as hook.c walks it
#ifdef __linux__
extern const GameHookEntry __start_game_hooks[], __stop_game_hooks[];
extern const ResetFn __start_resets[], __stop_resets[];
#else
__attribute__((section(".ghk$a"), used)) static const GameHookEntry __start_game_hooks[1];
__attribute__((section(".ghk$z"), used)) static const GameHookEntry __stop_game_hooks[1];
__attribute__((section(".rst$a"), used)) static const ResetFn __start_resets[1];
__attribute__((section(".rst$z"), used)) static const ResetFn __stop_resets[1];
#endif
static void resets_run(void) {
    const ResetFn *a = __start_resets, *z = __stop_resets;
    __asm__("" : "+r"(a), "+r"(z));
    int n = 0;
    for (; a < z; a++) if (*a) (*a)(), n++;
    CHECK(n == 1);
}

typedef void (*Fake)(Cpu *c);
typedef struct { uint32_t at; Fake fn; GameHookFn hook; int calls; } Fn;
#define NFNS 35
static Fn g_fns[NFNS];
static int fn_find(uint64_t addr);
static uint32_t g_seed = 1;
static uint32_t rnd(uint32_t n) { g_seed = g_seed * 1103515245u + 12345; return (g_seed >> 8) % n; }

static void junk(Cpu *c, uint64_t x0) {  // what a callee leaves behind
    for (int i = 0; i <= 18; i++) c->x[i] = 0xdead000000000000ull + rnd(0xffffff) * 8;
    for (int i = 0; i < 32; i++) if (i < 8 || i > 15) c->v[i] = (__uint128_t)rnd(0xffffff) << 40;
    c->x[0] = x0;
}

// One call into the game: hooked or not, it must keep what an ARM64 callee keeps
static void enter(Cpu *c, uint64_t addr) {
    int f = fn_find(addr);
    if (f < 0) fprintf(stderr, "no function at %llx\n", (unsigned long long)addr), exit(1);
    g_fns[f].calls++;
    uint64_t x[11], sp = c->sp, v[8];
    CHECK(!(sp & 15) && sp > ARENA + ARENA_SIZE - 0x100000 && sp <= ARENA + ARENA_SIZE);
    for (int i = 0; i < 11; i++) x[i] = c->x[19 + i];
    for (int i = 0; i < 8; i++) v[i] = (uint64_t)c->v[8 + i];
    (g_fns[f].hook ? g_fns[f].hook : g_fns[f].fn)(c);
    for (int i = 0; i < 11; i++) CHECK(c->x[19 + i] == x[i]);
    for (int i = 0; i < 8; i++) CHECK((uint64_t)c->v[8 + i] == v[i]);
    CHECK(c->sp == sp);
}
void guest_call(Cpu *c, uint64_t addr) {
    uint64_t lr = c->x[30];
    c->x[30] = 0, c->pc = addr;
    enter(c, addr);
    c->x[30] = lr;
}
uint64_t game_call(Cpu *c, uint64_t addr, const uint64_t *args, int n) {  // (hook.c)
    GameRegs r;
    game_regs_save(c, &r);
    for (int i = 0; i < n && i < 8; i++) c->x[i] = args[i];
    guest_call(c, addr);
    uint64_t x0 = c->x[0];
    game_regs_restore(c, &r);
    return x0;
}
// A call from a game function (its x19.. hold its own values by now). Arguments: up to 8
#define GO(c, at, ...) go(c, at, (const uint64_t[]){__VA_ARGS__}, (int)(sizeof((const uint64_t[]){__VA_ARGS__}) / 8), 0)
static uint64_t go(Cpu *c, uint32_t at, const uint64_t *args, int n, uint64_t x8) {
    uint64_t keep[31];
    __uint128_t vkeep[8];
    memcpy(keep, c->x, sizeof keep), memcpy(vkeep, c->v + 8, sizeof vkeep);
    junk(c, 0);
    for (int i = 19; i < 30; i++) c->x[i] = (uint64_t)rnd(0xffffff) << 20 | (uint64_t)i;
    for (int i = 8; i < 16; i++) c->v[i] = (__uint128_t)rnd(0xffffff) << 70 | rnd(0xffffff);
    for (int i = 0; i < n; i++) c->x[i] = args[i];
    c->x[8] = x8;
    c->x[30] = 0x7000001234ull;
    c->sp -= 0x40;
    enter(c, MAIN_BASE + at);
    c->sp += 0x40;
    uint64_t x0 = c->x[0];
    memcpy(c->x, keep, sizeof keep), memcpy(c->v + 8, vkeep, sizeof vkeep);
    return x0;
}

// ------------------------------------------------------------------ the screen
static uint64_t g_view, g_state, g_panel, g_window, g_guide, g_text, g_tpl, g_res;
static uint32_t g_bar_calls;
static struct { char title[128], col[3][128], number[64]; int lit, cols, shape, step, moving, row; bool focused; } g_w[14];
static char g_info[1024], g_bar[5][128];
static int g_bar_icon[5], g_game_reset, g_game_change, g_anim, g_anim_last, g_sounds;
static uint64_t g_sound;
static uint64_t g_push_most = ~0ull;
// The list takes the first free one of its 14 row widgets and never needs more than 10; TABS and up are the tab row's
enum { TABS = 12 };
// The arrow beside the selected row: placed late in a frame by where the row is then, only when it is told to
static uint64_t g_arrow;
static int g_arrow_off;     // how far beside its place it is
static bool g_arrow_lost;   // (a test takes the way to it away)
static bool g_menu_over;
static uint64_t g_panes, g_table;  // (what the pane functions work on, the table of names)
static char g_log[4000];           // what was done to the tab row, in order
static void note(const char *fmt, ...) {
    va_list ap;
    size_t n = strlen(g_log);
    va_start(ap, fmt);
    if (n < sizeof g_log - 100) vsnprintf(g_log + n, sizeof g_log - n, fmt, ap);
    va_end(ap);
}

static void narrow(uint64_t buf, char *out) {  // (only what the tests write: up to U+FFFF, and pairs)
    uint64_t t = LD64(buf + 0x58);
    int n = LD16(buf + 0x7a);
    CHECK(n < LD16(buf + 0x78) && LD16(t + 2 * (uint64_t)n) == 0);
    for (int i = 0; i < n; i++) {
        uint32_t ch = LD16(t + 2 * (uint64_t)i);
        CHECK(ch && ch != 0x10);
        if (ch >= 0xd800 && ch < 0xdc00) {
            uint32_t lo = LD16(t + 2 * (uint64_t)++i);
            CHECK(lo >= 0xdc00 && lo < 0xe000);
            ch = 0x10000 + ((ch - 0xd800) << 10) + (lo - 0xdc00);
            *out++ = (char)(0xf0 | ch >> 18), *out++ = (char)(0x80 | (ch >> 12 & 63)), *out++ = (char)(0x80 | (ch >> 6 & 63)), *out++ = (char)(0x80 | (ch & 63));
        } else if (ch < 0x80) *out++ = (char)ch;
        else if (ch < 0x800) *out++ = (char)(0xc0 | ch >> 6), *out++ = (char)(0x80 | (ch & 63));
        else *out++ = (char)(0xe0 | ch >> 12), *out++ = (char)(0x80 | (ch >> 6 & 63)), *out++ = (char)(0x80 | (ch & 63));
    }
    *out = 0;
}
static void put(uint64_t buf, const char *s) {
    uint64_t t = LD64(buf + 0x58);
    int n = 0;
    for (; s[n]; n++) ST16(t + 2 * (uint64_t)n, (unsigned char)s[n]);
    ST16(t + 2 * (uint64_t)n, 0), ST16(buf + 0x7a, n);
}
static uint64_t buffer_new(int cap) {
    uint64_t b = take(0x80);
    ST64(b + 0x58, take(2 * (uint64_t)cap));
    ST16(b + 0x78, cap), ST8(b + 0x7c, 1);
    return b;
}

static uint64_t rows_data(void) { return LD64(LD64(g_view + 0x5b0) + 0xa8); }
static uint32_t rows_count(void) { return LD32(LD64(g_view + 0x5b0) + 0xb0); }

// (the originals of the hooked functions)
static void f_build_list(Cpu *c) {
    uint64_t view = c->x[0], model = take(0x100), at = c->sp - 16;
    ST64(view + 0x5b0, model);
    ST64(model + 0xa8, take(12 * 8)), ST64(model + 0xb8, 12);
    for (uint32_t k = 0; k < 12; k++) { ST64(at, k); GO(c, 0x11329e4, model + 0x88, at); }
    junk(c, 0);
}
static void f_push(Cpu *c) {
    uint64_t v = c->x[0], n = LD64(v + 0x28), cap = LD64(v + 0x30);
    if (n >= g_push_most) { junk(c, 0); return; }
    if (n == cap) {
        uint64_t to = take(cap * 16);
        memcpy((void *)(uintptr_t)to, (void *)(uintptr_t)LD64(v + 0x20), cap * 8);
        ST64(v + 0x20, to), ST64(v + 0x30, cap * 2);
    }
    ST32(LD64(v + 0x20) + 8 * n, LD32(c->x[1])), ST8(LD64(v + 0x20) + 8 * n + 4, LD8(c->x[1] + 4));
    ST64(v + 0x28, n + 1);
    junk(c, 0);
}
static void f_bind(Cpu *c) {
    uint32_t kind = LD32(rows_data() + 8 * c->x[1]), slot = (uint32_t)c->x[3];
    uint64_t view = c->x[0];
    CHECK(slot < 10);
    if (kind > 0xb) { junk(c, 0); return; }
    GO(c, 0x112f804, view, slot, 0x1000 + kind, 0x2000 + kind, 0x3000 + kind);
    GO(c, 0x11302f4, view, kind, slot, LD32(view + 0x5b8) == kind);
    junk(c, 0);
}
static void f_draw(Cpu *c) {
    if ((uint32_t)c->x[1] <= 0xb) GO(c, 0x113116c, c->x[0], 0, 2, c->x[2], c->x[3]);
    junk(c, 0);
}
static void f_event(Cpu *c) {
    uint32_t event = (uint32_t)c->x[2];
    uint64_t r = 0;
    CHECK(c->x[0] == g_state);
    if (event == 2) GO(c, 0x112cd5c, c->x[0], c->x[1]);
    else {
        CHECK((uint32_t)c->x[1] <= 0xb);
        if (event == 3) g_game_reset++;
        else g_game_change++;
        r = 1;
    }
    junk(c, r);
}
static void f_show_info(Cpu *c) {
    uint64_t at = c->sp - 16;
    CHECK(c->x[0] == g_state);
    ST64(at, 0);
    c->sp -= 32;
    go(c, 0x1130c58, (const uint64_t[]){g_view, c->x[1]}, 2, at);
    c->sp += 32;
    narrow(LD64(at), g_info);
    junk(c, 0);
}
static void f_info_text(Cpu *c) {
    CHECK((uint32_t)c->x[1] <= 0xb);  // (it would read past its table)
    char b[64];
    snprintf(b, sizeof b, "game info %d", (int)c->x[1]);
    put(g_res, b);
    ST64(c->x[8], g_res);
    junk(c, 0);
}
static void f_set_text(Cpu *c) {
    char b[64];
    snprintf(b, sizeof b, c->x[1] == 0x20c13d1754d1aa0eull ? "05" : "game %llx", (unsigned long long)c->x[1]);
    CHECK(c->x[1] >> 32 != 0xce05e770);
    uint64_t pane = c->x[2];
    if (LD64(g_view + 0x2c8) == g_text) { put(g_tpl, b); GO(c, 0x273d080, g_text, pane, 10); }
    junk(c, 0);
}
static void f_pad(Cpu *c) { junk(c, 0); }
static void bar_set(int i, int icon, const char *t) { g_bar_icon[i] = icon; snprintf(g_bar[i], sizeof g_bar[i], "%s", t); }
static void f_key_guide(Cpu *c) {
    for (int i = 0; i < 5; i++) bar_set(i, 13, "");
    bar_set(0, 1, "Exit"), bar_set(1, 3, "Defaults");
    GO(c, 0x2714a44, g_guide, 1);
    junk(c, 0);
}
static void f_view_end(Cpu *c) { junk(c, 0); }
static void f_menu(Cpu *c) { junk(c, g_menu_over); }

// (what the hooks call)
static uint64_t pane(int slot, int what) {  // what: 0 title, 1 number, 10 * (column + 1) + colour
    uint64_t n = take(32);
    ST64(n, (uint64_t)slot << 8 | (uint64_t)what);
    return n;
}
static void f_title(Cpu *c) { if (c->x[1] >= TABS) note("title%d ", (int)c->x[1]); GO(c, 0x1130458, c->x[0], c->x[2], pane((int)c->x[1], 0)); junk(c, 0); }
static void f_column(Cpu *c) {
    uint64_t view = c->x[0], col = (uint32_t)c->x[1], slot = c->x[2], label = c->x[3];
    CHECK(col < 3);
    if (slot >= TABS) note("text%d.%d ", (int)slot, (int)col);
    for (int v = 0; v < 3; v++) GO(c, 0x1130458, view, label, pane((int)slot, (int)(col + 1) * 10 + v));
    junk(c, 0);
}
static void shape_set(int slot, uint64_t v0) {
    float f;
    uint32_t bits = (uint32_t)v0;
    memcpy(&f, &bits, 4);
    CHECK(f == 0 || f == 1 || f == 2);
    g_w[slot].shape = (int)f;
    if (slot >= TABS) note("shape%d=%d ", slot, (int)f);
}
static void f_shape(Cpu *c) { shape_set((int)c->x[1], (uint64_t)c->v[0]); junk(c, 0); }
static void f_two(Cpu *c) {
    uint64_t view = c->x[0], slot = (uint32_t)c->x[1], t = c->x[2], l = c->x[3], r = c->x[4];
    GO(c, 0x11305ec, view, slot, t);
    GO(c, 0x1130708, view, 0, slot, l);
    GO(c, 0x1130708, view, 1, slot, r);
    g_w[slot].shape = 0;
    junk(c, 0);
}
static void f_slider(Cpu *c) {
    int slot = (int)c->x[1];
    GO(c, 0x11305ec, c->x[0], slot, c->x[2]);
    g_w[slot].shape = 2;
    junk(c, 0);
}
static void f_light(Cpu *c) {
    int slot = (int)c->x[3];
    g_w[slot].lit = (int)c->x[1], g_w[slot].cols = (int)c->x[2], g_w[slot].focused = c->x[4] & 1;
    if (slot >= TABS) note("light%d=%d ", slot, g_w[slot].lit);
    junk(c, 0);
}
// A slider's handle and coloured bar. The game's animation writes them in every frame, at one of 11 places, until it is stopped
enum { MOVES = 1, MOVES_STEP5 = 2, MOVES_STEP4 = 4 };
static uint64_t pane_named(const char *fmt, ...);
static uint32_t bits32(float f) { uint32_t b; memcpy(&b, &f, 4); return b; }
static void slider_moves(int slot) {
    if (!(g_w[slot].moving & MOVES)) return;
    uint64_t knob = pane_named("pane_L_settings_list_%02d_L_option_slider_00_N_slider_knob_00", slot);
    uint64_t bar = pane_named("pane_L_settings_list_%02d_L_option_slider_00_W_slider_gauge_00", slot);
    int step = g_w[slot].step;
    ST32(knob + 0x30, bits32(61.6f * (float)step - 308)), ST8(knob + 0x58, LD8(knob + 0x58) | 0x10);
    ST32(bar + 0x50, bits32(step ? 62.0f * (float)step : 20)), ST8(bar + 0x59, step ? 255 : 0), ST8(bar + 0x58, LD8(bar + 0x58) | 0x10);
}
static void f_stop_anim(Cpu *c) {
    static const char *const names[] = {"", "_step5", "_step4"};
    const char *s = (const char *)(uintptr_t)LD64(c->x[1] + 8);
    int slot = -1, used = 0, k = 0;
    CHECK(c->x[0] == g_view + 0x180 && LD64(c->x[1] + 16) == strlen(s) && !LD64(c->x[1] + 24));
    CHECK(sscanf(s, "anime_L_settings_list_%2d_L_option_slider_00_control_slider%n", &slot, &used) == 1 && used && slot >= 0 && slot < TABS);
    while (k < 3 && strcmp(s + used, names[k])) k++;
    CHECK(k < 3);
    g_w[slot].moving &= ~(1 << k);
    junk(c, 0);
}
static void f_draw_slider(Cpu *c) {
    int slot = (int)c->x[4];
    CHECK(!(g_w[slot].moving & (MOVES_STEP5 | MOVES_STEP4)));  // (they would go on writing the handle)
    CHECK(c->x[2] == 0 && c->x[3] == 10 && c->x[1] <= 10);
    g_w[slot].step = (int)c->x[1], g_w[slot].focused = c->x[5] & 1, g_w[slot].moving |= MOVES;
    GO(c, 0x1130458, c->x[0], 0x20c13d1754d1aa0e, pane(slot, 1));
    junk(c, 0);
}
static void f_show_text(Cpu *c) {
    CHECK(c->x[0] == g_text && c->x[2] == 10);
    int slot = (int)(LD64(c->x[1]) >> 8), what = (int)(LD64(c->x[1]) & 255), n = LD16(g_tpl + 0x7a);
    CHECK(slot < 14);
    CHECK(n <= (what == 0 ? 41 : what == 1 ? 12 : slot >= TABS ? 13 : 33));
    char *to = what == 0 ? g_w[slot].title : what == 1 ? g_w[slot].number : g_w[slot].col[what / 10 - 1];
    narrow(g_tpl, to);
    junk(c, 0);
}
static void f_no_anim(Cpu *c) { CHECK(c->x[0] == g_view); junk(c, !g_anim); }
static void f_animate(Cpu *c) { CHECK(!g_anim); g_anim = 3, g_anim_last = (int)c->x[1]; junk(c, 0); }
static void f_find_panel(Cpu *c) { CHECK(c->x[0] == g_view + 0x180 && LD64(c->x[1]) == 0x801e693dd9658f72ull); junk(c, g_panel); }
static void f_find_guide(Cpu *c) { CHECK(c->x[0] == g_view + 0x180 && LD64(c->x[1]) == 0xe2c06acab97c29c2ull); junk(c, g_guide); }
static void f_scroll(Cpu *c) { ST32(c->x[0] + 0x914, c->x[1]); junk(c, 0); }
static void f_cursor(Cpu *c) { ST32(c->x[0] + 0x910, c->x[1]); CHECK(!(c->x[2] & 1)); junk(c, 0); }
static int slot_of(int row) {
    for (int i = 0; row >= 0 && i < TABS; i++) if (g_w[i].row == row) return i;
    return -1;
}
static int slot_take(int row) {  // those that went out of sight are given back first
    int first = (int)LD32(g_window + 0x10), i = 0;
    for (int k = 0; k < TABS; k++) if (g_w[k].row < first || g_w[k].row >= first + (int)LD32(g_window + 0x24)) g_w[k].row = -1;
    if (slot_of(row) >= 0) return slot_of(row);
    while (g_w[i].row >= 0) i++;
    CHECK(i < 10);
    return i;
}
static void row_in(Cpu *c, int row) {
    int slot = slot_take(row);
    GO(c, 0x112f108, g_view, row, 0, slot);
    g_w[slot].row = row;
}
static void select_row(Cpu *c, uint32_t row, uint32_t first) {  // the cursor to a row: as the panel and the screen do
    if (row + first >= rows_count()) return;
    ST32(g_window + 0x14, row), ST32(g_window + 0x10, first), ST8(g_arrow + 0x211, 1);
    int now = (int)(row + first), slot = slot_of(now), old = (int)LD32(g_view + 0x5bc);
    uint32_t kind = LD32(g_view + 0x5b8);
    CHECK(slot >= 0);
    if (kind != 12 && old != -1 && old != now && slot_of(old) >= 0) GO(c, 0x11302f4, g_view, kind, slot_of(old), 0);
    kind = LD32(rows_data() + 8 * (uint64_t)now);
    if (kind != LD32(g_view + 0x5b8)) {
        ST32(g_view + 0x5b8, kind);
        if (LD64(g_view + 0x5c0)) GO(c, 0x112c700, LD64(g_view + 0x5e0), kind, 2);
        GO(c, 0x11302f4, g_view, kind, slot, 1);
    }
    ST32(g_view + 0x5bc, now);
}
static void bind_visible(Cpu *c) {
    for (int r = (int)LD32(g_window + 0x10), i = 0; i < (int)LD32(g_window + 0x24) && r < (int)rows_count(); i++, r++)
        row_in(c, r);
}
static void f_panel_build(Cpu *c) {
    CHECK(c->x[0] == g_panel);
    CHECK(rows_count() > 0);  // (nobody looked at what the game does with an empty list)
    CHECK(LD32(g_view + 0x5b8) == 12 && LD32(g_view + 0x5bc) == 0xffffffff);
    ST32(g_window + 8, rows_count());
    ST32(g_window + 0x14, LD32(g_panel + 0x910)), ST32(g_window + 0x10, LD32(g_panel + 0x914));
    int first = (int)LD32(g_window + 0x10), most = (int)rows_count() - (int)LD32(g_window + 0x24);
    CHECK(first >= 0 && first <= (most > 0 ? most : 0) && LD32(g_window + 0x14) < LD32(g_window + 0x24));
    for (int i = 0; i < TABS; i++) memset(&g_w[i], 0, sizeof g_w[i]), g_w[i].row = -1;
    bind_visible(c);
    select_row(c, LD32(g_window + 0x14), LD32(g_window + 0x10));
    junk(c, 0);
}
static void f_refresh(Cpu *c) { CHECK(c->x[0] == g_panel); bind_visible(c); junk(c, 0); }
static void f_guide_entry(Cpu *c) {
    int i = (int)c->x[1];
    CHECK(c->x[0] == g_guide && i == 2 && LD16(LD64(c->x[3]) + 0x7a) <= 32);
    g_bar_icon[i] = (int)c->x[2];
    narrow(LD64(c->x[3]), g_bar[i]);
    junk(c, 0);
}
static void f_guide_show(Cpu *c) { CHECK(c->x[1] == 1); g_bar_calls++; junk(c, 0); }
static void f_sound(Cpu *c) { g_sound = LD64(c->x[0]), g_sounds++; CHECK(LD64(c->x[0] + 8) - MAIN_BASE < 0x4000000 && !LD64(c->x[0] + 24)); junk(c, 1); }

// The panes: a table of name hashes, and like the game's functions these don't cope with a name that isn't in it
static uint64_t fnv(const char *s) {
    uint64_t h = 0xcbf29ce484222645ull;
    for (; *s; s++) h = (h ^ (uint8_t)*s) * 0x100000001b3ull;
    return h;
}
static uint64_t pane_entry(uint64_t hash) {
    for (uint64_t i = 0, n = LD64(g_text + 0x150); i < n; i++) if (LD64(g_table + 0x30 * i) == hash) return g_table + 0x30 * i;
    return 0;
}
static uint64_t pane_named(const char *fmt, ...) {
    char b[96];
    va_list ap;
    va_start(ap, fmt), vsnprintf(b, sizeof b, fmt, ap), va_end(ap);
    uint64_t e = pane_entry(fnv(b));
    CHECK(e);
    return LD64(e + 0x20);
}
static void pane_new(const char *name, uint64_t parent) {
    uint64_t n = LD64(g_text + 0x150), pane = take(0xd8);
    ST64(g_table + 0x30 * n, fnv(name)), ST64(g_table + 0x30 * n + 0x20, pane);
    ST64(g_text + 0x150, n + 1);
    ST64(pane + 0x18, parent), ST8(pane + 0x58, 1);
}
static void panes_new(void) {
    static const char *const parts[] = {"_W_base_00", "_W_heading_00", "_W_heading_ds_00", "_T_heading_00",
                                        "_L_option_slider_00_N_slider_knob_00", "_L_option_slider_00_W_slider_gauge_00"};
    char b[96];
    g_panes = take(0x60), g_table = take(0x30 * 112);
    ST64(g_panes + 0x58, g_text), ST64(g_text + 0x148, g_table), ST64(g_panel + 0xe8, g_panes);
    pane_new("pane_S_scissor_00", take(0xd8)), pane_new("pane_N_wacl_00", take(0xd8));
    for (int i = 0; i < 14; i++) {
        snprintf(b, sizeof b, "pane_L_settings_list_%02d", i);
        pane_new(b, pane_named("pane_S_scissor_00"));
        uint64_t row = pane_named("%s", b);
        ST8(row + 0x58, 0);  // (a widget without a row isn't seen)
        for (int k = 0; k < 6; k++) snprintf(b, sizeof b, "pane_L_settings_list_%02d%s", i, parts[k]), pane_new(b, row);
    }
}
static uint64_t pane_arg(uint64_t name, char *out) {
    const char *s = (const char *)(uintptr_t)LD64(name + 8);
    CHECK(LD64(name) == fnv(s) && LD64(name + 16) == strlen(s) && !LD64(name + 24));
    snprintf(out, 60, "%s", !strncmp(s, "pane_L_settings_list_", 21) ? s + 21 : s);
    return pane_named("%s", s);
}
static void f_pane_parent(Cpu *c) {
    char a[60], b[60];
    uint64_t parent = pane_arg(c->x[1], a), pane = pane_arg(c->x[2], b);
    CHECK(c->x[0] == g_panes && LD64(pane + 0x18));
    ST64(pane + 0x18, parent);
    note("%s>%s ", b, a);
    junk(c, 0);
}
static float f32(uint64_t at) { float f; uint32_t b = LD32(at); memcpy(&f, &b, 4); return f; }
static void f_pane_place(Cpu *c) {
    char a[60];
    uint64_t pane = pane_arg(c->x[1], a);
    CHECK(c->x[0] == g_panes);
    ST32(pane + 0x30, LD32(c->x[2])), ST32(pane + 0x34, LD32(c->x[2] + 4));
    note("%s@%g,%g ", a, f32(pane + 0x30), f32(pane + 0x34));
    junk(c, 0);
}
static void f_pane_visible(Cpu *c) {
    char a[60];
    uint64_t pane = pane_arg(c->x[1], a);
    CHECK(c->x[0] == g_panes);
    ST8(pane + 0x58, (LD8(pane + 0x58) & ~1) | (c->x[2] & 1));
    note("%s%s ", c->x[2] & 1 ? "+" : "-", a);
    junk(c, 0);
}

#define FNS(X) X(112eaa4, f_build_list) X(112f108, f_bind) X(11302f4, f_draw) X(112c700, f_event) X(1130c58, f_info_text) \
    X(1130458, f_set_text) X(112effc, f_pad) X(1131898, f_key_guide) X(1131b60, f_view_end) X(26f8de0, f_menu) X(11329e4, f_push) \
    X(11305ec, f_title) X(1130708, f_column) X(1130a04, f_shape) X(112f804, f_two) X(112fa4c, f_slider) X(113116c, f_light) \
    X(1131270, f_draw_slider) X(112cd5c, f_show_info) X(273d080, f_show_text) X(112f074, f_no_anim) X(c7331c, f_animate) \
    X(c2ee24, f_find_panel) X(271e390, f_scroll) X(271e380, f_cursor) X(271857c, f_panel_build) X(271a2d0, f_refresh) \
    X(c6adf4, f_find_guide) X(2714858, f_guide_entry) X(2714a44, f_guide_show) X(27354b0, f_sound) \
    X(2745e8c, f_pane_parent) X(2744e80, f_pane_place) X(2745270, f_pane_visible) X(c2e2d0, f_stop_anim)
#define ROW(at_, fn_) {.at = 0x##at_, .fn = fn_},
static Fn g_fns[NFNS] = {FNS(ROW)};
static int fn_find(uint64_t addr) {
    for (int i = 0; i < NFNS; i++) if (addr == MAIN_BASE + g_fns[i].at) return i;
    return -1;
}
static int calls(uint32_t at) { return g_fns[fn_find(MAIN_BASE + at)].calls; }
static int pane_calls(void) { return calls(0x2745e8c) + calls(0x2744e80) + calls(0x2745270); }

static void hooks_install(int leave_out) {
    const GameHookEntry *a = __start_game_hooks, *z = __stop_game_hooks;
    __asm__("" : "+r"(a), "+r"(z));
    int n = 0;
    for (; a < z; a++) {
        if (!a->fn) continue;
        int f = fn_find(a->addr);
        CHECK(f >= 0 && f < 10);
        bool in = n++ != leave_out;
        g_fns[f].hook = in ? a->fn : NULL;
        *a->original = in ? g_fns[f].fn : NULL;
    }
    CHECK(n == 10);
}

// ------------------------------------------------------------------ the player
static Cpu g_cpu;
static void open_screen(void) {
    Cpu *c = &g_cpu;
    g_brk = ARENA;
    g_anim = 0, g_info[0] = 0, g_sounds = 0, g_game_reset = g_game_change = 0;
    memset(g_w, 0, sizeof g_w), g_log[0] = 0;
    for (int i = 0; i < TABS; i++) g_w[i].row = -1;
    c->sp = ARENA + ARENA_SIZE;
    g_view = take(0x650), g_state = take(0xb0), g_panel = take(0xa00), g_window = take(0x40), g_guide = take(0x600), g_text = take(0x200);
    g_arrow = take(0x248), g_arrow_off = 0, g_arrow_lost = false, g_menu_over = false;
    ST64(g_arrow, MAIN_BASE + 0x416dde8), ST64(g_panel + 0x880, g_arrow);
    g_tpl = buffer_new(0x400), g_res = buffer_new(0x400);
    ST64(g_text + 0x1c0, g_tpl), ST64(g_text + 0x1c8, g_res);
    ST64(g_view + 0x2c8, g_text), ST32(g_view + 0x5b8, 12), ST32(g_view + 0x5bc, 0xffffffffu);
    ST64(g_state + 0x90, g_view);
    ST64(g_panel + 0x8b0, g_window), ST8(g_panel + 0x918, 1), ST32(g_window + 0x20, 1), ST32(g_window + 0x24, 9);
    for (int i = 0; i < 5; i++) ST64(g_guide + 0x498 + 0x30 * i, buffer_new(33));
    panes_new();
}
static void open_rest(void) {
    Cpu *c = &g_cpu;
    if (LD64(g_view + 0x5b0)) {
        ST32(g_window + 8, rows_count());
        bind_visible(c);
        if (rows_count()) select_row(c, 0, 0);
    }
    GO(c, 0x1131898, g_view);
    ST64(g_view + 0x5e0, g_state), ST64(g_view + 0x5e8, MAIN_BASE + 0x112c700), ST64(g_view + 0x5c0, MAIN_BASE + 0x112de54);
    ST32(g_view + 0x5b8, 0);
    GO(c, 0x112c700, g_state, 0, 2);
}
static void open_it(void) { open_screen(); GO(&g_cpu, 0x112eaa4, g_view); open_rest(); }
static void close_it(void) { GO(&g_cpu, 0x1131b60, g_view); }

enum { A = 1, X = 4, ZL = 0x100, ZR = 0x200, B = 2, Y = 8, UP = 0x1000, DOWN = 0x2000, LEFT = 0x4000, RIGHT = 0x8000 };
static void pass(int b) {  // one input pass: the screen's own buttons, then the pad function
    Cpu *c = &g_cpu;
    uint64_t pad = take(0xc0), kind = LD32(g_view + 0x5b8);
    if (g_anim) g_anim--;
    if (b & (UP | DOWN)) {
        int row = (int)LD32(g_window + 0x14), first = (int)LD32(g_window + 0x10), vis = (int)LD32(g_window + 0x24), was = first;
        if (b & DOWN && row + first + 1 < (int)rows_count()) { if (row + 1 < vis) row++; else first++; }
        if (b & UP && row + first > 0) { if (row) row--; else first--; }
        ST32(g_window + 0x10, first);
        if (first != was) {  // the row that came into view
            row_in(c, first > was ? first + vis - 1 : first);
        }
        select_row(c, (uint32_t)row, (uint32_t)first);
    }
    if (b & (LEFT | RIGHT) && GO(c, 0x112c700, g_state, kind, b & RIGHT ? 1 : 0) & 1) {
        int slot = slot_of((int)(LD32(g_window + 0x10) + LD32(g_window + 0x14)));
        GO(c, 0x11302f4, g_view, LD32(g_view + 0x5b8), slot, 1);
        g_sounds++, g_sound = 1;
    }
    if (b & Y) { GO(c, 0x112c700, g_state, kind, 3); bind_visible(c); }
    if (b & B) ST8(g_view + 0x640, 1);
    ST64(pad + 0xa8, (uint64_t)(b & 0xf05) | (b & A ? 0x200000000ull : 0) | (b & B ? 0x400000000ull : 0) | (b & Y ? 0x100000000ull : 0));
    CHECK(GO(c, 0x112effc, g_view, pad) == 0);
    for (int i = 0; i < TABS; i++) slider_moves(i);
    if (LD8(g_arrow + 0x211)) ST8(g_arrow + 0x211, 0), g_arrow_off = g_anim_last == 2 ? g_anim : -g_anim;
    CHECK(g_anim || !g_arrow_off || g_arrow_lost || LD8(g_view + 0x640));  // (right once the page stands still)
}
static void idle(int n) { while (n--) pass(0); }
static void tap(int b) { pass(b); idle(3); }

static void screen_dump(void) {
    fprintf(stderr, "%s \"%s\"\n", g_bar_icon[2] == 2 ? "X" : "-", g_bar[2]);
    for (int i = 0; g_window && LD64(g_view + 0x5b0) && i < (int)LD32(g_window + 0x24); i++) {
        int s = slot_of((int)LD32(g_window + 0x10) + i);
        if (s >= 0) fprintf(stderr, "%s %s: \"%s\" \"%s\" \"%s\" shape %d lit %d/%d step %d \"%s\"\n", g_w[s].focused ? ">" : " ",
                            g_w[s].title, g_w[s].col[0], g_w[s].col[1], g_w[s].col[2], g_w[s].shape, g_w[s].lit, g_w[s].cols, g_w[s].step, g_w[s].number);
    }
    fprintf(stderr, "[%s]\ntab row: %s\n", g_info, g_log);
}
static int cursor(void) { return (int)(LD32(g_window + 0x10) + LD32(g_window + 0x14)); }
// Where a slider's handle is, in percent of its way; the coloured bar must end there too
static float handle(int slot) {
    uint64_t knob = pane_named("pane_L_settings_list_%02d_L_option_slider_00_N_slider_knob_00", slot);
    uint64_t bar = pane_named("pane_L_settings_list_%02d_L_option_slider_00_W_slider_gauge_00", slot);
    float at = 100 * (f32(knob + 0x30) / 616 + 0.5f), width = f32(bar + 0x50);
    CHECK(fabsf(width - fmaxf(6.2f * at, 20)) < 0.01f && LD8(bar + 0x59) == (at > 0.001f ? 255 : 0));
    CHECK(LD8(knob + 0x58) & 0x10 && LD8(bar + 0x58) & 0x10);
    return roundf(at * 100) / 100;
}
static void shows(int line, int row, const char *title, const char *want) {
    int s = slot_of(row);
    char b[600] = "?";
    if (s >= 0) {
        if (g_w[s].shape == 2) snprintf(b, sizeof b, "%s", g_w[s].number), slider_moves(s), snprintf(b + strlen(b), 20, " @%g", handle(s));
        else {
            b[0] = 0;
            for (int i = 0; i < (g_w[s].shape ? 3 : 2); i++)
                snprintf(b + strlen(b), sizeof b - strlen(b), g_w[s].lit == i ? "%s[%s]" : "%s%s", i ? "|" : "", g_w[s].col[i]);
            if (g_w[s].cols != (g_w[s].shape ? 3 : 2)) strcat(b, " columns?");
        }
        bool off = !g_w[s].shape && g_w[s].lit == 2;
        if (!off && g_w[s].focused != (row == cursor())) strcat(b, " focus?");
    }
    if (s < 0 || strcmp(g_w[s].title, title) || strcmp(b, want)) {
        fprintf(stderr, "line %d: row %d is \"%s\" %s, not \"%s\" %s\n", line, row, s < 0 ? "" : g_w[s].title, b, title, want);
        screen_dump();
        exit(1);
    }
}
#define SHOWS(row, title, want) shows(__LINE__, row, title, want)
#define INFO(want) SAME(g_info, want)

// The tab row as it is seen: its boxes with the lit one in brackets. "": not there
static const char *tab_row(void) {
    static char b[600];
    const char *e = getenv("CEUS_OPTIONS_TABS");
    int boxes = 0, named = 0;
    float left = 0;
    b[0] = 0;
    for (int s = TABS; s < 14; s++) {
        uint64_t pane = pane_named("pane_L_settings_list_%02d", s);
        if (!(LD8(pane + 0x58) & 1)) continue;
        CHECK(LD64(pane + 0x18) == pane_named("pane_N_wacl_00") && f32(pane + 0x34) == (e ? strtof(e, NULL) : 434));
        CHECK(!(LD8(pane_named("pane_L_settings_list_%02d_W_base_00", s) + 0x58) & 1) && !g_w[s].title[0]);
        CHECK(!(LD8(pane_named("pane_L_settings_list_%02d_W_heading_00", s) + 0x58) & 1));
        CHECK(!(LD8(pane_named("pane_L_settings_list_%02d_W_heading_ds_00", s) + 0x58) & 1));
        CHECK(g_w[s].shape == 1 && g_w[s].cols == 3 && g_w[s].focused);
        if (!boxes) left = f32(pane + 0x30) - 35;
        CHECK(fabsf(f32(pane + 0x30) - 35 - left - 257.5f * (float)boxes) < 0.01f);  // (one even row)
        for (int i = 0; i < 3; i++, boxes++) {
            if (g_w[s].col[i][0]) CHECK(named == boxes), named++;  // (the empty ones last)
            snprintf(b + strlen(b), sizeof b - strlen(b), g_w[s].lit == i ? "%s[%s]" : "%s%s", boxes ? "|" : "", g_w[s].col[i]);
        }
    }
    if (boxes) {
        CHECK(fabsf(left + 257.5f * (float)(named - 1) / 2) < 0.01f);  // (in the middle)
        for (size_t n = strlen(b); n && b[n - 1] == '|';) b[--n] = 0;
    }
    return b;
}
#define TAB_ROW(want) SAME(tab_row(), want)
// ... and as it should be, from the registry and the page the key guide says. (Names in ASCII)
static void tab_row_check(int line) {
    char names[64][140] = {"Settings"}, want[600] = "";
    CeusSettingTabInfo t;
    int n = 1, page = g_bar_icon[2] == 2 ? atoi(strrchr(g_bar[2], ' ') + 1) - 1 : 0;
    for (int i = 0; ceus_settings_tab_info(i, &t); i++) {
        CeusSettingInfo e;
        bool any = false;
        for (int k = 0; ceus_settings_entry_info(t.id, k, &e); k++) any |= e.visible;
        if (any) strcpy(names[n++], t.title);
    }
    int first = page < 3 || n <= 6 ? 0 : page - 2 < n - 6 ? page - 2 : n - 6;
    for (int i = first; n > 1 && i < n && i < first + 6; i++) {
        bool before = i == first && i, after = i == first + 5 && i < n - 1;
        size_t room = 13 - 2 * (size_t)(before + after);
        if (strlen(names[i]) > room) {
            size_t k = room - 1;
            while (names[i][k - 1] == ' ') k--;
            strcpy(names[i] + k, "\xe2\x80\xa6");
        }
        snprintf(want + strlen(want), sizeof want - strlen(want), "%s%s%s%s%s%s", i > first ? "|" : "", i == page ? "[" : "",
                 before ? "< " : "", names[i], after ? " >" : "", i == page ? "]" : "");
    }
    if (strcmp(tab_row(), want)) failed(line, tab_row(), want);
}
#define BAR(want) (SAME(g_bar_icon[2] == 2 ? g_bar[2] : "(nothing on X)", want), tab_row_check(__LINE__))
static void game_page(void) {  // the game's list, whole and unchanged
    CHECK(rows_count() == 12);
    for (uint32_t i = 0; i < 12; i++) CHECK(LD64(rows_data() + 8 * i) == i);
    for (int r = (int)LD32(g_window + 0x10); slot_of(r) >= 0; r++) {
        char b[32], v[80];
        snprintf(b, sizeof b, "game %x", 0x1000 + r), snprintf(v, sizeof v, "[game %x]|game %x", 0x2000 + r, 0x3000 + r);
        SHOWS(r, b, v);
    }
}

// ------------------------------------------------------------------ the mods
#define ADD(...) do { int e_ = ceus_settings_add(&(CeusSetting){.size = sizeof(CeusSetting), __VA_ARGS__}); CHECK(!e_); } while (0)
#define N(a) ((int)(sizeof(a) / sizeof *(a)))
static bool is_on(void *id) { return ceus_settings_get(id) != 0; }
static bool is_off(void *id) { return !is_on(id); }
static int g_runs;
static void run(const char *id, double v, void *u) { g_runs++; }
static void remove_self(const char *id, double v, void *u) { ceus_settings_remove_all("mod"); }
static const char *const k_two[] = {"Near", "Far"}, *const k_three[] = {"Low", "Mid", "High"},
                  *const k_long[] = {"The first of them", "The second of them", "The third of them"},
                  *const k_many[] = {"Zero", "One", "Two", "Three", "Four", "Five", "Six", "Seven"};

static void add_mod(void) {
    ceus_settings_add_tab("mod", "My mod");
    ADD(.id = "mod.on", .label = "Toggle", .type = CEUS_SETTING_TOGGLE, .default_value = 1, .description = "A toggle.");
    ADD(.id = "mod.two", .label = "Two", .type = CEUS_SETTING_CHOICE, .choices = k_two, .choice_count = 2);
    ADD(.id = "mod.three", .label = "Three", .type = CEUS_SETTING_CHOICE, .choices = k_three, .choice_count = 3, .default_value = 2);
    ADD(.id = "mod.long", .label = "Long", .type = CEUS_SETTING_CHOICE, .choices = k_long, .choice_count = 3);
    ADD(.id = "mod.many", .label = "Many", .type = CEUS_SETTING_CHOICE, .choices = k_many, .choice_count = 8, .default_value = 2);
    ADD(.id = "mod.speed", .label = "Speed", .type = CEUS_SETTING_SLIDER, .min = 0, .max = 200, .step = 25, .format = "%d%%", .default_value = 100);
    ADD(.id = "mod.run", .label = "Run", .type = CEUS_SETTING_ACTION, .on_change = run);
    ADD(.id = "mod.sure", .label = "Sure?", .type = CEUS_SETTING_ACTION, .on_change = run, .flags = CEUS_SETTING_CONFIRM);
    ADD(.id = "mod.grey", .label = "Grey", .type = CEUS_SETTING_CHOICE, .choices = k_many, .choice_count = 8, .enabled = is_on, .user = "mod.on",
        .description = "Needs the toggle.");
    ADD(.id = "mod.later", .label = "Later", .type = CEUS_SETTING_TOGGLE, .flags = CEUS_SETTING_RESTART, .description = "Something big.");
}

static void test_rows(void) {
    add_mod();
    ADD(.id = "one.only", .tab = "one", .label = "Farbe \xc3\xa4\xe2\x82\xac\xf0\x9f\x8e\xae\x10", .type = CEUS_SETTING_TOGGLE);
    open_it();
    game_page();
    BAR("Settings 1/3");
    INFO("game info 0");
    tap(X);
    BAR("My mod 2/3");
    CHECK(rows_count() == 10 && cursor() == 0 && g_anim_last == 2 && g_sound == 0x99ec3ab313e9662eull && g_sounds == 1);
    INFO("A toggle.");
    SHOWS(0, "Toggle", "[game b7716ff893a1adf9]|game b7716cf893a1a8e0");
    SHOWS(1, "Two", "[Near]|Far");
    SHOWS(2, "Three", "Low|Mid|[High]");
    SHOWS(3, "Long", "[The first of them]|1 / 3");
    SHOWS(4, "Many", "[Two]|3 / 8");
    SHOWS(5, "Speed", "100% @50");
    SHOWS(6, "Run", "[Press A]|");
    SHOWS(7, "Sure?", "[Press A]|");
    SHOWS(8, "Grey", "[Zero]|1 / 8");

    // toggle: On is on the left. The entry that needs it follows in the same pass
    pass(LEFT);
    CHECK(g_sounds == 1);
    pass(RIGHT);
    CHECK(g_sounds == 2 && ceus_settings_get("mod.on") == 0);
    SHOWS(0, "Toggle", "game b7716ff893a1adf9|[game b7716cf893a1a8e0]");
    SHOWS(8, "Grey", "Zero|");
    tap(A);
    CHECK(ceus_settings_get("mod.on") == 1 && g_sound == 0xa0f0ad69ba672bccull);
    SHOWS(0, "Toggle", "[game b7716ff893a1adf9]|game b7716cf893a1a8e0");
    SHOWS(8, "Grey", "[Zero]|1 / 8");
    pass(RIGHT);

    tap(DOWN), pass(RIGHT);
    SHOWS(1, "Two", "Near|[Far]");
    int n = g_sounds;
    pass(RIGHT);  // (at its end: no sound)
    CHECK(g_sounds == n);
    tap(DOWN), pass(LEFT);
    SHOWS(2, "Three", "Low|[Mid]|High");
    tap(DOWN), pass(RIGHT);
    SHOWS(3, "Long", "[The second of them]|2 / 3");
    tap(DOWN);
    for (int i = 0; i < 9; i++) pass(RIGHT);
    SHOWS(4, "Many", "[Seven]|8 / 8");
    tap(A);  // (the confirm button goes round)
    SHOWS(4, "Many", "[Zero]|1 / 8");
    tap(DOWN), pass(RIGHT);
    SHOWS(5, "Speed", "125% @62.5");
    for (int i = 0; i < 9; i++) pass(LEFT);
    SHOWS(5, "Speed", "0% @0");
    n = g_sounds;
    pass(LEFT), tap(A);
    CHECK(g_sounds == n);
    tap(DOWN), pass(LEFT), pass(RIGHT);
    CHECK(g_runs == 0 && g_sounds == n);
    tap(A);
    CHECK(g_runs == 1 && g_sound == 0xc1a949029450238full);
    tap(DOWN), tap(A);
    SHOWS(7, "Sure?", "[Press again]|");
    CHECK(g_runs == 1);
    tap(UP);
    pass(LEFT);  // (another entry's button disarms it)
    idle(16);
    SHOWS(7, "Sure?", "[Press A]|");
    tap(DOWN), tap(A), tap(A);
    CHECK(g_runs == 2);
    SHOWS(7, "Sure?", "[Press A]|");
    tap(DOWN);
    SHOWS(8, "Grey", "Zero|");  // (the toggle is off)
    INFO("Needs the toggle. Not available right now.");
    n = g_sounds;
    pass(LEFT), pass(RIGHT), tap(A);
    CHECK(g_sounds == n && ceus_settings_get("mod.grey") == 0);
    ceus_settings_set("mod.on", 1);  // (changed elsewhere)
    idle(16);
    SHOWS(8, "Grey", "[Zero]|1 / 8");
    INFO("Needs the toggle.");
    tap(DOWN);
    CHECK(cursor() == 9 && LD32(g_window + 0x10) == 1);
    SHOWS(9, "Later (restart)", "game b7716ff893a1adf9|[game b7716cf893a1a8e0]");
    INFO("Something big.");
    tap(A);
    SHOWS(9, "Later (restart)", "[game b7716ff893a1adf9]|game b7716cf893a1a8e0");
    INFO("Something big. Restart the game to use this.");
    g_pt = true;
    GO(&g_cpu, 0x112cd5c, g_state, LD32(g_view + 0x5b8));
    INFO("Something big. Reinicie o jogo para usar isso.");
    g_pt = false;
    tap(A);
    INFO("Something big.");

    tap(ZR);
    BAR("One 3/3");
    CHECK(rows_count() == 1);
    SHOWS(0, "Farbe \xc3\xa4\xe2\x82\xac\xf0\x9f\x8e\xae ", "game b7716ff893a1adf9|[game b7716cf893a1a8e0]");
    INFO("");
    pass(LEFT);
    SHOWS(0, "Farbe \xc3\xa4\xe2\x82\xac\xf0\x9f\x8e\xae ", "[game b7716ff893a1adf9]|game b7716cf893a1a8e0");
    CHECK(!g_game_change && !g_game_reset);
}

static void test_pages(void) {
    add_mod();
    ADD(.id = "one.only", .tab = "one", .type = CEUS_SETTING_TOGGLE);
    ADD(.id = "hid.a", .label = "Never", .type = CEUS_SETTING_TOGGLE, .visible = is_on, .user = "nothing");
    ceus_settings_add_tab("empty", "Empty");
    ceus_settings_add_tab("big", "A tab with a name that does not fit in there");
    static char names[30][16];
    for (int i = 0; i < 30; i++) {
        snprintf(names[i], sizeof names[i], "big.%d", i);
        ADD(.id = names[i], .type = CEUS_SETTING_SLIDER, .min = 0, .max = 1, .format = "%.2f");
    }
    open_it();
    tap(DOWN), tap(DOWN);
    pass(RIGHT);
    CHECK(g_game_change == 1);
    tap(ZL);  // round to the last one
    CHECK(rows_count() == 30 && g_anim_last == 3);
    BAR("A tab with a name that does\xe2\x80\xa6 4/4");
    for (int i = 0; i < 40; i++) pass(DOWN);
    CHECK(cursor() == 29 && LD32(g_window + 0x10) == 21);
    for (int r = 21; r < 30; r++) SHOWS(r, names[r], "0.00 @0");
    for (int i = 0; i < 25; i++) pass(UP);
    SHOWS(4, "big.4", "0.00 @0");
    tap(X);  // round to the first
    CHECK(cursor() == 0 && LD32(g_window + 0x10) == 0);
    game_page();
    BAR("Settings 1/4");
    INFO("game info 0");
    tap(ZL), BAR("A tab with a name that does\xe2\x80\xa6 4/4");
    tap(ZL), BAR("One 3/4");
    tap(ZL), BAR("My mod 2/4");
    tap(ZL), game_page();

    // the arrow beside the row goes with the page; one that isn't what we know isn't touched
    pass(X), CHECK(g_anim == 3 && g_arrow_off == 3), pass(0), CHECK(g_arrow_off == 2), pass(0), pass(0), CHECK(!g_arrow_off);
    pass(ZL), CHECK(g_arrow_off == -3), idle(3), CHECK(!g_arrow_off);
    uint64_t other = take(0x248);
    g_arrow_lost = true;
    static const uint64_t ways[] = {0, 0x1234, 1, 2};
    for (int i = 0; i < N(ways); i++) {
        ST64(g_panel + 0x880, ways[i] == 1 ? other : ways[i] == 2 ? GUEST_HI - 0x100 : ways[i]);
        tap(X), BAR("My mod 2/4"), tap(ZL), game_page();
    }
    for (uint64_t i = 0; i < 0x248; i += 8) CHECK(!LD64(other + i));
    ST64(g_panel + 0x880, g_arrow), tap(X), tap(ZL), CHECK(!g_arrow_off), g_arrow_lost = false;

    // a press during the slide counts once, after it
    pass(X);
    pass(X), pass(X);
    BAR("My mod 2/4");
    idle(1);
    BAR("One 3/4");
    idle(8);
    BAR("One 3/4");
    // not before the screen is open, nor when it closes
    tap(ZL), tap(ZL);
    ST64(g_view + 0x5c0, 0), tap(X), game_page();
    ST64(g_view + 0x5c0, 1);
    pass(B), tap(X), game_page();
    close_it();

    open_it();
    tap(X);
    int builds = calls(0x271857c), refreshed = calls(0x271a2d0), bar = (int)g_bar_calls;
    g_log[0] = 0;
    idle(200);
    CHECK(!g_log[0] && calls(0x271857c) == builds && calls(0x271a2d0) == refreshed && (int)g_bar_calls == bar);  // (nothing changed: nothing done)
    close_it();
    pass(X);  // (a view we no longer know)
    open_it();  // opened again: at the start
    game_page(), BAR("Settings 1/4");
    tap(X), CHECK(rows_count() == 10);
    resets_run();  // an in-place reboot in the middle of it: nothing of it is known any more
    builds = calls(0x271857c);
    tap(X), CHECK(calls(0x271857c) == builds);
    open_it();
    game_page(), BAR("Settings 1/4");
    tap(X), CHECK(rows_count() == 10);
    open_it();  // (the old view's end comes after the new one's start)
    uint64_t now = g_view;
    GO(&g_cpu, 0x1131b60, now + 0x10000);
    tap(X), CHECK(rows_count() == 10);
}

static void info_of(const char *text, unsigned flags, const char *want, int line) {
    ceus_settings_remove("info.x");
    ADD(.id = "info.x", .type = CEUS_SETTING_TOGGLE, .description = text, .flags = flags);
    if (flags & CEUS_SETTING_RESTART) ceus_settings_set("info.x", !ceus_settings_get("info.x"));  // trigger restart_pending
    idle(1);
    pass(X), idle(3);
    if (strcmp(g_info, want)) { fprintf(stderr, "line %d: [%s]\nnot   [%s]\n", line, g_info, want); exit(1); }
    int lines = 1, col = 0;
    for (const char *p = g_info; *p; p++) {
        if (*p == '\n') lines++, col = 0;
        else if ((*p & 0xc0) != 0x80) col += (unsigned char)*p >= 0xe3 ? 2 : 1;
        CHECK(col <= 49 && lines <= 2);
    }
    pass(X), idle(3);
    game_page();
}
#define EXPECT(text, flags, want) info_of(text, flags, want, __LINE__)
static void test_info(void) {
    ADD(.id = "info.x", .type = CEUS_SETTING_TOGGLE);
    open_it();
    EXPECT("Short.", 0, "Short.");
    EXPECT("", 0, "");
    EXPECT("", CEUS_SETTING_RESTART, "Restart the game to use this.");
    EXPECT("123456789 123456789 123456789 123456789 12345678", 0, "123456789 123456789 123456789 123456789 12345678");
    EXPECT("123456789 123456789 123456789 123456789 123456789", 0, "123456789 123456789 123456789 123456789\n123456789");
    EXPECT("Mailbox shows the newest frame. FIFO shows every frame in order. Immediate may tear.", 0,
         "Mailbox shows the newest frame. FIFO shows every\nframe in order. Immediate may tear.");
    EXPECT("Its own\nline break", 0, "Its own\nline break");
    EXPECT("One\ntwo\nthree", 0, "One two\xe2\x80\xa6");
    EXPECT("The mode the game thinks it runs in. Handheld is lighter. Auto: handheld on a Steam Deck.", CEUS_SETTING_RESTART,
         "The mode the game thinks it runs in. Handheld is\nlighter. Auto\xe2\x80\xa6 Restart the game to use this.");
    EXPECT("Experimental, back up your save. The next start rebuilds the game, which may take a while. And there is more to say.", 0,
         "Experimental, back up your save. The next start\nrebuilds the game, which may take a while. And\xe2\x80\xa6");
    // no spaces to break at
    EXPECT("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", 0, "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\naaaaaaaaaaaa");
#define KA5 "\xe3\x81\x8b\xe3\x81\x8b\xe3\x81\x8b\xe3\x81\x8b\xe3\x81\x8b"
#define KA24 KA5 KA5 KA5 KA5 "\xe3\x81\x8b\xe3\x81\x8b\xe3\x81\x8b\xe3\x81\x8b"
    EXPECT(KA24 KA5, 0, KA24 "\n" KA5);
    char big[600];
    memset(big, 'b', sizeof big), big[510] = 0;  // (the registry keeps 511 bytes)
    char want[120];
    memset(want, 'b', sizeof want), want[48] = '\n', strcpy(want + 96, "\xe2\x80\xa6");
    EXPECT(big, 0, want);
    EXPECT("Tag \x10\x01 bell \x07 end", 0, "Tag    bell   end");
}

static const char *const k_ids[] = {"mod.on", "mod.two", "mod.three", "mod.long", "mod.many", "mod.speed", "mod.grey", "mod.later"};
static void test_defaults(void) {
    add_mod();
    ADD(.id = "other.x", .type = CEUS_SETTING_TOGGLE);
    // an entry that hides the next one when it goes back
    ADD(.id = "mod.hdr", .type = CEUS_SETTING_TOGGLE, .order = 1);
    ADD(.id = "mod.peak", .type = CEUS_SETTING_SLIDER, .min = 0, .max = 10, .default_value = 5, .visible = is_on, .user = "mod.hdr", .order = 2);
    for (int i = 0; i < N(k_ids); i++) if (strcmp(k_ids[i], "mod.on")) ceus_settings_set(k_ids[i], 1);
    ceus_settings_set("other.x", 1), ceus_settings_set("mod.on", 0), ceus_settings_set("mod.hdr", 1), ceus_settings_set("mod.peak", 9);
    open_it();
    pass(Y);
    CHECK(g_game_reset == 1 && ceus_settings_get("mod.two") == 1);
    tap(X);
    CHECK(rows_count() == 12);
    for (int i = 0; i < 11; i++) pass(DOWN);
    pass(Y);
    CHECK(g_game_reset == 1 && ceus_settings_get("other.x") == 1 && !g_runs);
    static const double def[] = {1, 0, 2, 0, 2, 100, 0, 0};
    for (int i = 0; i < N(k_ids); i++) CHECK(ceus_settings_get(k_ids[i]) == def[i]);
    CHECK(ceus_settings_get("mod.hdr") == 0 && ceus_settings_get("mod.peak") == 5);
    CHECK(rows_count() == 11 && cursor() == 10);  // (hidden again: the cursor on the one before)
    SHOWS(5, "Speed", "100% @50");
    SHOWS(8, "Grey", "[Zero]|1 / 8");
    // the list out of step with us: still never the game's own reset
    ST32(g_view + 0x5b8, 0x123456);
    pass(Y), pass(LEFT);
    CHECK(g_game_reset == 1 && !g_game_change);
    ST32(g_view + 0x5b8, 12);
    pass(Y);
    CHECK(g_game_reset == 1);
    tap(X), tap(X), game_page(), pass(Y);
    CHECK(g_game_reset == 2);
}

static void test_changes(void) {
    // nothing registered: the game's screen alone, then a mod comes
    open_it();
    tap(X), tap(ZL), game_page();
    CHECK(g_bar_icon[2] == 13);
    add_mod();
    ADD(.id = "mod.extra", .label = "Extra", .type = CEUS_SETTING_TOGGLE, .visible = is_on, .user = "mod.on", .order = -1);
    ADD(.id = "last.x", .label = "Last", .type = CEUS_SETTING_TOGGLE);
    idle(1);
    BAR("Settings 1/3");
    tap(X);
    CHECK(rows_count() == 11);
    SHOWS(0, "Extra", "game b7716ff893a1adf9|[game b7716cf893a1a8e0]");
    tap(DOWN), pass(RIGHT);  // the toggle off: Extra goes, the cursor stays on the toggle, in the same pass
    CHECK(rows_count() == 10 && cursor() == 0);
    SHOWS(0, "Toggle", "game b7716ff893a1adf9|[game b7716cf893a1a8e0]");
    INFO("A toggle.");
    pass(LEFT);
    CHECK(rows_count() == 11 && cursor() == 1);
    SHOWS(1, "Toggle", "[game b7716ff893a1adf9]|game b7716cf893a1a8e0");
    // scrolled down: what is seen stays where it is
    for (int i = 0; i < 9; i++) pass(DOWN);
    CHECK(cursor() == 10 && LD32(g_window + 0x10) == 2);
    pass(UP);
    ceus_settings_remove("mod.later");
    idle(1);
    CHECK(rows_count() == 10 && cursor() == 9 && LD32(g_window + 0x10) == 1);
    SHOWS(9, "Grey", "[Zero]|1 / 8");
    ceus_settings_remove("mod.grey");  // the cursor's own entry
    idle(1);
    CHECK(rows_count() == 9 && cursor() == 8);
    SHOWS(8, "Sure?", "[Press A]|");
    ceus_settings_set_choices("mod.three", k_many, NULL, 4);
    idle(1);
    SHOWS(3, "Three", "[Two]|3 / 4");
    // a row that is gone in the registry but not yet from the list
    ceus_settings_remove("mod.sure");
    GO(&g_cpu, 0x112c700, g_state, LD32(g_view + 0x5b8), 1);
    GO(&g_cpu, 0x11302f4, g_view, LD32(g_view + 0x5b8), slot_of(8), 1);
    GO(&g_cpu, 0x112cd5c, g_state, LD32(g_view + 0x5b8));
    INFO("");
    // the whole tab, while a slide runs: at the first pass after it
    tap(ZL), pass(X);
    ceus_settings_remove_all("mod");
    idle(1);
    SAME(g_bar[2], "My mod 2/3"), TAB_ROW("Settings|[My mod]|Last");  // (not before the slide is over)
    idle(2);
    BAR("Last 2/2");
    SHOWS(0, "Last", "game b7716ff893a1adf9|[game b7716cf893a1a8e0]");
    // the last tab: back to the game's list, and nothing left on X
    ceus_settings_remove_all("last");
    idle(1);
    game_page();
    CHECK(g_bar_icon[2] == 13);
    INFO("game info 0");
    tap(X), game_page();
    // tabs put in another order while on one
    add_mod();
    ADD(.id = "last.x", .label = "Last", .type = CEUS_SETTING_TOGGLE);
    idle(1), tap(X), BAR("My mod 2/3");
    ceus_settings_tab_order("last", -5);
    idle(1);
    BAR("My mod 3/3");
    CHECK(rows_count() == 10);
    // a button that removes its own mod
    ADD(.id = "mod.bye", .label = "Bye", .type = CEUS_SETTING_ACTION, .on_change = remove_self, .order = -9);
    idle(1);
    CHECK(rows_count() == 11 && cursor() == 1);
    pass(UP), pass(A);
    BAR("Last 2/2");
    // a slider that greys itself out
    ADD(.id = "last.s", .label = "Self", .type = CEUS_SETTING_SLIDER, .min = 0, .max = 1, .step = 1, .enabled = is_off, .user = "last.s", .order = -3);
    idle(1), tap(UP);
    SHOWS(0, "Self", "0 @0");
    uint32_t kind = LD32(g_view + 0x5b8);
    pass(RIGHT);
    SHOWS(0, "Self", "1|");
    INFO("Not available right now.");
    ceus_settings_remove("last.s"), idle(1);
    CHECK(LD32(g_view + 0x5b8) > kind);  // (never a kind an earlier row had)
    // more than a page holds
    static char ids[300][16];
    for (int i = 0; i < 300; i++) { snprintf(ids[i], sizeof ids[i], "last.%d", i); ADD(.id = ids[i], .type = CEUS_SETTING_TOGGLE); }
    idle(1);
    CHECK(rows_count() == 256);
}

// Memory that isn't as expected: the game's screen goes on, whole
static void odd(int what) {
    open_screen();
    g_arrow_lost = true;
    Cpu *c = &g_cpu;
    if (what == 0) ST64(g_view + 0x2c8, 0);
    GO(c, 0x112eaa4, g_view);
    uint64_t model = LD64(g_view + 0x5b0);
    bool after = what >= 10;
    if (!after) {  // seen when it opens: the hook runs again on what the game made
        GameHookFn hook = g_fns[0].hook;
        GuestFn *original = NULL;
        const GameHookEntry *a = __start_game_hooks, *z = __stop_game_hooks;
        __asm__("" : "+r"(a), "+r"(z));
        for (; a < z; a++) if (a->fn == hook) original = a->original;
        *original = f_pad;  // (does nothing)
        switch (what) {
        case 1: ST64(g_view + 0x5b0, 0); break;
        case 2: ST64(g_view + 0x5b0, 0x1234); break;
        case 3: ST64(model + 0xa8, 0); break;
        case 4: ST64(model + 0xa8, LD64(model + 0xa8) + 1); break;
        case 5: ST64(model + 0xb0, 0); break;
        case 6: ST64(model + 0xb0, 13); break;
        case 7: ST32(LD64(model + 0xa8) + 8, 77); break;
        case 8: ST32(LD64(model + 0xa8), 1); break;
        case 9: ST64(model + 0xb8, ~0ull); break;
        }
        GO(c, 0x112eaa4, what == 0 ? 0 : g_view);
        *original = f_build_list;
        ST64(g_view + 0x5b0, model), ST64(model + 0xa8, LD64(model + 0xa8) & ~7ull);
        if (what == 3) { uint64_t d = take(96); for (uint32_t i = 0; i < 12; i++) ST64(d + 8 * i, i); ST64(model + 0xa8, d); }
        ST64(model + 0xb0, 12), ST64(model + 0xb8, 12);
        ST32(LD64(model + 0xa8) + 8, 1), ST32(LD64(model + 0xa8), 0);
        ST64(g_view + 0x2c8, g_text);
    }
    open_rest();
    uint64_t panel = g_panel, guide = g_guide;
    if (what >= 20) tap(X), CHECK(rows_count() == 10);  // (goes wrong on one of our pages)
    switch (what % 10 + (after ? 10 : 0)) {
    case 10: g_panel = 0; break;
    case 11: g_panel = 0x123456; break;
    case 12: ST8(g_panel + 0x918, 0); break;
    case 13: ST64(g_panel + 0x8b0, 0); break;
    case 14: ST32(g_window + 8, 5); break;
    case 15: ST64(g_view + 0x5b0, 0); break;
    case 16: g_push_most = what >= 20 ? 0 : 4; break;
    case 17: g_guide = 0; break;
    case 18: ST8(g_tpl + 0x7c, 0); break;
    case 19: ST64(g_view + 0x2c8, 0); break;
    }
    pass(X);
    g_push_most = ~0ull, g_panel = panel, g_guide = guide;
    ST64(g_view + 0x5b0, model), ST64(g_view + 0x2c8, g_text), ST64(g_panel + 0x8b0, g_window), ST8(g_panel + 0x918, 1), ST8(g_tpl + 0x7c, 1);
    idle(3);
    if (what % 10 >= 7 && after) {  // only a text is missing: the pages work
        CHECK(rows_count() == (what >= 20 ? 1 : 10));
        return;
    }
    if (what == 25) {  // (no way to the list, with our rows in it: they do nothing, and Y isn't the game's)
        pass(X), pass(LEFT), pass(A), pass(Y);
        CHECK(!g_game_reset && !g_game_change);
        return;
    }
    CHECK(rows_count() == 12);
    TAB_ROW("");
    for (uint32_t i = 0; i < 12; i++) CHECK(LD32(rows_data() + 8 * i) == i);
    CHECK(g_bar_icon[2] == 13);
    if (what != 10 && what < 20) ST32(g_window + 8, 12), game_page();
    if (what == 16 || what == 26) game_page();
    int reset = g_game_reset, page = calls(0x271857c);
    ST32(g_view + 0x5b8, 0), ST32(g_view + 0x5bc, 0);
    tap(X), tap(ZL), pass(Y);
    CHECK(calls(0x271857c) == page && g_game_reset == reset + 1);
}
static void test_odd(void) {
    add_mod();
    ADD(.id = "one.only", .tab = "one", .type = CEUS_SETTING_TOGGLE);
    for (int i = 0; i < 30; i++) odd(i);
    // a pad that isn't one
    open_it();
    CHECK(GO(&g_cpu, 0x112effc, g_view, 0) == 0);
    CHECK(GO(&g_cpu, 0x112effc, 0, 0) == 0);
    game_page();
    tap(X), CHECK(rows_count() == 10);
    // slots and rows from nowhere
    GO(&g_cpu, 0x112f108, g_view, 9, 0, 100000);
    GO(&g_cpu, 0x112f108, g_view, 10, 0, 3);
    GO(&g_cpu, 0x112f108, g_view, 0xffffffff, 0, 3);
    SHOWS(3, "Long", "[The first of them]|1 / 3");
    GO(&g_cpu, 0x11302f4, g_view, 0xffffffff, 3, 1);
    GO(&g_cpu, 0x11302f4, g_view, LD32(g_view + 0x5b8), 5000, 1);
    GO(&g_cpu, 0x112cd5c, g_state, 0xfffffff0);
    INFO("");
}

static void add_tab(int i, const char *title) {  // tab "t<i>", anew if it is there
    char id[24], entry[30];
    snprintf(id, sizeof id, "t%d", i), snprintf(entry, sizeof entry, "%s.x", id);
    ceus_settings_remove_all(id);
    CHECK(!ceus_settings_add_tab(id, title));
    ADD(.id = entry, .label = "X", .type = CEUS_SETTING_TOGGLE);
}
static void add_tabs(int n) {  // "Tab 1" to "Tab <n>"
    char title[24];
    for (int i = 1; i <= n; i++) snprintf(title, sizeof title, "Tab %d", i), add_tab(i, title);
}
static void remove_tabs(int from, int to) {
    char b[24];
    for (int i = from; i <= to; i++) snprintf(b, sizeof b, "t%d", i), ceus_settings_remove_all(b);
}
#define WIDGET(n, at) n ">pane_N_wacl_00 " n "@" at ",434 -" n "_W_base_00 -" n "_W_heading_00 -" n "_W_heading_ds_00 title" n " shape" n "=1 +" n " "
#define TEXTS(n, lit) "text" n ".0 text" n ".1 text" n ".2 light" n "=" lit " "
static void test_tabs(void) {
    CHECK(fnv("scroll_panel_00") == 0x801e693dd9658f72ull);
    // one page: nothing is touched
    open_it();
    tap(X), tap(ZL), tap(DOWN);
    CHECK(!pane_calls() && !g_log[0]);
    TAB_ROW("");
    close_it();

    add_tabs(2);
    open_it();
    SAME(g_log, WIDGET("12", "-222.5") TEXTS("12", "0"));
    TAB_ROW("[Settings]|Tab 1|Tab 2");
    g_log[0] = 0;
    tap(X);
    SAME(g_log, TEXTS("12", "1"));
    TAB_ROW("Settings|[Tab 1]|Tab 2");
    tap(ZL), tap(ZL), TAB_ROW("Settings|Tab 1|[Tab 2]");
    close_it();

    remove_tabs(1, 2), add_tabs(5);
    open_it();
    SAME(g_log, WIDGET("12", "-608.75") WIDGET("13", "163.75") TEXTS("12", "0") TEXTS("13", "-1"));
    TAB_ROW("[Settings]|Tab 1|Tab 2|Tab 3|Tab 4|Tab 5");
    tap(ZL), TAB_ROW("Settings|Tab 1|Tab 2|Tab 3|Tab 4|[Tab 5]");
    tap(ZL), tap(ZL), TAB_ROW("Settings|Tab 1|Tab 2|[Tab 3]|Tab 4|Tab 5");
    close_it();

    remove_tabs(1, 5), add_tabs(6);
    for (int again = 0; again < 2; again++) {  // (opened again: a new screen, set up as the first one)
        open_it();
        SAME(g_log, WIDGET("12", "-608.75") WIDGET("13", "163.75") TEXTS("12", "0") TEXTS("13", "-1"));
        TAB_ROW("[Settings]|Tab 1|Tab 2|Tab 3|Tab 4|Tab 5 >");
        tap(X), TAB_ROW("Settings|[Tab 1]|Tab 2|Tab 3|Tab 4|Tab 5 >");
        tap(X), TAB_ROW("Settings|Tab 1|[Tab 2]|Tab 3|Tab 4|Tab 5 >");
        tap(X), TAB_ROW("< Tab 1|Tab 2|[Tab 3]|Tab 4|Tab 5|Tab 6");
        tap(X), TAB_ROW("< Tab 1|Tab 2|Tab 3|[Tab 4]|Tab 5|Tab 6");
        tap(X), tap(X), TAB_ROW("< Tab 1|Tab 2|Tab 3|Tab 4|Tab 5|[Tab 6]");
        tap(X), TAB_ROW("[Settings]|Tab 1|Tab 2|Tab 3|Tab 4|Tab 5 >");
        CHECK(calls(0x2745e8c) == 1 + 2 + 2 * (again + 1));
        close_it();
    }

    remove_tabs(1, 6), add_tabs(63);  // as many as there can be
    open_it();
    for (int i = 0; i < 64; i++) tap(X), tab_row_check(__LINE__);
    for (int i = 0; i < 30; i++) tap(ZL), tab_row_check(__LINE__);
    TAB_ROW("< Tab 32|Tab 33|[Tab 34]|Tab 35|Tab 36|Tab 37 >");

    // tabs come and go while it is open, and other tabs get other names
    tap(X), remove_tabs(8, 63), idle(16);
    CHECK(calls(0x271857c) > 0);
    tab_row_check(__LINE__);
    static const int counts[] = {3, 4, 1, 6, 2, 5, 0, 1, 7, 0, 4, 6};
    for (int i = 0; i < N(counts); i++) {
        remove_tabs(1, 63), idle(16), TAB_ROW("");
        add_tabs(counts[i]), idle(16), tab_row_check(__LINE__);
        for (int k = 0; k < 4; k++) tap(ZL), tab_row_check(__LINE__);
    }
    CHECK(calls(0x2745e8c) == 1 + 2 + 4 + 2);  // (moved once in an opening)
    add_tab(1, "Another name"), idle(16), tab_row_check(__LINE__);
    ceus_settings_tab_order("t6", -3), idle(16), tab_row_check(__LINE__);
    close_it();

    // names that are too long
    remove_tabs(1, 6);
    static const char *const names[] = {"1234567890123", "12345678901234", "Graphics and more", KA5 "\xe3\x81\x8b\xe3\x81\x8b", KA5 KA5,
                                        "Farb\xc3\xa4nderung\xf0\x9f\x8e\xae\xf0\x9f\x8e\xae"};
    for (int i = 0; i < 6; i++) add_tab(i + 1, names[i]);
    open_it();
    TAB_ROW("[Settings]|1234567890123|123456789012\xe2\x80\xa6|Graphics and\xe2\x80\xa6|" KA5 "\xe3\x81\x8b\xe3\x81\x8b|"
            "\xe3\x81\x8b\xe3\x81\x8b\xe3\x81\x8b\xe3\x81\x8b\xe3\x81\x8b\xe2\x80\xa6 >");
    tap(ZL);
    TAB_ROW("< 1234567890\xe2\x80\xa6|123456789012\xe2\x80\xa6|Graphics and\xe2\x80\xa6|" KA5 "\xe3\x81\x8b\xe3\x81\x8b|"
            KA5 "\xe3\x81\x8b\xe2\x80\xa6|[Farb\xc3\xa4nderung\xe2\x80\xa6]");
}

// A pane that isn't there, or no way to them: no tab row, one line in the log, and all the rest as always
static void test_lost(void) {
    static const char *const names[] = {"pane_N_wacl_00", "pane_L_settings_list_12", "pane_L_settings_list_13",
        "pane_L_settings_list_12_W_base_00", "pane_L_settings_list_12_W_heading_00", "pane_L_settings_list_12_W_heading_ds_00",
        "pane_L_settings_list_13_W_base_00", "pane_L_settings_list_13_W_heading_00", "pane_L_settings_list_13_W_heading_ds_00"};
    int lost = 0;
    add_tabs(6);
    for (int i = 0; i < 3 * N(names) + 9; i++, lost++) {
        open_screen();
        GO(&g_cpu, 0x112eaa4, g_view);
        uint64_t e = pane_entry(fnv(names[i % N(names)]));
        switch (i < 3 * N(names) ? i / N(names) : i - 3 * N(names) + 3) {
        case 0: ST64(e, 1); break;
        case 1: ST64(e + 0x20, 0); break;
        case 2: ST64(e + 0x20, 0x12345678); break;
        case 3: ST64(g_panel + 0xe8, 0); break;
        case 4: ST64(g_panel + 0xe8, 0x1234); break;
        case 5: ST64(g_panes + 0x58, 0); break;
        case 6: ST64(g_text + 0x148, 0); break;
        case 7: ST64(g_text + 0x148, g_table + 4); break;
        case 8: ST64(g_text + 0x150, 0); break;
        case 9: ST64(g_text + 0x150, ~0ull); break;
        case 10: ST64(pane_named("pane_L_settings_list_13") + 0x18, 0); break;
        case 11: ST8(g_tpl + 0x7c, 0); break;
        }
        open_rest();
        ST8(g_tpl + 0x7c, 1);
        tap(X);
        SAME(g_bar[2], "Tab 1 2/7");
        CHECK(rows_count() == 1);
        SHOWS(0, "X", "game b7716ff893a1adf9|[game b7716cf893a1a8e0]");
        tap(ZL), game_page();
        remove_tabs(6, 6), idle(16);
        SAME(g_bar[2], "Settings 1/6");
        remove_tabs(1, 6), idle(16);
        CHECK(g_bar_icon[2] == 13);
        add_tabs(6), idle(16);
        CHECK(!pane_calls() && !g_log[0]);
        close_it();
    }
    printf("%d without, ", lost);
    open_it(), TAB_ROW("[Settings]|Tab 1|Tab 2|Tab 3|Tab 4|Tab 5 >");
}

static void untouched(void) {
    open_it();
    game_page();
    CHECK(g_bar_icon[2] == 13);
    tap(X), tap(ZL), tap(ZR), tap(A), pass(Y);
    game_page();
    CHECK(g_game_reset == 1 && !calls(0x271857c) && !g_anim_last && !calls(0x27354b0));
    CHECK(!pane_calls() && !g_log[0]);
    GO(&g_cpu, 0x26f8de0, 0x1000);
    close_it();
    CHECK(!g_still);  // (nothing waits for a menu either)
}
static void test_missing(void) {
    add_mod();
    for (int i = 0; i < 9; i++) hooks_install(i), untouched();
    // only the pause menu's: the picture behind it is needed as long as the screen is open
    hooks_install(9);
    open_it(), CHECK(g_still == 10);
    tap(X), BAR("My mod 2/2");
    g_still = 0, pass(0), CHECK(g_still == 10);
    close_it(), CHECK(g_still < 1 && g_still > 0);
}

// The still picture behind the pause menu: needed until the menu is over, which is after the screen. Other menus don't
// count, nor this one before the screen was opened from it
static void menu_runs(uint64_t menu, double want) {
    g_still = -1;
    CHECK(GO(&g_cpu, 0x26f8de0, menu) == g_menu_over);
    CHECK(want ? g_still == want : g_still == -1);
}
static void test_menu(void) {
    add_mod();
    for (int again = 0; again < 2; again++) {
        open_screen(), menu_runs(0x1000, 0), menu_runs(0x2000, 0);
        g_still = 0, open_it(), CHECK(g_still == 10);
        menu_runs(0x1000, 10), menu_runs(0x2000, 0);
        for (int i = 0; i < 5; i++) g_still = 0, tap(X), CHECK(g_still == 10), menu_runs(0x1000, 10);
        g_still = 0, close_it(), CHECK(!g_still);
        menu_runs(0x1000, 10), menu_runs(0x2000, 0);
        if (again) { resets_run(), menu_runs(0x1000, 0); break; }
        open_it(), menu_runs(0x1000, 10), close_it();  // (opened again from the same menu)
        g_menu_over = true, menu_runs(0x2000, 0), menu_runs(0x1000, 0.3);
        g_menu_over = false, menu_runs(0x1000, 0);
    }
}

// Anything in any order. After each pass the screen shows what the registry says
static void compare(void) {
    if (!g_anim) tab_row_check(__LINE__);
    if (g_anim || !strncmp(g_bar[2], "Settings", 8) || g_bar_icon[2] != 2) { if (!g_anim) game_page(); return; }
    CeusSettingTabInfo t;
    int page = atoi(strrchr(g_bar[2], ' ') + 1), n = 0, row = 0;
    CHECK(page > 1);
    for (int i = 0; ceus_settings_tab_info(i, &t); i++) {
        CeusSettingInfo e;
        bool any = false;
        for (int k = 0; ceus_settings_entry_info(t.id, k, &e); k++) any |= e.visible;
        if (any && ++n == page - 1) break;
    }
    CHECK(n == page - 1);
    CeusSettingInfo e;
    int lit = 0;
    for (int k = 0; ceus_settings_entry_info(t.id, k, &e); k++) {
        if (!e.visible) continue;
        int s = slot_of(row);
        if (s >= 0) {
            char expected_title[160];
            snprintf(expected_title, sizeof expected_title, "%s%s", e.label, (e.flags & CEUS_SETTING_RESTART) ? " (restart)" : "");
            CHECK(!strcmp(g_w[s].title, expected_title) && g_w[s].row == row);
            if (e.type == CEUS_SETTING_SLIDER && e.enabled) CHECK(g_w[s].shape == 2 && !strcmp(g_w[s].number, e.value_text));
            if (e.type == CEUS_SETTING_TOGGLE && e.enabled) CHECK(g_w[s].shape == 0 && g_w[s].lit == !e.value);
            if (e.type == CEUS_SETTING_CHOICE && e.enabled && e.choice_count <= 3 && strlen(g_w[s].col[1]) < 5) CHECK(g_w[s].lit == e.value);
            if (!e.enabled) CHECK(g_w[s].shape == 0 && g_w[s].lit == 2 && !g_w[s].focused);
            lit += g_w[s].focused;
            if (g_w[s].focused) CHECK(row == cursor());
        }
        row++;
    }
    CHECK(row == (int)rows_count() && lit <= 1);
}
static void *one_pass(void *b) { pass((int)(intptr_t)b); return NULL; }
static void test_monkey(void) {
    static const int keys[] = {X, ZL, ZR, A, Y, UP, UP, DOWN, DOWN, DOWN, LEFT, LEFT, RIGHT, RIGHT, 0, 0};
    int pages = 0;
    for (int round = 0; round < 60; round++) {
        g_seed = (uint32_t)round * 7919 + 1;
        ceus_settings_remove_all("mod"), ceus_settings_remove_all("two"), ceus_settings_remove_all("three");
        if (rnd(4)) add_mod();
        ADD(.id = "two.a", .label = "A", .type = CEUS_SETTING_TOGGLE);
        ADD(.id = "two.b", .label = "B", .type = CEUS_SETTING_SLIDER, .min = 0, .max = 5, .visible = is_on, .user = "two.a");
        if (!(round % 3)) add_tabs(4);
        else remove_tabs(1, 4);
        ADD(.id = "three.a", .label = "C", .type = CEUS_SETTING_TOGGLE, .visible = is_on, .user = "two.a");
        open_it();
        for (int i = 0; i < 300; i++) {
            switch (rnd(60)) {
            case 0: ceus_settings_remove_all("mod"); break;
            case 1: if (!ceus_settings_entry_count("mod")) { ceus_settings_remove_all("mod"); add_mod(); } break;
            case 2: ceus_settings_remove("mod.two"); break;
            case 3: ceus_settings_remove("mod.grey"); break;
            case 4: ceus_settings_tab_order("two", (int)rnd(5) - 2); break;
            }
            int key = keys[rnd(N(keys))];
            pthread_t t;
            pthread_create(&t, NULL, one_pass, (void *)(intptr_t)key);
            pthread_join(t, NULL);
            if (!rnd(6)) {
                idle(4);  // (a slide over, and everything looked at)
                compare();
            }
            pages += key == X;
        }
        if (rnd(2)) close_it();
        else if (rnd(2)) resets_run();
    }
    printf("%d page buttons, ", pages);
}

static char g_core_k[2][32] = {"K", "J"}, g_core_p[2][32] = {"A", "B"};
static void core_get(char *ko, int kc, char *po, int pc, void *u) {
    int i = (int)(intptr_t)u;
    snprintf(ko, (size_t)kc, "%s", g_core_k[i]);
    snprintf(po, (size_t)pc, "%s", g_core_p[i]);
}
static void core_set(const char *k, const char *p, void *u) {
    int i = (int)(intptr_t)u;
    if (k) snprintf(g_core_k[i], sizeof g_core_k[i], "%s", k);
    if (p) snprintf(g_core_p[i], sizeof g_core_p[i], "%s", p);
}

static void test_keybinds(void) {
    ceus_settings_add_tab("keys", "Keys");
    ADD(.id = "keys.core_a", .tab = "keys", .label = "Button A", .type = CEUS_SETTING_KEY, .flags = CEUS_KEY_CORE,
        .default_key = "K", .default_pad = "A", .get_key = core_get, .set_key = core_set, .user = (void *)0,
        .description = "Primary button.");
    ADD(.id = "keys.core_b", .tab = "keys", .label = "Button B", .type = CEUS_SETTING_KEY, .flags = CEUS_KEY_CORE,
        .default_key = "J", .default_pad = "B", .get_key = core_get, .set_key = core_set, .user = (void *)1,
        .description = "Secondary button.");
    ADD(.id = "keys.map", .tab = "keys", .label = "Toggle map", .type = CEUS_SETTING_KEY,
        .default_key = "M", .default_pad = "R", .description = "Opens the map.");

    open_it();
    tap(X);
    BAR("Keys 2/2");
    SHOWS(0, "Button A", "[K / A]|");
    SHOWS(1, "Button B", "[J / B]|");
    SHOWS(2, "Toggle map", "[M / R]|");

    // Select Button A -> enters capture mode ("Press a key...")
    tap(A);
    CHECK(ceus_settings_key_capture_active(NULL, 0, NULL));
    SHOWS(0, "Button A", "[Press a key...]|");
    INFO("Primary button. Esc cancels.");

    // While capturing, menu buttons (X/ZL/ZR/LEFT/RIGHT/Y) must NOT change page or reset!
    pass(X), pass(ZL), pass(LEFT), pass(RIGHT), pass(Y);
    BAR("Keys 2/2");
    CHECK(ceus_settings_key_capture_active(NULL, 0, NULL));

    // Reserved keys (Enter, F11, F12) are rejected and capture stays open with info feedback
    CHECK(ceus_settings_key_input("Return", false, true));
    CHECK(ceus_settings_key_input("Return", false, false));
    idle(2);
    CHECK(ceus_settings_key_capture_active(NULL, 0, NULL));
    CHECK(ceus_settings_key_input("F11", false, true));
    CHECK(ceus_settings_key_input("F11", false, false));
    CHECK(ceus_settings_key_capture_active(NULL, 0, NULL));

    // Esc cancels cleanly without changing the binding
    CHECK(ceus_settings_key_input("Escape", false, true));
    CHECK(ceus_settings_key_input("Escape", false, false));
    CHECK(!ceus_settings_key_capture_active(NULL, 0, NULL));
    idle(2);
    SHOWS(0, "Button A", "[K / A]|");
    INFO("Primary button. Cancelled.");

    // Portuguese prompt check
    g_pt = true;
    tap(A);
    SHOWS(0, "Button A", "[Pressione uma tecla...]|");
    INFO("Primary button. Esc cancela.");
    CHECK(ceus_settings_key_input("Escape", false, true));
    CHECK(ceus_settings_key_input("Escape", false, false));
    idle(2);
    g_pt = false;

    // Core + core collision swaps cleanly (Button A takes J -> Button B gets K)
    tap(A);
    CHECK(ceus_settings_key_input("J", false, true));
    CHECK(ceus_settings_key_input("J", false, false));
    idle(2);
    SHOWS(0, "Button A", "[J / A]|");
    SHOWS(1, "Button B", "[K / B]|");
    INFO("Primary button. Swapped with Button B.");

    // Controller rebind on Toggle map + mod+core conflict warns and shares
    tap(DOWN), tap(DOWN);
    tap(A);
    CHECK(ceus_settings_key_input("A", true, true));
    CHECK(ceus_settings_key_input("A", true, false));
    idle(2);
    SHOWS(2, "Toggle map", "[M / A]|");
    SHOWS(0, "Button A", "[J / A]|");  // shared, not stolen
    INFO("Opens the map. Also used by Button A.");

    // Mouse button rebind on Toggle map
    tap(A);
    CHECK(ceus_settings_key_input("MouseX1", false, true));
    CHECK(ceus_settings_key_input("MouseX1", false, false));
    idle(2);
    SHOWS(2, "Toggle map", "[MouseX1 / A]|");

    // Restore Defaults (Y) restores every key on the page cleanly
    pass(Y), idle(2);
    SHOWS(0, "Button A", "[K / A]|");
    SHOWS(1, "Button B", "[J / B]|");
    SHOWS(2, "Toggle map", "[M / R]|");

    // Closing the screen cancels any active capture
    tap(A);
    CHECK(ceus_settings_key_capture_active(NULL, 0, NULL));
    close_it();
    CHECK(!ceus_settings_key_capture_active(NULL, 0, NULL));
}

int main(int argc, char **argv) {
    arena();
    g_brk = ARENA;
    const char *m = argv[1];
    hooks_install(-1);
    if (!strcmp(m, "rows")) test_rows();
    else if (!strcmp(m, "pages")) test_pages();
    else if (!strcmp(m, "info")) test_info();
    else if (!strcmp(m, "defaults")) test_defaults();
    else if (!strcmp(m, "changes")) test_changes();
    else if (!strcmp(m, "odd")) test_odd();
    else if (!strcmp(m, "tabs")) test_tabs();
    else if (!strcmp(m, "lost")) test_lost();
    else if (!strcmp(m, "missing")) test_missing();
    else if (!strcmp(m, "menu")) test_menu();
    else if (!strcmp(m, "off")) add_mod(), untouched();
    else if (!strcmp(m, "monkey")) test_monkey();
    else if (!strcmp(m, "keybinds")) test_keybinds();
    else return 2;
    printf("ok\n");
    return 0;
}
