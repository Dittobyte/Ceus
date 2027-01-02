// The sticks nobody is touching: the real runtime/hle/input.c with a fake controller. No game, no window.
// Build + run: clang -std=gnu11 -O1 -Iruntime $(pkg-config --cflags sdl3) tools/test_stick_rest.c runtime/hle/bindings.c
//              $(pkg-config --libs sdl3) -lm -o build/test-stick-rest && build/test-stick-rest
#include <SDL3/SDL.h>
#include "../runtime/hle.h"
#undef HLE_FUNC
#define HLE_FUNC(sym, fn) static void fn(Cpu *c)
#undef RT_ON_RESET
#define RT_ON_RESET(fn) static void fn(void)
#include "../runtime/hle/input.c"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

// The fake controller, and what input.c asks the rest of the program
static Sint16 axis[SDL_GAMEPAD_AXIS_COUNT];
static bool button[SDL_GAMEPAD_BUTTON_COUNT], menu, capture;
Settings g_settings;
Sint16 SDL_GetGamepadAxis(SDL_Gamepad *p, SDL_GamepadAxis a) { return axis[a]; }
bool SDL_GetGamepadButton(SDL_Gamepad *p, SDL_GamepadButton b) { return button[b]; }
SDL_WindowFlags SDL_GetWindowFlags(SDL_Window *w) { return 0; }
bool menu_input_captured(void) { return menu; }
bool menu_is_open(void) { return menu; }
bool ceus_settings_key_capture_active(char *id, int cap, int *left) { return capture; }
const char *ceus_settings_key_from_scancode(int sc) { return ""; }
const char *ceus_settings_key_from_mouse(int m) { return ""; }
const char *ceus_settings_key_from_pad(int b) { return ""; }
bool ceus_settings_key_input(const char *n, bool pad_, bool down) { return false; }
bool ceus_settings_key_is_consumed(const char *n, bool pad_) { return false; }
void ceus_settings_key_set_suppressed(bool on) {}
int cheats_link_health(int *max) { return 0; }
int game_in_play(void) { return 0; }
void perfmon_cycle_mode(void) {}
void watch_arm(void) {}
int settings_on_steam_deck(void) { return 0; }
void settings_save(void) {}
int32_t g_test_lx, g_test_ly;
uint64_t g_test_stick_until, g_test_buttons, g_test_buttons_until;
char g_window_shot_request[256];

static void stick(int x, int y) { axis[SDL_GAMEPAD_AXIS_LEFTX] = (Sint16)x, axis[SDL_GAMEPAD_AXIS_LEFTY] = (Sint16)y; }
static void moved(void) {  // (the event, as ui_run hands it on: the menu keeps it while it is up)
    if (!menu && !capture) recompute_pad();
}

int main(void) {
    SDL_Window *w = (SDL_Window *)1;
    pad = (SDL_Gamepad *)1;
    // Pushed up as the menu (then: a key capture) comes up, let go in it: at rest again once it closes
    for (int i = 0; i < 2; i++) {
        bool *over = i ? &capture : &menu;
        stick(0, -30000), button[SDL_GAMEPAD_BUTTON_SOUTH] = true, moved(), input_mouse_update(w);
        CHECK(pad_ly == 30000 && pad_buttons, "pushed: %d", pad_ly);
        *over = true, input_mouse_update(w);
        stick(0, 0), button[SDL_GAMEPAD_BUTTON_SOUTH] = false, moved(), input_mouse_update(w);
        *over = false, input_mouse_update(w);
        CHECK(pad_ly == 0, "let go in the %s: still %d", i ? "key capture" : "menu", pad_ly);
        CHECK(!pad_buttons, "button let go in the %s", i ? "key capture" : "menu");
        // The button that closes it, still down: no press for the game, whatever else the pad reports, until pressed anew
        *over = true, input_mouse_update(w);
        button[SDL_GAMEPAD_BUTTON_EAST] = true, moved(), *over = false, input_mouse_update(w);
        CHECK(!pad_buttons, "the closing button reached the game");
        stick(0, -20000), moved();
        CHECK(!pad_buttons && pad_ly == 20000, "the closing button reached the game with the stick");
        button[SDL_GAMEPAD_BUTTON_EAST] = false, moved(), button[SDL_GAMEPAD_BUTTON_EAST] = true, moved();
        CHECK(pad_buttons, "pressed again: lost");
        button[SDL_GAMEPAD_BUTTON_EAST] = false, stick(0, 0), moved();
    }
    if (getenv("CEUS_STICK_DEADZONE") && !atoi(getenv("CEUS_STICK_DEADZONE"))) {
        stick(-300, -1), moved();
        CHECK(pad_lx == -300 && pad_ly == 1, "off: %d/%d", pad_lx, pad_ly);
        printf(fails ? "%d FAILED\n" : "PASS: dead zone off\n", fails);
        return fails != 0;
    }
    // The dead zone: a resting stick's offset (and the -1 SDL reads as "up" at the exact centre) is nothing held, in every
    // direction; from 20 % on the value is the controller's own; no jump and never backwards in between
    static const int rest[][2] = {{0, -1}, {0, -300}, {0, -1500}, {1100, -900}, {-2200, 2200}, {3200, 0}};
    for (unsigned i = 0; i < sizeof rest / sizeof *rest; i++) {
        stick(rest[i][0], rest[i][1]), moved();
        CHECK(!pad_lx && !pad_ly, "at rest %d/%d: %d/%d", rest[i][0], rest[i][1], pad_lx, pad_ly);
    }
    for (int v = 0, last = 0; v <= 32767; v++) {
        stick(0, -v), moved();
        CHECK(pad_ly >= last && pad_ly - last <= 3, "%d: from %d to %d", v, last, pad_ly);
        if (v >= 6554) CHECK(pad_ly == v, "%d changed to %d", v, pad_ly);
        last = pad_ly;
    }
    stick(-32768, -32768), moved();
    CHECK(pad_lx == -32768 && pad_ly == 32768, "full tilt %d/%d", pad_lx, pad_ly);
    stick(4000, -3000), moved();  // (5000 long: between the two, the direction kept)
    CHECK(pad_lx > 0 && abs(pad_lx * 3 - pad_ly * 4) <= 8, "direction %d/%d", pad_lx, pad_ly);
    axis[SDL_GAMEPAD_AXIS_RIGHTX] = 900, axis[SDL_GAMEPAD_AXIS_RIGHTY] = -700, moved();
    CHECK(pad_rx == 900 && pad_ry == 700, "the right stick is left alone: %d/%d", pad_rx, pad_ry);
    printf(fails ? "%d FAILED\n" : "PASS: sticks at rest\n", fails);
    return fails != 0;
}
