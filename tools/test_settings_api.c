// The settings registry (runtime/settings_api.c) and Ceus's own entries (runtime/ceus_settings_rows.c), with the game's
// side stubbed. tools/test_settings_api.py builds it and gives each run its own files.
#include <assert.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <SDL3/SDL.h>
#include "input_bind.h"
#include "settings.h"
#include "settings_api.h"

// ---- what the rows call
int g_fullscreen_applied, g_prompts_made, g_background, g_draw_applied, g_quit, g_hdr_state;
bool g_za_frame_hook = true, g_discord = true, g_cheat_on[8];
int16_t g_bind_mouse[MOUSEB_COUNT] = {BIND_ZR, BIND_ZL, -1, -1, -1};
static const int16_t k_mouse_def[MOUSEB_COUNT] = {BIND_ZR, BIND_ZL, -1, -1, -1};
void menu_apply_fullscreen(void) { g_fullscreen_applied++; }
void launcher_prompts_refresh(void) { g_prompts_made++; }
void input_apply_background(void) { g_background++; }
void ceus_draw_distance_apply_live(void) { g_draw_applied++; }
bool discord_presence_available(void) { return g_discord; }
int vk_hdr_state(void) { return g_hdr_state; }
bool SDLCALL SDL_PushEvent(SDL_Event *e) { g_quit += e->type == SDL_EVENT_QUIT; return true; }
int SDLCALL SDL_GetNumLogicalCPUCores(void) { return 8; }
int SDLCALL SDL_GetSystemRAM(void) { return 16384; }
bool bind_settings_load(const char *k, const char *v) { return false; }
void bind_settings_save(FILE *f) {}
int bind_mouse_default(int m) { return k_mouse_def[m]; }
bool bind_mouse_is_default(void) { return !memcmp(g_bind_mouse, k_mouse_def, sizeof k_mouse_def); }
void bind_mouse_reset(void) { memcpy(g_bind_mouse, k_mouse_def, sizeof k_mouse_def); }
const char *bind_input_name(int s) { static char b[32][12]; snprintf(b[s], sizeof b[s], "Button %d", s); return b[s]; }
static const struct { const char *name; bool code, master, bad, incompat; } k_cheats[] = {
    {"Mastercode", true, true}, {"Money"}, {"Catch rate", true}, {"Catch rate (off)", true}, {"Broken", .bad = true}, {"60 FPS", .incompat = true}};
static int g_ncheats = 6;
void ceus_cheats_load(void) {}
int ceus_cheats_count(void) { return g_ncheats; }
const char *ceus_cheats_name(int i) { return k_cheats[i].name; }
bool ceus_cheats_is_code(int i) { return k_cheats[i].code; }
bool ceus_cheats_is_master(int i) { return k_cheats[i].master; }
bool ceus_cheats_is_bad(int i) { return k_cheats[i].bad; }
bool ceus_cheats_is_incompatible(int i) { return k_cheats[i].incompat; }
bool ceus_cheats_on(int i) { return g_cheat_on[i]; }
void ceus_cheats_set(int i, bool on) { g_cheat_on[i] = on; }

// ---- helpers
#define ADD(...) ceus_settings_add(&(CeusSetting){.size = sizeof(CeusSetting), __VA_ARGS__})
#define N(a) ((int)(sizeof(a) / sizeof *(a)))
static CeusSettingInfo info(const char *id) {
    CeusSettingInfo i;
    if (!ceus_settings_info(id, &i)) { fprintf(stderr, "no entry %s\n", id); abort(); }
    return i;
}
static void text_is(const char *id, const char *want) {
    CeusSettingInfo i = info(id);
    if (strcmp(i.value_text, want)) { fprintf(stderr, "%s shows \"%s\", not \"%s\"\n", id, i.value_text, want); abort(); }
}
static int g_calls;
static double g_last;
static char g_last_id[96];
static void changed(const char *id, double v, void *u) {
    g_calls++, g_last = v;
    snprintf(g_last_id, sizeof g_last_id, "%s", id);
    CeusSettingInfo i;
    ceus_settings_info(id, &i);  // (the lock is free here: this would hang)
    if (u) ceus_settings_set((const char *)u, v);
}
static const char *const k_lmh[] = {"Low", "Medium", "High"};

