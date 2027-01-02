// Comprehensive offline test for CEUS_SETTING_KEY (runtime/settings_api.c + runtime/ceus_settings_rows.c +
// runtime/settings.c): keyboard/mouse/controller rebinding, "Press a key..." capture + press/release isolation,
// Esc & 5s timeout cancel, reserved keys (Enter/Escape/F1/F11/F12/Guide), Ceus swap vs mod share conflicts,
// CEUS_KEY_CONSUME hiding, OSK/capture suppression, Restore Defaults, restart persistence (ceus.ini +
// mod-settings.ini), V1 ABI compatibility, and a complete example mod.
#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <SDL3/SDL.h>

#include "input_bind.h"
#include "settings.h"
#include "settings_api.h"

// ---- minimal runtime stubs matching runtime/hle/bindings.c for real ceus.ini persistence
static const int16_t k_pad_def[BIND_PAD_COUNT] = {
    SDL_GAMEPAD_BUTTON_EAST, SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_NORTH, SDL_GAMEPAD_BUTTON_WEST,
    SDL_GAMEPAD_BUTTON_LEFT_STICK, SDL_GAMEPAD_BUTTON_RIGHT_STICK, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER,
    SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, PADB_LTRIGGER, PADB_RTRIGGER, SDL_GAMEPAD_BUTTON_START, SDL_GAMEPAD_BUTTON_BACK,
    SDL_GAMEPAD_BUTTON_DPAD_LEFT, SDL_GAMEPAD_BUTTON_DPAD_UP, SDL_GAMEPAD_BUTTON_DPAD_RIGHT, SDL_GAMEPAD_BUTTON_DPAD_DOWN};
static const int16_t k_key_def[BIND_KEY_COUNT] = {
    SDL_SCANCODE_K, SDL_SCANCODE_J, SDL_SCANCODE_L, SDL_SCANCODE_I, SDL_SCANCODE_F, SDL_SCANCODE_KP_0,
    SDL_SCANCODE_Q, SDL_SCANCODE_E, SDL_SCANCODE_1, SDL_SCANCODE_3, SDL_SCANCODE_RETURN, SDL_SCANCODE_BACKSPACE,
    SDL_SCANCODE_LEFT, SDL_SCANCODE_UP, SDL_SCANCODE_RIGHT, SDL_SCANCODE_DOWN,
    SDL_SCANCODE_W, SDL_SCANCODE_S, SDL_SCANCODE_A, SDL_SCANCODE_D, SDL_SCANCODE_KP_8, SDL_SCANCODE_KP_5,
    SDL_SCANCODE_KP_4, SDL_SCANCODE_KP_6};
static const int16_t k_mouse_def[MOUSEB_COUNT] = {BIND_ZR, BIND_ZL, -1, -1, -1};
static const char *const k_slot_ini[BIND_KEY_COUNT] = {
    "a", "b", "x", "y", "lstick", "rstick", "l", "r", "zl", "zr", "plus", "minus", "left", "up", "right", "down",
    "ls_up", "ls_down", "ls_left", "ls_right", "rs_up", "rs_down", "rs_left", "rs_right"};
static const char *const k_mouse_ini[MOUSEB_COUNT] = {"left", "right", "middle", "x1", "x2"};
static const char *const k_pad_ini[PADB_HOST_COUNT] = {
    "south", "east", "west", "north", "back", "guide", "start", "lstick", "rstick", "lshoulder", "rshoulder",
    "dpad_up", "dpad_down", "dpad_left", "dpad_right", "misc1", "rpaddle1", "lpaddle1", "rpaddle2", "lpaddle2",
    "touchpad", "misc2", "misc3", "misc4", "misc5", "misc6", "ltrigger", "rtrigger"};

int16_t g_bind_pad[BIND_PAD_COUNT];
int16_t g_bind_key[BIND_KEY_COUNT];
int16_t g_bind_mouse[MOUSEB_COUNT];

