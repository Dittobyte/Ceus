// The on-screen keyboard's keys (runtime/ui/osk.mm osk_keys), pressed through ImGui as a controller does, without a
// window or a game. Built and run by tools/test_osk.py.
#include <stdio.h>
#include <string.h>

#include "imgui.h"
#include "imgui_internal.h"
#include "osk.h"

// what osk.mm needs of the runtime: an Xbox pad, English
extern "C" bool settings_ui_portuguese(void) { return false; }
int ui_pad_family(void) { return 1; }
const char *ui_pad_label(int) { return "LB"; }
const char *ui_pad_confirm_label(void) { return "A"; }
const char *ui_pad_back_label(void) { return "B"; }

static const ImGuiKey A = ImGuiKey_GamepadFaceDown, B = ImGuiKey_GamepadFaceRight, X = ImGuiKey_GamepadFaceLeft, Y = ImGuiKey_GamepadFaceUp,
                      LB = ImGuiKey_GamepadL1, RB = ImGuiKey_GamepadR1, LT = ImGuiKey_GamepadL2, RT = ImGuiKey_GamepadR2,
                      L3 = ImGuiKey_GamepadL3, START = ImGuiKey_GamepadStart, UP = ImGuiKey_GamepadDpadUp, DOWN = ImGuiKey_GamepadDpadDown,
                      LEFT = ImGuiKey_GamepadDpadLeft, RIGHT = ImGuiKey_GamepadDpadRight;
static char text[96];
static int max_chars, result, failures;
static bool appearing, names = true;

static void frames(int n) {
    while (n--) {
        ImGui::GetIO().DeltaTime = 1 / 60.0f;
        ImGui::NewFrame();
        ImGui::SetNextWindowSize(ImVec2(1400, 0));
        ImGui::Begin("keys", NULL, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoDecoration);
        int r = osk_keys(text, sizeof text, max_chars, appearing, 1, ImGui::GetFont(), names);
        if (r) result = r;
        appearing = false;
        ImGui::End();
        ImGui::Render();
    }
}
static void hold(ImGuiKey key, bool down) { ImGui::GetIO().AddKeyEvent(key, down); frames(2); }
static void press(ImGuiKey key) { hold(key, true); hold(key, false); }
template <typename... Keys> static void press(ImGuiKey key, Keys... more) { press(key); press(more...); }
static void stick(float right, float down) {
    ImGui::GetIO().AddKeyAnalogEvent(ImGuiKey_GamepadLStickRight, right > 0, right);
    ImGui::GetIO().AddKeyAnalogEvent(ImGuiKey_GamepadLStickDown, down > 0, down);
    frames(4);
}
static void open(const char *initial, int max = 12) {
    snprintf(text, sizeof text, "%s", initial);
    max_chars = max, result = 0, appearing = true;
    frames(2);
}
static void expect(const char *what, const char *want, int want_result = 0) {
    if (!strcmp(text, want) && result == want_result) return;
    printf("FAIL %s: \"%s\" (%d), not \"%s\" (%d)\n", what, text, result, want, want_result);
    failures++;
}

int main() {
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1920, 1080), io.IniFilename = NULL;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad | ImGuiConfigFlags_NavEnableKeyboard;
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    unsigned char *pixels;
    int w, h;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &w, &h);

    // (the cursor starts on G)
    open(""); press(A, A); expect("a capital first, then lowercase", "Gg");
    press(Y, A); expect("Y: space, and a capital after it", "Gg G");
    press(X, X); expect("X: backspace", "Gg");
    press(RT); expect("right trigger: enter", "Gg", 1);
    open("Rei"); press(START); expect("Start: enter", "Rei", 1);
    open("Rei"); press(B); expect("B: cancel", "Rei", -1);

    open("a"); press(L3, A, A); expect("left stick click: caps lock", "aGG");
    hold(LT, true); press(A); hold(LT, false); expect("shift turns caps lock around", "aGGg");
    press(L3, A); expect("caps lock off", "aGGgg");
    open("a"); hold(LT, true); press(A, A); frames(30); hold(LT, false); press(A); expect("shift while the trigger is held", "aGGg");
    open("a"); press(LT, A, A); expect("a tap on the trigger: one capital", "aGg");
    open(""); press(LT, A); expect("... or none, where one was coming", "g");
    open(""); press(UP, UP, A); expect("the first capital leaves numbers alone", "6");
    hold(LT, true); press(A); hold(LT, false); press(L3, A); expect("symbols on shift, not on caps lock", "6^6");

    open("Rei"); press(LB, LB, A); expect("left shoulder: back in the text", "Rgei");
    press(RB, A); expect("right shoulder: forward", "Rgegi");

    open(""); press(UP, LEFT, LEFT); hold(A, true); frames(40); expect("held: the letter itself first", "E");
    press(RIGHT); expect("... then its forms", "É");
    hold(A, false); press(A); expect("let go: kept", "Ée");
    press(X, X); expect("backspace takes whole characters", "");
    hold(A, true); frames(40); press(RIGHT, B); expect("B: back to the letter, no cancel", "E");
    hold(A, false);

    open("Akari"); press(UP, LEFT, LEFT, LEFT, LEFT, LEFT, A); expect("Clear", "");
    press(DOWN, DOWN, DOWN, RIGHT, A); expect("Undo", "Akari");
    open("a"); press(LEFT, LEFT, LEFT, LEFT, LEFT, LEFT, A); expect("round the left edge: Enter", "a", 1);

    open("abcdefghijkl"); press(A); expect("full", "abcdefghijkl");
    open("ééé", 4); press(A, A); expect("the limit counts characters, not bytes", "ééég");

    open("a"); stick(0.9f, 0.5f); stick(0, 0); press(A); expect("a stick pushed askew: one step", "ah");
    hold(RIGHT, true); open("a"); frames(10); hold(RIGHT, false); press(A); expect("a direction held from before: no run", "ag");
    hold(A, true); open(""); frames(60); expect("a button held from before types nothing", ""); hold(A, false);
    text[0] = 0, appearing = true; press(A); expect("the press that brings the keys up types nothing", "");

    open(""); io.AddInputCharacter('H'); io.AddInputCharacter(0xe9); frames(3); expect("a real keyboard", "Hé");
    names = false; open(""); press(A); expect("no capitals by themselves outside names", "g");

    printf(failures ? "%d failed\n" : "on-screen keyboard: OK\n", failures);
    return failures != 0;
}