static void test_ids(void) {
    char longest[97];
    memset(longest, 'a', 96), longest[95] = 0;
    assert(ADD(.id = longest, .tab = "ids", .type = CEUS_SETTING_TOGGLE) == 0);
    longest[95] = 'a', longest[96] = 0;
    const char *bad[] = {NULL, "", "a b", "a=b", "a\nb", "é", "a/b", longest};
    for (int i = 0; i < N(bad); i++) {
        assert(ADD(.id = bad[i], .type = CEUS_SETTING_TOGGLE) == CEUS_SETTINGS_ERR_ID);
        assert(ceus_settings_add_tab(bad[i], "x") == CEUS_SETTINGS_ERR_ID);
    }
    assert(ADD(.id = "ids.x", .tab = "no good", .type = CEUS_SETTING_TOGGLE) == CEUS_SETTINGS_ERR_ID);
    assert(ADD(.id = "ids.A-b_9", .type = CEUS_SETTING_TOGGLE) == 0);
    assert(ADD(.id = "ids.A-b_9", .type = CEUS_SETTING_TOGGLE) == CEUS_SETTINGS_ERR_EXISTS);
    assert(!strcmp(info("ids.A-b_9").label, "ids.A-b_9"));  // (no label: the id)

    assert(ceus_settings_add(NULL) == CEUS_SETTINGS_ERR_ARGUMENT);
    assert(ceus_settings_add(&(CeusSetting){.size = 8, .id = "ids.s", .type = CEUS_SETTING_TOGGLE}) == CEUS_SETTINGS_ERR_ARGUMENT);
    struct { CeusSetting s; double more[4]; } newer = {{.size = sizeof newer, .id = "ids.newer", .type = CEUS_SETTING_TOGGLE}, {1, 2, 3, 4}};
    assert(ceus_settings_add(&newer.s) == 0);

    assert(ADD(.id = "ids.t", .type = 9) == CEUS_SETTINGS_ERR_ARGUMENT);
    assert(ADD(.id = "ids.t", .type = CEUS_SETTING_CHOICE) == CEUS_SETTINGS_ERR_ARGUMENT);
    assert(ADD(.id = "ids.t", .type = CEUS_SETTING_CHOICE, .choices = (const char *const[]){"A", "A"}, .choice_count = 2) ==
           CEUS_SETTINGS_ERR_ARGUMENT);
    assert(ADD(.id = "ids.t", .type = CEUS_SETTING_CHOICE, .choices = (const char *const[]){"A", NULL}, .choice_count = 2) ==
           CEUS_SETTINGS_ERR_ARGUMENT);
    assert(ADD(.id = "ids.t", .type = CEUS_SETTING_SLIDER, .min = 1, .max = 1) == CEUS_SETTINGS_ERR_ARGUMENT);
    assert(ADD(.id = "ids.t", .type = CEUS_SETTING_SLIDER, .max = NAN) == CEUS_SETTINGS_ERR_ARGUMENT);
    assert(ADD(.id = "ids.t", .type = CEUS_SETTING_ACTION) == CEUS_SETTINGS_ERR_ARGUMENT);
    const char *formats[] = {"none", "%s", "%n", "%d %d", "%*d", "%lf", "%", "%.99f", "%999d", "100%%"};
    for (int i = 0; i < N(formats); i++)
        assert(ADD(.id = "ids.t", .type = CEUS_SETTING_SLIDER, .max = 1, .format = formats[i]) == CEUS_SETTINGS_ERR_ARGUMENT);
    assert(ceus_settings_get("ids.nobody") == 0 && ceus_settings_set("ids.nobody", 1) == CEUS_SETTINGS_ERR_UNKNOWN);
    assert(ceus_settings_get(NULL) == 0 && ceus_settings_api_version() == CEUS_SETTINGS_API_VERSION);
}