static void binds_init_defaults(void) {
    memcpy(g_bind_pad, k_pad_def, sizeof g_bind_pad);
    memcpy(g_bind_key, k_key_def, sizeof g_bind_key);
    memcpy(g_bind_mouse, k_mouse_def, sizeof g_bind_mouse);
}
int bind_pad_default(int s) { return s >= 0 && s < BIND_PAD_COUNT ? k_pad_def[s] : -1; }
int bind_key_default(int s) { return s >= 0 && s < BIND_KEY_COUNT ? k_key_def[s] : 0; }
int bind_mouse_default(int m) { return m >= 0 && m < MOUSEB_COUNT ? k_mouse_def[m] : -1; }
bool bind_mouse_is_default(void) { return !memcmp(g_bind_mouse, k_mouse_def, sizeof g_bind_mouse); }
void bind_mouse_reset(void) { memcpy(g_bind_mouse, k_mouse_def, sizeof g_bind_mouse); }
const char *bind_input_name(int s) { return s >= 0 && s < BIND_KEY_COUNT ? k_slot_ini[s] : "?"; }

bool bind_settings_load(const char *key, const char *val) {
    if (!strncmp(key, "bind_mouse_", 11)) {
        for (int m = 0; m < MOUSEB_COUNT; m++) {
            if (strcmp(key + 11, k_mouse_ini[m])) continue;
            g_bind_mouse[m] = -1;
            if (strcmp(val, "none"))
                for (int s = 0; s < BIND_PAD_COUNT; s++) if (!strcmp(val, k_slot_ini[s])) g_bind_mouse[m] = (int16_t)s;
        }
        return true;
    }
    bool pad = !strncmp(key, "bind_pad_", 9), kb = !strncmp(key, "bind_key_", 9);
    if (!pad && !kb) return false;
    for (int i = 0; i < (pad ? BIND_PAD_COUNT : BIND_KEY_COUNT); i++) {
        if (strcmp(key + 9, k_slot_ini[i])) continue;
        if (pad) {
            for (int h = 0; h < PADB_HOST_COUNT; h++) if (!strcmp(val, k_pad_ini[h])) g_bind_pad[i] = (int16_t)h;
        } else {
            g_bind_key[i] = strcmp(val, "none") ? (int16_t)ceus_settings_key_to_scancode(val) : 0;
        }
    }
    return true;
}

void bind_settings_save(FILE *f) {
    for (int i = 0; i < BIND_PAD_COUNT; i++)
        if (g_bind_pad[i] != k_pad_def[i] && g_bind_pad[i] >= 0 && g_bind_pad[i] < PADB_HOST_COUNT)
            fprintf(f, "bind_pad_%s = %s\n", k_slot_ini[i], k_pad_ini[g_bind_pad[i]]);
    for (int i = 0; i < BIND_KEY_COUNT; i++)
        if (g_bind_key[i] != k_key_def[i]) {
            const char *nm = ceus_settings_key_from_scancode(g_bind_key[i]);
            fprintf(f, "bind_key_%s = %s\n", k_slot_ini[i], nm && *nm ? nm : "none");
        }
    for (int m = 0; m < MOUSEB_COUNT; m++)
        if (g_bind_mouse[m] != k_mouse_def[m])
            fprintf(f, "bind_mouse_%s = %s\n", k_mouse_ini[m], g_bind_mouse[m] >= 0 ? k_slot_ini[g_bind_mouse[m]] : "none");
}

void menu_apply_fullscreen(void) {}
void launcher_prompts_refresh(void) {}
void input_apply_background(void) {}
void ceus_draw_distance_apply_live(bool (*stop)(void)) { (void)stop; }
void ceus_cheats_save(void) {}
bool instant_text_available(void) { return false; }
bool discord_presence_available(void) { return false; }
void discord_presence_start(void) {}
int vk_hdr_state(void) { return 0; }
bool SDLCALL SDL_PushEvent(SDL_Event *e) { (void)e; return true; }
int SDLCALL SDL_GetNumLogicalCPUCores(void) { return 8; }
int SDLCALL SDL_GetSystemRAM(void) { return 16384; }
void ceus_cheats_load(void) {}
int ceus_cheats_count(void) { return 0; }
bool light_ao_available(void) { return true; }
const char *ceus_cheats_name(int i) { (void)i; return ""; }
bool ceus_cheats_is_code(int i) { (void)i; return false; }
bool ceus_cheats_is_master(int i) { (void)i; return false; }
bool ceus_cheats_is_bad(int i) { (void)i; return false; }
bool ceus_cheats_is_incompatible(int i) { (void)i; return false; }
bool ceus_cheats_on(int i) { (void)i; return false; }
void ceus_cheats_set(int i, bool on) { (void)i; (void)on; }
bool rt_resource(const char *name, const char *dev_rel, char *out, size_t n) { (void)name; (void)dev_rel; (void)out; (void)n; return false; }