static void test_tabs(void) {
    CeusSettingTabInfo t;
    int base = ceus_settings_tab_count();
    assert(ADD(.id = "tabs.a", .tab = "my_new-tab", .type = CEUS_SETTING_TOGGLE) == 0);
    assert(ceus_settings_tab_count() == base + 1 && ceus_settings_tab_info(base, &t));
    assert(!strcmp(t.id, "my_new-tab") && !strcmp(t.title, "My new tab") && t.entry_count == 1);
    assert(ceus_settings_add_tab("my_new-tab", "Real title") == 0);  // (its title may come after its entries, once)
    assert(ceus_settings_add_tab("my_new-tab", "Other") == CEUS_SETTINGS_ERR_EXISTS);
    assert(ceus_settings_tab_info(base, &t) && !strcmp(t.title, "Real title"));
    assert(ceus_settings_add_tab("first", "First") == 0 && ceus_settings_tab_order("first", -5) == 0);
    assert(ceus_settings_tab_info(0, &t) && !strcmp(t.id, "first") && t.entry_count == 0);
    assert(ceus_settings_tab_order("nobody", 1) == CEUS_SETTINGS_ERR_UNKNOWN);
    assert(!ceus_settings_tab_info(-1, &t) && !ceus_settings_tab_info(99, &t));
    // order, then as added
    ADD(.id = "tabs.c", .tab = "first", .type = CEUS_SETTING_TOGGLE);
    ADD(.id = "tabs.d", .tab = "first", .type = CEUS_SETTING_TOGGLE);
    ADD(.id = "tabs.last", .tab = "first", .type = CEUS_SETTING_TOGGLE, .order = 5);
    ADD(.id = "tabs.b", .tab = "first", .type = CEUS_SETTING_TOGGLE, .order = -1);
    ADD(.id = "tabs.e", .tab = "first", .type = CEUS_SETTING_TOGGLE);
    const char *want[] = {"tabs.b", "tabs.c", "tabs.d", "tabs.e", "tabs.last"};
    CeusSettingInfo i;
    assert(ceus_settings_entry_count("first") == 5);
    for (int k = 0; k < 5; k++) assert(ceus_settings_entry_info("first", k, &i) && !strcmp(i.id, want[k]));
    assert(!ceus_settings_entry_info("first", 5, &i) && !ceus_settings_entry_info("first", -1, &i) && !ceus_settings_entry_info("no", 0, &i));
}

static void test_values(void) {
    assert(ADD(.id = "v.slider", .type = CEUS_SETTING_SLIDER, .min = 0, .max = 1, .step = 0.3, .default_value = 7, .format = "%.1f m",
               .min_text = "None", .on_change = changed) == 0);
    assert(info("v.slider").default_value == 1 && ceus_settings_get("v.slider") == 1);  // (clamped)
    text_is("v.slider", "1.0 m");
    g_calls = 0;
    assert(ceus_settings_step("v.slider", 1, true) == CEUS_SETTINGS_UNCHANGED && g_calls == 0);
    assert(ceus_settings_step("v.slider", -1, false) == 0 && fabs(ceus_settings_get("v.slider") - 0.9) < 1e-9);  // (onto the grid)
    for (int i = 0; i < 3; i++) assert(ceus_settings_step("v.slider", -1, false) == 0);
    text_is("v.slider", "None");
    assert(ceus_settings_step("v.slider", -1, true) == CEUS_SETTINGS_UNCHANGED && g_calls == 4);
    assert(ceus_settings_set("v.slider", 1e9) == 0 && ceus_settings_get("v.slider") == 1);
    assert(ceus_settings_set("v.slider", -INFINITY) == 0 && ceus_settings_get("v.slider") == 0);
    assert(ceus_settings_set("v.slider", NAN) == CEUS_SETTINGS_ERR_ARGUMENT && ceus_settings_get("v.slider") == 0);
    assert(ceus_settings_activate("v.slider") == CEUS_SETTINGS_UNCHANGED);
    assert(ceus_settings_reset("v.slider") == 0 && ceus_settings_get("v.slider") == 1);

    assert(ADD(.id = "v.percent", .type = CEUS_SETTING_SLIDER, .max = 100, .default_value = 50, .format = "%d%%") == 0);
    text_is("v.percent", "50%");
    assert(info("v.percent").step == 5);  // (picked: about 20 steps)
    assert(ADD(.id = "v.small", .type = CEUS_SETTING_SLIDER, .min = 0.5, .max = 3) == 0 && fabs(info("v.small").step - 0.1) < 1e-9);
    text_is("v.small", "0.5");

    assert(ADD(.id = "v.toggle", .type = CEUS_SETTING_TOGGLE, .default_value = 1, .on_change = changed) == 0);
    text_is("v.toggle", "On");
    g_calls = 0;
    assert(ceus_settings_activate("v.toggle") == 0 && g_calls == 1 && g_last == 0 && !strcmp(g_last_id, "v.toggle"));
    text_is("v.toggle", "Off");
    assert(ceus_settings_step("v.toggle", -1, false) == CEUS_SETTINGS_UNCHANGED && ceus_settings_step("v.toggle", -1, true) == 0);
    assert(ceus_settings_set("v.toggle", 5) == CEUS_SETTINGS_UNCHANGED && ceus_settings_get("v.toggle") == 1);

    assert(ADD(.id = "v.choice", .type = CEUS_SETTING_CHOICE, .choices = k_lmh, .choice_count = 3, .default_value = 1) == 0);
    text_is("v.choice", "Medium");
    assert(ceus_settings_step("v.choice", 1, false) == 0 && ceus_settings_step("v.choice", 1, false) == CEUS_SETTINGS_UNCHANGED);
    assert(ceus_settings_step("v.choice", 1, true) == 0 && ceus_settings_get("v.choice") == 0);
    assert(ceus_settings_step("v.choice", -1, true) == 0 && ceus_settings_get("v.choice") == 2);
    assert(ceus_settings_set("v.choice", 99) == CEUS_SETTINGS_UNCHANGED && ceus_settings_set("v.choice", -3) == 0);
    char b[8];
    assert(ceus_settings_choice_text("v.choice", 2, b, sizeof b) && !strcmp(b, "High"));
    assert(!ceus_settings_choice_text("v.choice", 3, b, sizeof b) && !b[0]);

    // text: copied, bad UTF-8 and control characters replaced, cut between characters
    char label[] = "a\xff" "b\tc é", longer[600];
    memset(longer, 0, sizeof longer);
    for (int i = 0; i < 299; i++) memcpy(longer + 2 * i, "é", 2);
    assert(ADD(.id = "v.text", .type = CEUS_SETTING_TOGGLE, .label = label, .description = longer) == 0);
    memset(label, 'x', sizeof label - 1);
    CeusSettingInfo i = info("v.text");
    assert(!strcmp(i.label, "a?b c é") && strlen(i.description) == 510);
}

static double g_ext = 2;
static double ext_get(void *u) { return *(double *)u; }
static void ext_set(double v, void *u) { *(double *)u = v; }
static bool g_enabled = true, g_visible = true;
static bool is_on(void *u) { ceus_settings_generation(); ceus_settings_tab_count(); return g_enabled; }
static bool is_shown(void *u) { return g_visible; }
static void pressed(const char *id, double v, void *u) { *(int *)u += (int)v; }