// ---- Example mod (mirrors docs/mods/key-binds.md)
static bool g_map_open;
static int g_map_presses, g_map_releases;
static void on_map_key(const char *id, bool pressed, void *user) {
    assert(!strcmp(id, "mymod.toggle_map"));
    (void)user;
    if (pressed) { g_map_open = !g_map_open; g_map_presses++; }
    else g_map_releases++;
}

static int g_cam_presses, g_cam_releases;
static void on_cam_key(const char *id, bool pressed, void *user) {
    assert(!strcmp(id, "mymod.camera"));
    (void)user;
    if (pressed) g_cam_presses++;
    else g_cam_releases++;
}

static void register_example_mods(void) {
    assert(ceus_settings_api_version() >= 2);
    ceus_settings_add_tab("mymod", "My Mod");
    assert(ceus_settings_add(&(CeusSetting){
        .size = sizeof(CeusSetting),
        .id = "mymod.toggle_map", .tab = "mymod",
        .label = "Toggle map", .description = "Opens or closes the mod map overlay.",
        .type = CEUS_SETTING_KEY, .flags = CEUS_KEY_CONSUME,
        .default_key = "M", .default_pad = NULL,
        .on_key = on_map_key}) == CEUS_SETTINGS_OK);
    assert(ceus_settings_add(&(CeusSetting){
        .size = sizeof(CeusSetting),
        .id = "mymod.camera", .tab = "mymod",
        .label = "Free camera", .description = "Toggles free camera mode.",
        .type = CEUS_SETTING_KEY,
        .default_key = "Space", .default_pad = "R",
        .on_key = on_cam_key}) == CEUS_SETTINGS_OK);
    assert(ceus_settings_add(&(CeusSetting){
        .size = sizeof(CeusSetting),
        .id = "mymod.clear", .tab = "mymod",
        .label = "Optional action", .description = "Can be unbound.",
        .type = CEUS_SETTING_KEY,
        .default_key = "G", .default_pad = NULL}) == CEUS_SETTINGS_OK);
}

static void test_v1_abi(void) {
    // A compiled V1 mod only supplies fields up to `user` (SETTING_V1_SIZE).
    size_t v1_size = offsetof(CeusSetting, user) + sizeof(void *);
    CeusSetting s;
    memset(&s, 0xaa, sizeof s);
    s.size = (uint32_t)v1_size;
    s.id = "v1mod.flag";
    s.tab = "v1mod";
    s.label = "V1 Toggle";
    s.description = "Legacy V1 mod setting.";
    s.type = CEUS_SETTING_TOGGLE;
    s.flags = 0;
    s.order = 0;
    s.choices = NULL;
    s.choice_keys = NULL;
    s.choice_count = 0;
    s.min = s.max = s.step = 0;
    s.format = s.min_text = NULL;
    s.default_value = 1;
    s.get = NULL;
    s.set = NULL;
    s.on_change = NULL;
    s.enabled = NULL;
    s.visible = NULL;
    s.user = NULL;
    assert(ceus_settings_add(&s) == CEUS_SETTINGS_OK);
    assert(ceus_settings_get("v1mod.flag") == 1.0);
    assert(ceus_settings_remove_all("v1mod") == CEUS_SETTINGS_OK);
}

static void test_unit(void) {
    binds_init_defaults();
    settings_load();
    ceus_settings_rows_init();
    test_v1_abi();
    register_example_mods();

    // Reserved keys rejected on registration, programmatic set, and capture
    const char *reserved[] = {"Return", "Enter", "Keypad Enter", "Escape", "Esc", "F1", "F11", "F12", "Guide"};
    for (int i = 0; i < (int)(sizeof reserved / sizeof *reserved); i++)
        assert(ceus_settings_key_is_reserved(reserved[i]));
    assert(!ceus_settings_key_is_reserved("Home"));
    assert(!ceus_settings_key_is_reserved("Space"));
    assert(!ceus_settings_key_is_reserved("MouseLeft"));
    assert(!ceus_settings_key_is_reserved("R"));

    assert(ceus_settings_add(&(CeusSetting){
        .size = sizeof(CeusSetting), .id = "bad.enter", .type = CEUS_SETTING_KEY, .default_key = "Enter"}) == CEUS_SETTINGS_ERR_RESERVED);
    assert(ceus_settings_add(&(CeusSetting){
        .size = sizeof(CeusSetting), .id = "bad.esc", .type = CEUS_SETTING_KEY, .default_key = "Escape"}) == CEUS_SETTINGS_ERR_RESERVED);
    assert(ceus_settings_add(&(CeusSetting){
        .size = sizeof(CeusSetting), .id = "bad.f11", .type = CEUS_SETTING_KEY, .default_key = "F11"}) == CEUS_SETTINGS_ERR_RESERVED);
    assert(ceus_settings_add(&(CeusSetting){
        .size = sizeof(CeusSetting), .id = "bad.f12", .type = CEUS_SETTING_KEY, .default_key = "F12"}) == CEUS_SETTINGS_ERR_RESERVED);
    assert(ceus_settings_add(&(CeusSetting){
        .size = sizeof(CeusSetting), .id = "bad.guide", .type = CEUS_SETTING_KEY, .default_pad = "Guide"}) == CEUS_SETTINGS_ERR_RESERVED);
    assert(ceus_settings_key_set("mymod.toggle_map", "Enter", NULL) == CEUS_SETTINGS_ERR_RESERVED);
    assert(ceus_settings_key_set("mymod.toggle_map", "F12", NULL) == CEUS_SETTINGS_ERR_RESERVED);
    assert(ceus_settings_key_set("mymod.toggle_map", NULL, "Guide") == CEUS_SETTINGS_ERR_RESERVED);

    // Default bindings & value_text formatting
    CeusSettingInfo info;
    assert(ceus_settings_info("mymod.camera", &info) && !strcmp(info.value_text, "Space / R"));
    assert(ceus_settings_info("mymod.toggle_map", &info) && !strcmp(info.value_text, "M"));
    assert(ceus_settings_info("ceus.bind.a", &info) && !strcmp(info.value_text, "K / A"));
    assert(ceus_settings_info("ceus.bind.zr", &info) && !strcmp(info.value_text, "3 + MouseLeft / ZR"));

    // Example mod press/held/release + CEUS_KEY_CONSUME hiding
    assert(!ceus_settings_key_held("mymod.toggle_map") && !g_map_open);
    assert(ceus_settings_key_input("M", false, true) == true);   // CEUS_KEY_CONSUME hides M from game
    assert(ceus_settings_key_is_consumed("M", false) == true);
    assert(ceus_settings_key_held("mymod.toggle_map") == true && ceus_settings_get("mymod.toggle_map") == 1.0);
    assert(g_map_open == true && g_map_presses == 1 && g_map_releases == 0);
    assert(ceus_settings_key_input("M", false, false) == false);
    assert(ceus_settings_key_is_consumed("M", false) == false);
    assert(ceus_settings_key_held("mymod.toggle_map") == false && g_map_releases == 1);

    // Non-consume mod key: fires callbacks, held on either keyboard or pad, does NOT hide from game
    assert(ceus_settings_key_input("Space", false, true) == false);
    assert(!ceus_settings_key_is_consumed("Space", false));
    assert(ceus_settings_key_held("mymod.camera") && g_cam_presses == 1);
    assert(ceus_settings_key_input("R", true, true) == false);   // holding both -> no duplicate press edge
    assert(g_cam_presses == 1 && g_cam_releases == 0);
    assert(ceus_settings_key_input("Space", false, false) == false);
    assert(ceus_settings_key_held("mymod.camera") && g_cam_releases == 0);  // still held via pad R
    assert(ceus_settings_key_input("R", true, false) == false);
    assert(!ceus_settings_key_held("mymod.camera") && g_cam_releases == 1);

    // OSK / text-input suppression: releases currently held mod key cleanly & ignores presses while suppressed
    assert(ceus_settings_key_input("M", false, true) == true);
    assert(ceus_settings_key_held("mymod.toggle_map") && g_map_presses == 2 && g_map_releases == 1);
    ceus_settings_key_set_suppressed(true);
    assert(ceus_settings_key_suppressed());
    assert(!ceus_settings_key_held("mymod.toggle_map") && g_map_releases == 2);
    assert(!ceus_settings_key_is_consumed("M", false));
    assert(ceus_settings_key_input("Space", false, true) == false);
    assert(!ceus_settings_key_held("mymod.camera") && g_cam_presses == 1);  // ignored during OSK
    ceus_settings_key_input("Space", false, false);
    ceus_settings_key_input("M", false, false);
    ceus_settings_key_set_suppressed(false);
    assert(!ceus_settings_key_suppressed());

    // Capture suppresses active mod keys, checks default 5000ms deadline, isolates press+release, cancels on Esc
    int ms = 0;
    char cap_id[96] = "";
    assert(ceus_settings_key_capture_begin("mymod.toggle_map") == CEUS_SETTINGS_OK);
    assert(ceus_settings_key_capture_active(cap_id, (int)sizeof cap_id, &ms));
    assert(!strcmp(cap_id, "mymod.toggle_map") && ms > 4000 && ms <= CEUS_KEY_CAPTURE_MS);
    assert(ceus_settings_info("mymod.toggle_map", &info) && !strcmp(info.value_text, "Press a key..."));
    assert(ceus_settings_key_suppressed());
    // Reserved key during capture rejected and consumed
    assert(ceus_settings_key_input("F11", false, true) == true);
    assert(ceus_settings_key_capture_active(NULL, 0, NULL));
    assert(ceus_settings_key_last_result(NULL, 0, NULL, 0, NULL) == CEUS_KEY_CAP_RESERVED);
    // Esc cancels cleanly and consumes both press and release
    assert(ceus_settings_key_input("Escape", false, true) == true);
    assert(!ceus_settings_key_capture_active(NULL, 0, NULL));
    assert(ceus_settings_key_last_result(NULL, 0, NULL, 0, NULL) == CEUS_KEY_CAP_CANCELLED);
    assert(ceus_settings_key_input("Escape", false, false) == true);  // release consumed!

    // Keyboard + Mouse + Controller capture + press/release isolation + conflict rules
    // 1) Core + core swap (Button A takes J -> Button B swaps to K)
    assert(ceus_settings_key_capture_begin("ceus.bind.a") == CEUS_SETTINGS_OK);
    assert(ceus_settings_key_input("J", false, true) == true);
    assert(!ceus_settings_key_capture_active(NULL, 0, NULL));
    assert(ceus_settings_key_input("J", false, false) == true);  // matching release swallowed!
    char conf[128] = "";
    assert(ceus_settings_key_last_result(NULL, 0, conf, (int)sizeof conf, NULL) == CEUS_KEY_CAP_SWAPPED);
    assert(!strcmp(conf, "Button B"));
    assert(g_bind_key[BIND_A] == SDL_SCANCODE_J && g_bind_key[BIND_B] == SDL_SCANCODE_K);

    // 2) Core + core controller button swap (Button A takes B -> Button B takes A)
    assert(ceus_settings_key_capture_begin("ceus.bind.a") == CEUS_SETTINGS_OK);
    assert(ceus_settings_key_input("B", true, true) == true);
    assert(ceus_settings_key_input("B", true, false) == true);
    assert(ceus_settings_key_last_result(NULL, 0, conf, (int)sizeof conf, NULL) == CEUS_KEY_CAP_SWAPPED);
    assert(g_bind_pad[BIND_A] == SDL_GAMEPAD_BUTTON_SOUTH && g_bind_pad[BIND_B] == SDL_GAMEPAD_BUTTON_EAST);

    // 3) Mouse button rebind on core control (Button A gets MouseX1, keeps keyboard J)
    assert(ceus_settings_key_capture_begin("ceus.bind.a") == CEUS_SETTINGS_OK);
    assert(ceus_settings_key_input("MouseX1", false, true) == true);
    assert(ceus_settings_key_input("MouseX1", false, false) == true);
    assert(g_bind_mouse[MOUSEB_X1] == BIND_A && g_bind_key[BIND_A] == SDL_SCANCODE_J);
    assert(ceus_settings_info("ceus.bind.a", &info) && !strcmp(info.value_text, "J + MouseX1 / B"));

    // 4) Mod + core conflict warns and shares (mymod.toggle_map binds K, which Button B uses)
    CeusSettingKeyConflict cinfo;
    assert(ceus_settings_key_conflict("mymod.toggle_map", "K", false, &cinfo) && cinfo.is_core && !strcmp(cinfo.id, "ceus.bind.b"));
    assert(ceus_settings_key_capture_begin("mymod.toggle_map") == CEUS_SETTINGS_OK);
    assert(ceus_settings_key_input("K", false, true) == true);
    assert(ceus_settings_key_input("K", false, false) == true);
    assert(ceus_settings_key_last_result(NULL, 0, conf, (int)sizeof conf, NULL) == CEUS_KEY_CAP_SHARED);
    assert(!strcmp(conf, "Button B"));
    assert(g_bind_key[BIND_B] == SDL_SCANCODE_K);  // Ceus binding untouched!

    // 5) Mod + mod conflict warns and shares (mymod.camera binds K too)
    assert(ceus_settings_key_set("mymod.camera", "K", NULL) == CEUS_SETTINGS_CONFLICT);
    assert(ceus_settings_key_last_result(NULL, 0, conf, (int)sizeof conf, NULL) == CEUS_KEY_CAP_SHARED);
    assert(!strcmp(conf, "Button B") || !strcmp(conf, "Toggle map"));
    // Both mod keys react to K!
    int mp = g_map_presses, cp = g_cam_presses;
    ceus_settings_key_input("K", false, true);
    assert(g_map_presses == mp + 1 && g_cam_presses == cp + 1);
    ceus_settings_key_input("K", false, false);

    // 6) Keyboard-only row (ceus.bind.ls_up has CEUS_KEY_NO_PAD) ignores controller buttons
    assert(ceus_settings_key_set("ceus.bind.ls_up", NULL, "R") == CEUS_SETTINGS_ERR_ARGUMENT);
    assert(ceus_settings_key_capture_begin("ceus.bind.ls_up") == CEUS_SETTINGS_OK);
    assert(ceus_settings_key_input("R", true, true) == true);
    assert(ceus_settings_key_capture_active(NULL, 0, NULL));  // still capturing!
    ceus_settings_key_capture_cancel();

    // 7) Restore Defaults restores every key cleanly
    assert(ceus_settings_reset("ceus.bind.a") == CEUS_SETTINGS_OK);
    assert(ceus_settings_reset("ceus.bind.b") >= 0);
    assert(ceus_settings_reset("ceus.mouse_x1") == CEUS_SETTINGS_OK);
    assert(ceus_settings_reset("mymod.toggle_map") == CEUS_SETTINGS_OK);
    assert(ceus_settings_reset("mymod.camera") == CEUS_SETTINGS_OK);
    assert(g_bind_key[BIND_A] == SDL_SCANCODE_K && g_bind_pad[BIND_A] == SDL_GAMEPAD_BUTTON_EAST);
    assert(g_bind_key[BIND_B] == SDL_SCANCODE_J && g_bind_pad[BIND_B] == SDL_GAMEPAD_BUTTON_SOUTH);
    assert(g_bind_mouse[MOUSEB_X1] == -1);
    char kbuf[64], pbuf[32];
    assert(ceus_settings_key_get("mymod.toggle_map", kbuf, sizeof kbuf, pbuf, sizeof pbuf) && !strcmp(kbuf, "M") && !pbuf[0]);
    assert(ceus_settings_key_get("mymod.camera", kbuf, sizeof kbuf, pbuf, sizeof pbuf) && !strcmp(kbuf, "Space") && !strcmp(pbuf, "R"));
    printf("unit ok\n");
}