static void test_callbacks(void) {
    assert(ADD(.id = "c.half", .type = CEUS_SETTING_TOGGLE, .get = ext_get) == CEUS_SETTINGS_ERR_ARGUMENT);
    assert(ADD(.id = "c.ext", .type = CEUS_SETTING_CHOICE, .choices = k_lmh, .choice_count = 3, .get = ext_get, .set = ext_set,
               .user = &g_ext, .enabled = is_on, .visible = is_shown, .flags = CEUS_SETTING_RESTART) == 0);
    assert(ceus_settings_get("c.ext") == 2 && !info("c.ext").restart_pending);
    assert(ceus_settings_set("c.ext", 0) == 0 && g_ext == 0 && info("c.ext").restart_pending);
    g_ext = 77;  // (out of range outside: never an index past the choices)
    text_is("c.ext", "High");
    g_ext = 2;
    assert(!info("c.ext").restart_pending);
    g_enabled = false;
    assert(!info("c.ext").enabled && ceus_settings_step("c.ext", -1, false) == CEUS_SETTINGS_ERR_DISABLED && g_ext == 2);
    assert(ceus_settings_reset("c.ext") == CEUS_SETTINGS_ERR_DISABLED);
    assert(ceus_settings_set("c.ext", 1) == 0 && g_ext == 1);  // (code may always set)
    g_enabled = true, g_visible = false;
    assert(!info("c.ext").visible && ceus_settings_activate("c.ext") == CEUS_SETTINGS_ERR_DISABLED);
    g_visible = true;

    // a callback changing another entry
    assert(ADD(.id = "c.b", .type = CEUS_SETTING_TOGGLE) == 0);
    assert(ADD(.id = "c.a", .type = CEUS_SETTING_TOGGLE, .on_change = changed, .user = "c.b") == 0);
    assert(ceus_settings_activate("c.a") == 0 && ceus_settings_get("c.b") == 1);

    int runs = 0, sure = 0;
    assert(ADD(.id = "c.run", .type = CEUS_SETTING_ACTION, .on_change = pressed, .user = &runs) == 0);
    assert(ADD(.id = "c.sure", .type = CEUS_SETTING_ACTION, .on_change = pressed, .user = &sure, .flags = CEUS_SETTING_CONFIRM) == 0);
    assert(ceus_settings_activate("c.run") == 0 && runs == 1 && ceus_settings_set("c.run", 1) == CEUS_SETTINGS_ERR_ARGUMENT);
    assert(ceus_settings_activate("c.sure") == CEUS_SETTINGS_PRESS_AGAIN && sure == 0);
    text_is("c.sure", "Press again");
    ceus_settings_activate("c.run");  // (something else pressed: back to the first press)
    text_is("c.sure", "");
    assert(ceus_settings_activate("c.sure") == CEUS_SETTINGS_PRESS_AGAIN && ceus_settings_activate("c.sure") == 0 && sure == 1);
    assert(ceus_settings_activate("c.sure") == CEUS_SETTINGS_PRESS_AGAIN && sure == 1);
}

static void test_removal(void) {
    uint32_t g = ceus_settings_generation();
#define MOVED(x) (x, g != ceus_settings_generation() ? (g = ceus_settings_generation(), true) : false)
    int tabs = ceus_settings_tab_count();
    assert(MOVED(ceus_settings_add_tab("rm", "Rm")) && MOVED(ADD(.id = "rm.a", .tab = "rm", .type = CEUS_SETTING_TOGGLE)));
    assert(MOVED(ADD(.id = "rm.b", .tab = "auto", .type = CEUS_SETTING_TOGGLE)) && MOVED(ADD(.id = "rmx.c", .tab = "auto", .type = CEUS_SETTING_TOGGLE)));
    assert(!MOVED(ceus_settings_set("rm.a", 1)) && !MOVED(ceus_settings_get("rm.a")));
    assert(!MOVED(ADD(.id = "rm.a", .type = CEUS_SETTING_TOGGLE)));  // (refused)
    assert(!MOVED(ceus_settings_remove("rm.nobody")) && ceus_settings_remove("rm.nobody") == CEUS_SETTINGS_ERR_UNKNOWN);
    assert(ceus_settings_tab_count() == tabs + 2);
    assert(MOVED(ceus_settings_remove_all("rm")) && ceus_settings_tab_count() == tabs + 1);  // (rmx.c, its tab: another mod's)
    CeusSettingInfo i;
    assert(!ceus_settings_info("rm.a", &i) && !ceus_settings_info("rm.b", &i) && ceus_settings_info("rmx.c", &i));
    assert(ceus_settings_remove_all("rm") == CEUS_SETTINGS_ERR_UNKNOWN && ceus_settings_remove_all("") == CEUS_SETTINGS_ERR_ID);
    assert(MOVED(ceus_settings_remove("rmx.c")) && ceus_settings_tab_count() == tabs);  // (a tab entries made goes with the last)
    assert(ADD(.id = "rm.a", .type = CEUS_SETTING_TOGGLE) == 0 && ceus_settings_get("rm.a") == 1);  // (back: its value too)
}