static void test_timeout(void) {
    // Run with CEUS_KEY_CAPTURE_MS=80 to verify real monotonic timeout expiry cleanly.
    assert(ceus_settings_add(&(CeusSetting){
        .size = sizeof(CeusSetting), .id = "to.key", .type = CEUS_SETTING_KEY, .default_key = "T"}) == CEUS_SETTINGS_OK);
    assert(ceus_settings_key_capture_begin("to.key") == CEUS_SETTINGS_OK);
    assert(ceus_settings_key_capture_active(NULL, 0, NULL));
    usleep(140000);
    assert(!ceus_settings_key_capture_active(NULL, 0, NULL));
    char rid[96] = "";
    assert(ceus_settings_key_last_result(rid, (int)sizeof rid, NULL, 0, NULL) == CEUS_KEY_CAP_TIMEOUT);
    assert(!strcmp(rid, "to.key"));
    char kbuf[64] = "";
    assert(ceus_settings_key_get("to.key", kbuf, sizeof kbuf, NULL, 0) && !strcmp(kbuf, "T"));
    printf("timeout ok\n");
}

static void test_persist_save(void) {
    binds_init_defaults();
    settings_load();
    ceus_settings_rows_init();
    register_example_mods();
    // Rebind Ceus controls (keyboard, controller, mouse) and mod keys (single key, dual key+pad, unbound)
    assert(ceus_settings_key_set("ceus.bind.a", "Z", "R") >= 0);
    assert(ceus_settings_key_set("ceus.bind.b", "MouseX2", NULL) >= 0);
    assert(ceus_settings_key_set("mymod.toggle_map", "H", NULL) >= 0);
    assert(ceus_settings_key_set("mymod.camera", "MouseX1", "ZL") >= 0);
    assert(ceus_settings_key_set("mymod.clear", "None", "None") >= 0);
    settings_finish();
    printf("save ok\n");
}