static _Atomic bool g_stop;
static void *reader(void *u) {
    CeusSettingInfo i;
    CeusSettingTabInfo t;
    while (!g_stop)
        for (int n = ceus_settings_tab_count(), k = 0; k < n; k++)
            if (ceus_settings_tab_info(k, &t))
                for (int j = 0; j < t.entry_count; j++)
                    if (ceus_settings_entry_info(t.id, j, &i)) assert(i.id[0] && i.label[0]), ceus_settings_step(i.id, j & 1 ? 1 : -1, true);
    return NULL;
}
static void *writer(void *u) {
    char id[32], own[8];
    snprintf(own, sizeof own, "th%d", (int)(intptr_t)u);
    for (int round = 0; round < 12; round++) {
        for (int k = 0; k < 12; k++) {
            snprintf(id, sizeof id, "%s.e%d", own, k);
            assert(ADD(.id = id, .tab = "shared", .type = CEUS_SETTING_CHOICE, .choices = k_lmh, .choice_count = 3, .label = id) == 0);
            ceus_settings_set_choices(id, (const char *const[]){"High", "Low"}, NULL, 2);
        }
        if (round < 11) assert(ceus_settings_remove_all(own) == 0);
    }
    return NULL;
}
static void test_threads(void) {
    pthread_t r, w[4];
    pthread_create(&r, NULL, reader, NULL);
    for (int i = 0; i < 4; i++) pthread_create(&w[i], NULL, writer, (void *)(intptr_t)i);
    for (int i = 0; i < 4; i++) pthread_join(w[i], NULL);
    g_stop = true;
    pthread_join(r, NULL);
    assert(ceus_settings_entry_count("shared") == 48);
}

static void test_store(const char *step) {
    static const char *const hml[] = {"High", "Medium", "Low", " Spaced"}, *const pt[] = {"Baixo", "Alto"}, *const keys[] = {"low", "high"};
    if (!strcmp(step, "store1")) {
        ADD(.id = "mymod.grass", .type = CEUS_SETTING_CHOICE, .choices = k_lmh, .choice_count = 3, .default_value = 1);
        ADD(.id = "mymod.fog", .type = CEUS_SETTING_TOGGLE, .default_value = 1);
        ADD(.id = "mymod.size", .type = CEUS_SETTING_SLIDER, .min = 0.5, .max = 3, .step = 0.1, .default_value = 1);
        ADD(.id = "mymod.gone", .type = CEUS_SETTING_CHOICE, .choices = k_lmh, .choice_count = 3, .default_value = 1);
        ADD(.id = "mymod.big", .type = CEUS_SETTING_SLIDER, .max = 10, .default_value = 3);
        assert(ceus_settings_get("mymod.gone") == 1 && ceus_settings_get("mymod.big") == 10);  // (an old choice; out of range)
        assert(ceus_settings_set("mymod.grass", 2) == 0 && ceus_settings_set("mymod.fog", 0) == 0 && ceus_settings_set("mymod.size", 1.7) == 0);
        ADD(.id = "mymod.lang", .type = CEUS_SETTING_CHOICE, .choices = k_lmh, .choice_keys = keys, .choice_count = 2);
        ceus_settings_set("mymod.lang", 1);
    } else {
        ADD(.id = "mymod.grass", .type = CEUS_SETTING_CHOICE, .choices = hml, .choice_count = 4, .default_value = 1);
        ADD(.id = "mymod.fog", .type = CEUS_SETTING_TOGGLE, .default_value = 1);
        ADD(.id = "mymod.size", .type = CEUS_SETTING_SLIDER, .min = 0.5, .max = 3, .step = 0.1, .default_value = 1);
        ADD(.id = "mymod.lang", .type = CEUS_SETTING_CHOICE, .choices = pt, .choice_keys = keys, .choice_count = 2);
        text_is("mymod.grass", "High");  // (reordered: the same choice)
        assert(ceus_settings_get("mymod.grass") == 0 && ceus_settings_get("mymod.fog") == 0 && ceus_settings_get("mymod.size") == 1.7);
        text_is("mymod.lang", "Alto");
        ceus_settings_set("mymod.grass", 3);
        ceus_settings_remove("mymod.grass");
        ADD(.id = "mymod.grass", .type = CEUS_SETTING_CHOICE, .choices = hml, .choice_count = 4, .default_value = 1);
        assert(ceus_settings_get("mymod.grass") == 3);  // (" Spaced")
    }
}

static int chars(const char *s) { int n = 0; for (; *s; s++) n += (*s & 0xc0) != 0x80; return n; }