static void test_persist_load(void) {
    binds_init_defaults();
    settings_load();
    ceus_settings_rows_init();
    register_example_mods();
    // Verify Ceus controls survived restart from ceus.ini
    assert(g_bind_key[BIND_A] == SDL_SCANCODE_Z);
    assert(g_bind_pad[BIND_A] == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER);
    assert(g_bind_pad[BIND_R] == SDL_GAMEPAD_BUTTON_EAST);  // swapped partner persisted too!
    assert(g_bind_mouse[MOUSEB_X2] == BIND_B);
    // Verify mod keys survived restart from mod-settings.ini and react to new keys
    char kbuf[64], pbuf[32];
    assert(ceus_settings_key_get("mymod.toggle_map", kbuf, sizeof kbuf, pbuf, sizeof pbuf) && !strcmp(kbuf, "H") && !pbuf[0]);
    assert(ceus_settings_key_get("mymod.camera", kbuf, sizeof kbuf, pbuf, sizeof pbuf) && !strcmp(kbuf, "MouseX1") && !strcmp(pbuf, "ZL"));
    assert(ceus_settings_key_get("mymod.clear", kbuf, sizeof kbuf, pbuf, sizeof pbuf) && !kbuf[0] && !pbuf[0]);
    // Example mod reacts to rebound key H (not old M)
    assert(ceus_settings_key_input("M", false, true) == false && !g_map_open);
    ceus_settings_key_input("M", false, false);
    assert(ceus_settings_key_input("H", false, true) == true && g_map_open && ceus_settings_key_held("mymod.toggle_map"));
    ceus_settings_key_input("H", false, false);
    assert(!ceus_settings_key_held("mymod.toggle_map"));
    // Camera reacts to rebound MouseX1 and ZL
    ceus_settings_key_input("MouseX1", false, true);
    assert(ceus_settings_key_held("mymod.camera") && g_cam_presses == 1);
    ceus_settings_key_input("MouseX1", false, false);
    ceus_settings_key_input("ZL", true, true);
    assert(ceus_settings_key_held("mymod.camera") && g_cam_presses == 2);
    ceus_settings_key_input("ZL", true, false);
    printf("load ok\n");
}

int main(int argc, char **argv) {
    assert(argc == 2);
    if (!strcmp(argv[1], "unit")) test_unit();
    else if (!strcmp(argv[1], "timeout")) test_timeout();
    else if (!strcmp(argv[1], "save")) test_persist_save();
    else if (!strcmp(argv[1], "load")) test_persist_load();
    else return 2;
    return 0;
}