static void test_rows(bool list) {
    settings_load();
    assert(ADD(.id = "early.a", .tab = "graphics", .type = CEUS_SETTING_TOGGLE) == 0);  // (a mod before Ceus's own)
    ceus_settings_rows_init(), ceus_settings_rows_init();
    ceus_settings_remove_all("early");
    const char *tabs[] = {"video", "graphics", "audio", "controls", "game", "cheats"};
    assert(ceus_settings_tab_count() == N(tabs));
    settings_resolve_defaults(false);
    int total = 0;
    for (int t = 0; t < N(tabs); t++) {
        CeusSettingTabInfo ti;
        assert(ceus_settings_tab_info(t, &ti) && !strcmp(ti.id, tabs[t]) && ti.entry_count > 0);
        if (list) printf("%s (%s)\n", ti.title, ti.id);
        for (int k = 0; k < ti.entry_count; k++, total++) {
            CeusSettingInfo i, j;
            assert(ceus_settings_entry_info(ti.id, k, &i) && !strncmp(i.id, "ceus.", 5));
            if (list) printf("  %-34s %-34s = %s%s | %s\n", i.id, i.label, i.value_text, i.flags & CEUS_SETTING_RESTART ? " [restart]" : "", i.description);
            assert(i.description[0] && chars(i.description) <= 120 && strcmp(i.label, i.id));
            if (i.type == CEUS_SETTING_ACTION) continue;
            if (i.value != i.default_value && strncmp(i.id, "ceus.hdr", 8)) { fprintf(stderr, "%s: %g, default %g\n", i.id, i.value, i.default_value); abort(); }
            // every value sticks and reads back, then the default
            int n = i.type == CEUS_SETTING_TOGGLE ? 2 : i.type == CEUS_SETTING_CHOICE ? i.choice_count : (int)lround((i.max - i.min) / i.step) + 1;
            for (int v = 0; v < n; v++) {
                double x = i.type == CEUS_SETTING_SLIDER ? i.min + v * i.step : v;
                assert(ceus_settings_set(i.id, x) >= 0 && ceus_settings_info(i.id, &j));
                if (fabs(j.value - x) > 1e-5 || !j.value_text[0]) { fprintf(stderr, "%s: set %g, got %g\n", i.id, x, j.value); abort(); }
            }
            ceus_settings_set(i.id, i.min), assert(i.type != CEUS_SETTING_SLIDER || ceus_settings_step(i.id, 1, false) == 0);
            ceus_settings_set(i.id, i.default_value);
        }
    }
    printf("%d entries\n", total);
    if (list) return;
    // side effects and conditions
    assert(g_fullscreen_applied && g_prompts_made && g_background && g_draw_applied);
    ceus_settings_set("ceus.vsync", 1);
    assert(g_settings.vsync == 1 && g_settings.present_fifo);
    ceus_settings_set("ceus.resolution", 0);
    assert(g_settings.res_mode == RES_Q25 && !g_settings.res_auto && info("ceus.upscaler").enabled);
    ceus_settings_set("ceus.resolution", 3);
    assert(g_settings.res_mode == RES_MATCH && !info("ceus.upscaler").enabled && !info("ceus.xess_quality").visible);
    ceus_settings_set("ceus.upscaler", 3);
    assert(g_settings.upscaler == UPSCALE_XESS && !g_settings.upscaler_auto && info("ceus.xess_quality").visible);
    ceus_settings_set("ceus.upscaler", 0);
    assert(g_settings.upscaler == g_default_upscaler && g_settings.upscaler_auto);
    assert(!info("ceus.hdr").enabled && !info("ceus.hdr_peak").visible);
    g_hdr_state = 1;
    assert(info("ceus.hdr").enabled);
    assert(!info("ceus.shadow_sharpness").enabled && ceus_settings_set("ceus.shadow_resolution", 1) == 0);
    assert(info("ceus.shadow_sharpness").enabled && info("ceus.shadow_resolution").restart_pending);
    ceus_settings_set("ceus.volume", 250);
    assert(fabsf(g_settings.volume - 2.5f) < 1e-6f);
    text_is("ceus.volume", "250%");
    text_is("ceus.fov", "60°");
    g_discord = false;
    assert(!info("ceus.discord").visible);
    assert(!info("ceus.mouse_reset").visible && ceus_settings_set("ceus.mouse_left", 0) == 0 && g_bind_mouse[0] == -1);
    assert(info("ceus.mouse_reset").visible && ceus_settings_activate("ceus.mouse_reset") == 0 && g_bind_mouse[0] == BIND_ZR);
    CeusSettingInfo i;
    assert(!ceus_settings_info("ceus.cheat.0", &i) && info("ceus.cheat.1").enabled && !info("ceus.cheat.3").visible);
    assert(!info("ceus.cheat.4").enabled && !info("ceus.cheat.5").enabled);
    assert(ceus_settings_activate("ceus.cheat.2") == 0 && g_cheat_on[2] && info("ceus.cheat.2").restart_pending);
    assert(ceus_settings_activate("ceus.quit") == CEUS_SETTINGS_PRESS_AGAIN && !g_quit && ceus_settings_activate("ceus.quit") == 0 && g_quit == 1);
}

int main(int argc, char **argv) {
    assert(argc == 2);
    if (!strncmp(argv[1], "store", 5)) test_store(argv[1]);
    else if (!strcmp(argv[1], "unreadable")) {  // (the file is a folder: values work, nothing is written over it)
        assert(ADD(.id = "u.a", .type = CEUS_SETTING_TOGGLE) == 0 && ceus_settings_set("u.a", 1) == 0 && ceus_settings_get("u.a") == 1);
    } else if (!strcmp(argv[1], "rows") || !strcmp(argv[1], "list")) test_rows(argv[1][0] == 'l');
    else if (!strcmp(argv[1], "nocheats")) {
        g_ncheats = 0;
        ceus_settings_rows_init();
        assert(ceus_settings_entry_count("cheats") == 1 && !info("ceus.cheats_none").enabled);
    } else test_ids(), test_tabs(), test_values(), test_callbacks(), test_removal(), test_threads();
    return 0;
}
