// On-screen keyboard (see osk.h). A controller has no keys to type with, and ImGui only starts text entry on a
// gamepad's Y (A on a field did nothing): A on any of our text fields opens this keyboard instead.
//
// One keyboard at a time. It is a modal popup at the root of the UI, so the menu behind sees "a popup is open" and
// B / Esc / L / R don't act on it. Keys, buttons and the test: docs/on-screen-keyboard.md.
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <atomic>
#include <string>

#include "imgui.h"
#include "imgui_internal.h"
#include "osk.h"
#include "pad_nav.h"
extern "C" {
#include "../input_bind.h"
#include "../settings.h"  // (UI_TR)
}

static struct {
    int open;                        // a field's keyboard is up
    ImGuiID field;                   // the field it types for
    char *buf;                       // ... and its buffer (static in every caller: written on OK)
    size_t size;
    ImGuiInputTextFlags flags;
    char text[128], title[96];
    bool appearing, nav_kbd_off;
    ImGuiID done_field;              // answered: reported by that field's next ui_input_text
    int done, done_frame;            // 1 OK, -1 cancelled; when (a field gone by then never hears of it)
} s;
static std::atomic<bool> s_cancel_req{false};
static bool s_cancelled_now;

bool osk_is_open(void) { return s.open != 0; }
void osk_cancel(void) { s_cancel_req = true; }

bool ui_text_busy(void) {
    ImGuiContext *g = ImGui::GetCurrentContext();
    return s.open || (g && (g->IO.WantTextInput || g->WantTextInputNextFrame == 1));
}

bool ui_input_text_cancelled(void) { return s_cancelled_now; }

// (test) CEUS_FIELD_FOCUS=<label>:<n>[:edit]: the n-th time field <label> is drawn it gets the nav cursor (a
// controller's A - CEUS_HOST_INPUT sdlpad:east - then opens the keyboard); :edit starts typing in it instead.
static int test_focus(const char *label) {
    static const char *spec = getenv("CEUS_FIELD_FOCUS");
    static int count;
    if (!spec) return 0;
    const char *c = strchr(spec, ':');
    if (!c || strncmp(spec, label, (size_t)(c - spec)) || label[c - spec]) return 0;
    if (++count != atoi(c + 1)) return 0;
    return strstr(c + 1, ":edit") ? 2 : 1;
}

bool ui_input_text(const char *label, char *buf, size_t size, ImGuiInputTextFlags flags, const char *hint, const char *title) {
    ImGuiContext &g = *GImGui;
    int test = test_focus(label);
    if (test == 2) ImGui::SetKeyboardFocusHere();
    bool r = hint ? ImGui::InputTextWithHint(label, hint, buf, size, flags) : ImGui::InputText(label, buf, size, flags);
    ImGuiID id = ImGui::GetItemID();
    if (test == 1) { ImGui::FocusItem(); ImGui::SetNavCursorVisible(true); }
    // (and in view for the screenshots for a few frames: the focus' own scroll misses on a NavFlattened page)
    static ImGuiID in_view_id;
    static int in_view;
    if (test) in_view_id = id, in_view = 10;
    if (in_view_id == id && in_view > 0 && in_view--) ImGui::SetScrollHereY(0.5f);
    if (test) fprintf(stderr, "[osk] test: %s field %s\n", test == 2 ? "typing in" : "cursor on", label);
    static std::string last;  // (test runs: what the field holds, as it changes)
    const char *tf = getenv("CEUS_FIELD_FOCUS");
    if (tf && !strncmp(tf, label, strlen(label)) && tf[strlen(label)] == ':' && last != buf) { last = buf; fprintf(stderr, "[osk] test: %s = \"%s\"%s\n", label, buf, g.ActiveId == id ? " (typing)" : ""); }
    s_cancelled_now = false;
    if (s.done && s.done_field == id && ImGui::GetFrameCount() - s.done_frame <= 1) {
        if (s.done > 0) r = true;
        else s_cancelled_now = true;
        s.done = 0, s.done_field = 0;
    }
    // activated from the controller: A (ImGui's "activate", which leaves a text field alone), Y (its "input"), or a
    // focus request (SetKeyboardFocusHere) while the controller drives the menu. A mouse click types directly.
    bool by_nav = g.NavActivateId == id || (ImGui::IsItemActivated() && g.ActiveIdSource != ImGuiInputSource_Mouse);
    if (by_nav && g.NavInputSource == ImGuiInputSource_Gamepad && !s.open && !(flags & ImGuiInputTextFlags_ReadOnly)) {
        if (g.ActiveId == id) ImGui::ClearActiveID();
        s.open = 1, s.appearing = true, s.done = 0;
        s.field = id, s.buf = buf, s.size = size, s.flags = flags;
        snprintf(s.text, sizeof s.text, "%s", buf);
        snprintf(s.title, sizeof s.title, "%s", title ? title : hint ? hint : "Enter text");
        r = false;
    }
    return r;
}

// ---- the keys: shared by osk_draw below and the game's name entry (menu.mm keyboard_draw)
//
// Laid out like a real keyboard, with the controller buttons players know from the Steam and Xbox keyboards, each drawn
// on the key it presses: X backspace, Y space, left trigger shift (held), left stick click caps lock, right trigger /
// Start enter, shoulders move the text cursor, B closes. A held on a letter offers its accented forms.

enum KeyKind { K_CHAR, K_BACKSPACE, K_CLEAR, K_CAPS, K_ENTER, K_SHIFT, K_CANCEL, K_UNDO, K_SPACE, K_LEFT, K_RIGHT };
struct Key { KeyKind kind; ImWchar lower, upper; float x, w; };  // (x, w: in letter keys)

static const int ROWS = 5, ROW_MAX = 16;
static const float COLS = 15;
static const struct { const char *lower, *upper; } CHARS[4] = {
    {"`1234567890-=", "~!@#$%^&*()_+"}, {"qwertyuiop[]\\", "QWERTYUIOP{}|"}, {"asdfghjkl;'", "ASDFGHJKL:\""}, {"zxcvbnm,./", "ZXCVBNM<>?"}};
// A held on one of these: its other forms (Latin-1: what ImGui's default glyph range and the games' fonts have)
static const char *const VARIANTS[] = {"aáàâäãåæ", "cç", "dð", "eéèêë", "iíìîï", "nñ", "oóòôöõø", "sß", "tþ", "uúùûü", "yýÿ", "!¡", "?¿"};

static const int TEXT_MAX = 128, UNDO_MAX = 32;
static const float HOLD_S = 0.45f, REPEAT_FIRST_S = 0.35f, REPEAT_S = 0.085f;
static struct {  // (one keyboard at a time)
    int row, col, caret;  // caret: a byte offset into the text, always between characters
    float want;           // the column Up / Down aim for (kept across the wide keys)
    bool caps, once, auto_cap, held;  // once: shift for one character; auto_cap: a name's first letter; held: the trigger
    bool held_used;                   // ... something was typed with it (a tap alone is one capital)
    double held_at, full_at;          // full_at: a character that didn't fit: the counter lights up
    int dir;                          // the direction held (1 left 2 right 3 up 4 down) and its next repeat
    double dir_next;
    bool press_ours;                  // confirm went down on the keys, not before they came up
    ImWchar var[12];                  // the forms of the letter just typed (A still held), var[0] the letter itself
    int var_n, var_i;
    bool var_open;
    float scroll;                     // the text field's
    struct { char text[TEXT_MAX]; int caret; } undo[UNDO_MAX];
    int undo_n;
} k;

static ImWchar to_upper(ImWchar c) {
    if (c < 0x80) return (ImWchar)toupper((int)c);
    return c >= 0xe0 && c <= 0xfe && c != 0xf7 ? (ImWchar)(c - 0x20) : c;  // (ß and ÿ have no capital in Latin-1)
}
// What a key types now, as on a real keyboard: caps lock is for letters only, and shift turns it around
static ImWchar key_char(const Key &key) {
    bool shift = k.held || k.once;
    if (key.lower < 'a' || key.lower > 'z') return shift ? key.upper : key.lower;
    return (k.caps ? !shift : shift || k.auto_cap) ? key.upper : key.lower;
}

static int char_next(const char *t, int at) {
    if (t[at]) at++;
    while (((unsigned char)t[at] & 0xc0) == 0x80) at++;
    return at;
}
static int char_prev(const char *t, int at) {
    if (at > 0) at--;
    while (at > 0 && ((unsigned char)t[at] & 0xc0) == 0x80) at--;
    return at;
}
// The length as the console counts it, in UTF-16 units (menu.mm kbd_cut)
static int text_units(const char *t) {
    int n = 0;
    for (const unsigned char *p = (const unsigned char *)t; *p; p++) n += (*p & 0xc0) == 0x80 ? 0 : *p >= 0xf0 ? 2 : 1;
    return n;
}
static int decode(const char *s, ImWchar *out, int cap) {
    int n = 0;
    while (*s && n < cap) {
        unsigned int c;
        s += ImTextCharFromUtf8(&c, s, NULL);
        out[n++] = (ImWchar)c;
    }
    return n;
}

static void build_rows(Key rows[ROWS][ROW_MAX], int count[ROWS]) {
    for (int r = 0; r < ROWS; r++) count[r] = 0;
    float x = 0;
    auto put = [&](int r, KeyKind kind, float w, char lower = 0, char upper = 0) {
        if (!count[r]) x = 0;
        rows[r][count[r]++] = {kind, (ImWchar)lower, (ImWchar)upper, x, w};
        x += w;
    };
    auto chars = [&](int r, float last) {
        for (int i = 0; CHARS[r].lower[i]; i++) put(r, K_CHAR, CHARS[r].lower[i + 1] ? 1 : last, CHARS[r].lower[i], CHARS[r].upper[i]);
    };
    chars(0, 1), put(0, K_BACKSPACE, 2);
    put(1, K_CLEAR, 1.5f), chars(1, 1.5f);
    put(2, K_CAPS, 1.8f), chars(2, 1), put(2, K_ENTER, 2.2f);
    put(3, K_SHIFT, 2.3f), chars(3, 1), put(3, K_SHIFT, 2.7f);
    put(4, K_CANCEL, 2.2f), put(4, K_UNDO, 1.6f), put(4, K_SPACE, 7.2f), put(4, K_LEFT, 2), put(4, K_RIGHT, 2);
}

static bool repeats(KeyKind kind) { return kind == K_BACKSPACE || kind == K_LEFT || kind == K_RIGHT; }  // (held)

static const char *key_label(KeyKind kind) {
    switch (kind) {
    case K_BACKSPACE: return UI_TR("Delete", "Apagar");
    case K_CLEAR: return UI_TR("Clear", "Limpar");
    case K_CAPS: return "Caps";
    case K_ENTER: return "Enter";
    case K_SHIFT: return "Shift";
    case K_CANCEL: return UI_TR("Cancel", "Cancelar");
    case K_UNDO: return UI_TR("Undo", "Desfazer");
    case K_SPACE: return UI_TR("Space", "Espaço");
    default: return "";  // (the arrows are drawn)
    }
}

static const ImU32 INK_DARK = IM_COL32(18, 24, 32, 255), KEY = IM_COL32(255, 255, 255, 30), KEY_SPECIAL = IM_COL32(255, 255, 255, 14);

// Text at a size, centred on a point, no wider than room
static void text_at(ImDrawList *dl, ImVec2 c, float size, float room, ImU32 col, const char *t) {
    ImVec2 ts = ImGui::GetFont()->CalcTextSizeA(size, FLT_MAX, 0, t);
    if (ts.x > room) { float f = room / ts.x; size *= f, ts.x *= f, ts.y *= f; }
    dl->AddText(ImGui::GetFont(), size, ImVec2(c.x - ts.x / 2, c.y - ts.y / 2), col, t);
}

// ---- a controller button, as it looks on the pad last used
enum Badge { B_NONE, B_WEST, B_NORTH, B_BACK, B_CONFIRM, B_LT, B_RT, B_LB, B_RB, B_L3 };
static Badge key_badge(KeyKind kind, int col) {
    switch (kind) {
    case K_BACKSPACE: return B_WEST;
    case K_SPACE: return B_NORTH;
    case K_CANCEL: return B_BACK;
    case K_CAPS: return B_L3;
    case K_SHIFT: return col ? B_NONE : B_LT;
    case K_ENTER: return B_RT;
    case K_LEFT: return B_LB;
    case K_RIGHT: return B_RB;
    default: return B_NONE;
    }
}
static float badge_width(Badge b, float h) { return b == B_NONE ? 0 : b >= B_LT && b <= B_RB ? h * 1.45f : h; }
static void draw_badge(ImDrawList *dl, Badge b, ImVec2 c, float h) {  // centred on c
    if (b == B_NONE) return;
    const ImU32 dark = INK_DARK, light = IM_COL32(232, 237, 242, 255);
    int fam = ui_pad_family();
    float r = h / 2, w = badge_width(b, h);
    if (b >= B_LT && b <= B_RB) {
        const int host = b == B_LT ? (int)PADB_LTRIGGER : b == B_RT ? (int)PADB_RTRIGGER
                       : b == B_LB ? (int)SDL_GAMEPAD_BUTTON_LEFT_SHOULDER : (int)SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER;
        dl->AddRectFilled(ImVec2(c.x - w / 2, c.y - r), ImVec2(c.x + w / 2, c.y + r), light, h * 0.28f);
        text_at(dl, c, h * 0.78f, w * 0.84f, dark, ui_pad_label(host));
        return;
    }
    if (b == B_L3) {
        dl->AddCircleFilled(c, r, light);
        text_at(dl, c, h * 0.68f, w * 0.8f, dark, "L3");
        return;
    }
    const char *t = b == B_CONFIRM ? ui_pad_confirm_label() : b == B_BACK ? ui_pad_back_label()
                  : ui_pad_label(b == B_WEST ? SDL_GAMEPAD_BUTTON_WEST : SDL_GAMEPAD_BUTTON_NORTH);
    dl->AddCircleFilled(c, r, fam == 0 ? light : dark);
    if (fam == 2) {  // PlayStation: the shapes
        const float s = r * 0.5f, th = h * 0.09f;
        const ImU32 blue = IM_COL32(140, 180, 255, 255), red = IM_COL32(255, 110, 110, 255), pink = IM_COL32(240, 150, 215, 255),
                    green = IM_COL32(90, 220, 180, 255);
        ImVec2 min(c.x - s, c.y - s), max(c.x + s, c.y + s);
        if (!strcmp(t, "Cross")) dl->AddLine(min, max, blue, th), dl->AddLine(ImVec2(min.x, max.y), ImVec2(max.x, min.y), blue, th);
        else if (!strcmp(t, "Circle")) dl->AddCircle(c, s * 1.15f, red, 0, th);
        else if (!strcmp(t, "Square")) dl->AddRect(min, max, pink, 0, 0, th);
        else dl->AddTriangle(ImVec2(c.x, c.y - s * 1.2f), ImVec2(c.x + s * 1.1f, c.y + s * 0.7f), ImVec2(c.x - s * 1.1f, c.y + s * 0.7f), green, th);
        return;
    }
    ImU32 col = fam == 0 ? dark : *t == 'A' ? IM_COL32(120, 210, 75, 255) : *t == 'B' ? IM_COL32(245, 85, 75, 255)
              : *t == 'X' ? IM_COL32(85, 165, 255, 255) : IM_COL32(255, 200, 50, 255);
    text_at(dl, c, h * 0.86f, w * 0.8f, col, t);
}

// One key. Returns true when the mouse pressed it; the controller's cursor is ours (k.row, k.col), not ImGui's.
static bool draw_key(const Key &key, int row, int col, ImRect r) {
    bool focused = k.row == row && k.col == col;
    ImGui::SetCursorScreenPos(r.Min);
    ImGui::PushID(row * ROW_MAX + col);
    ImGui::PushItemFlag(ImGuiItemFlags_ButtonRepeat, repeats(key.kind));
    bool pressed = ImGui::InvisibleButton("key", r.GetSize());
    ImGui::PopItemFlag();
    ImGui::PopID();
    if (ImGui::IsItemHovered() && (ImGui::GetIO().MouseDelta.x != 0 || ImGui::GetIO().MouseDelta.y != 0 || pressed))
        k.row = row, k.col = col, k.want = key.x + key.w * 0.5f, focused = true;
    bool on = (key.kind == K_SHIFT && (k.held || k.once)) || (key.kind == K_CAPS && k.caps);
    ImDrawList *dl = ImGui::GetWindowDrawList();
    float h = r.GetHeight(), round = h * 0.16f, fs = h * 0.46f;
    if (focused) r.Expand(h * 0.045f);
    ImU32 fill = focused ? ImGui::GetColorU32(ImGuiCol_NavCursor) : on ? ImGui::GetColorU32(ImGuiCol_ButtonActive)
               : key.kind == K_CHAR || key.kind == K_SPACE ? KEY : KEY_SPECIAL;
    dl->AddRectFilled(r.Min, r.Max, fill, round);
    ImU32 ink = focused ? INK_DARK : ImGui::GetColorU32(ImGuiCol_Text);
    ImVec2 c = r.GetCenter();
    char buf[8];
    if (key.kind == K_CHAR) {
        ImWchar now = key_char(key), other = now == key.lower ? key.upper : key.lower;
        bool letter = key.lower >= 'a' && key.lower <= 'z';
        text_at(dl, letter ? c : ImVec2(c.x - h * 0.08f, c.y + h * 0.07f), fs, r.GetWidth(), ink, ImTextCharToUtf8(buf, now));
        if (!letter) {  // (what shift gives, small in the corner)
            ImU32 faint = (ink & ~IM_COL32_A_MASK) | IM_COL32(0, 0, 0, 144);
            text_at(dl, ImVec2(r.Max.x - h * 0.22f, r.Min.y + h * 0.24f), fs * 0.62f, r.GetWidth(), faint, ImTextCharToUtf8(buf, other));
        }
        return pressed;
    }
    // (a button's picture, then the word / arrow, centred together)
    Badge b = key_badge(key.kind, col);
    float bh = h * 0.44f, bw = badge_width(b, bh), sp = b ? h * 0.16f : 0, ls = fs * 0.76f;
    bool arrow = key.kind == K_LEFT || key.kind == K_RIGHT;
    const char *t = key_label(key.kind);
    float room = r.GetWidth() - bw - sp - h * 0.24f;
    float tw = arrow ? h * 0.26f : ImMin(room, ImGui::GetFont()->CalcTextSizeA(ls, FLT_MAX, 0, t).x);
    float x = c.x - (bw + sp + tw) / 2;
    if (key.kind == K_RIGHT) draw_badge(dl, b, ImVec2(x + tw + sp + bw / 2, c.y), bh);  // (> RB, and LB <: as the bumpers sit)
    else draw_badge(dl, b, ImVec2(x + bw / 2, c.y), bh), x += bw + sp;
    if (arrow) {
        float s = h * 0.13f, d = key.kind == K_LEFT ? -s : s, m = x + tw / 2;
        dl->AddTriangleFilled(ImVec2(m + d, c.y), ImVec2(m - d, c.y - s * 1.3f), ImVec2(m - d, c.y + s * 1.3f), ink);
    } else text_at(dl, ImVec2(x + tw / 2, c.y), ls, room, ink, t);
    return pressed;
}

// The text with its cursor, and how much of it is used
static void draw_field(const char *text, float width, float scale, ImFont *big, int units, int max_chars) {
    ImDrawList *dl = ImGui::GetWindowDrawList();
    char count[24];
    snprintf(count, sizeof count, "%d / %d", units, max_chars);
    ImVec2 cs = ImGui::CalcTextSize(count);
    ImGui::PushFont(big);
    float line = ImGui::GetFontSize(), pad = 14 * scale;
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImRect box(p, ImVec2(p.x + width, p.y + line + pad));
    float room = width - cs.x - pad * 4, at = k.caret ? ImGui::CalcTextSize(text, text + k.caret).x : 0;
    k.scroll = ImClamp(k.scroll, at - room, at);  // (a text longer than the field follows its cursor)
    if (k.scroll < 0) k.scroll = 0;
    dl->AddRectFilled(box.Min, box.Max, ImGui::GetColorU32(ImGuiCol_FrameBg), ImGui::GetStyle().FrameRounding);
    float x = box.Min.x + pad - k.scroll, y = box.Min.y + pad / 2;
    dl->PushClipRect(ImVec2(box.Min.x + pad - 2 * scale, box.Min.y), ImVec2(box.Min.x + pad + room + 4 * scale, box.Max.y), true);
    dl->AddText(ImVec2(x, y), ImGui::GetColorU32(ImGuiCol_Text), text);
    if (fmod(ImGui::GetTime(), 1.0) < 0.6)
        dl->AddRectFilled(ImVec2(x + at, y), ImVec2(x + at + 3 * scale, y + line), ImGui::GetColorU32(ImGuiCol_NavCursor));
    dl->PopClipRect();
    ImGui::PopFont();
    bool refused = k.full_at > 0 && ImGui::GetTime() - k.full_at < 0.5;
    ImU32 col = refused ? IM_COL32(255, 110, 90, 255) : ImGui::GetColorU32(units >= max_chars ? ImGuiCol_NavCursor : ImGuiCol_TextDisabled);
    dl->AddText(ImVec2(box.Max.x - pad - cs.x, box.GetCenter().y - cs.y / 2), col, count);
    ImGui::Dummy(box.GetSize());
}

// The other forms of the letter held, in a strip over its key
static void draw_forms(const ImRect &key, float left, float width, float unit, float tall, float gap, float scale) {
    ImDrawList *dl = ImGui::GetForegroundDrawList();
    const ImU32 gold = ImGui::GetColorU32(ImGuiCol_NavCursor);
    const float w = k.var_n * unit - gap, round = tall * 0.2f;
    ImVec2 p(ImClamp(key.Min.x, left, left + width - w), key.Min.y - tall - gap * 2);
    ImVec2 min(p.x - gap, p.y - gap), max(p.x + w + gap, p.y + tall + gap);
    dl->AddRectFilled(min, max, ImGui::GetColorU32(ImGuiCol_PopupBg), round);
    dl->AddRect(min, max, gold, round, 0, 2 * scale);
    for (int i = 0; i < k.var_n; i++) {
        ImRect r(ImVec2(p.x + i * unit, p.y), ImVec2(p.x + (i + 1) * unit - gap, p.y + tall));
        bool chosen = i == k.var_i;
        char buf[8];
        dl->AddRectFilled(r.Min, r.Max, chosen ? gold : KEY, tall * 0.16f);
        text_at(dl, r.GetCenter(), tall * 0.46f, r.GetWidth(), chosen ? INK_DARK : ImGui::GetColorU32(ImGuiCol_Text), ImTextCharToUtf8(buf, k.var[i]));
    }
}

// The direction held on the d-pad or the left stick, one at a time: a stick pushed a little askew must not step twice
static int direction(ImGuiID own) {
    static const ImGuiKey pad[] = {ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadDpadUp, ImGuiKey_GamepadDpadDown},
                          stick[] = {ImGuiKey_GamepadLStickLeft, ImGuiKey_GamepadLStickRight, ImGuiKey_GamepadLStickUp, ImGuiKey_GamepadLStickDown};
    for (int i = 0; i < 4; i++) if (ImGui::IsKeyDown(pad[i], own)) return i + 1;
    int best = 0;
    float most = 0;
    for (int i = 0; i < 4; i++) {
        float v = ImGui::IsKeyDown(stick[i], own) ? ImGui::GetKeyData(stick[i])->AnalogValue : 0;
        if (k.dir == i + 1) v += 0.15f;  // (the way it already goes: no flicker between two at a diagonal, or at the edge)
        if (v > 0.55f && v > most) most = v, best = i + 1;
    }
    return best;
}

int osk_keys(char *text, size_t cap, int max_chars, bool appearing, float scale, ImFont *big, bool upper_first) {
    if (cap > (size_t)TEXT_MAX) cap = TEXT_MAX;
    if (max_chars <= 0 || max_chars > (int)cap - 1) max_chars = (int)cap - 1;
    ImGuiIO &io = ImGui::GetIO();
    const double now = ImGui::GetTime();
    int r = 0;
    auto auto_cap = [&]() { k.auto_cap = upper_first && (!k.caret || text[k.caret - 1] == ' '); };  // (names)

    Key rows[ROWS][ROW_MAX];
    int count[ROWS];
    build_rows(rows, count);
    if (appearing) {
        memset(&k, 0, sizeof k);
        k.caret = (int)strlen(text);
        k.row = 2, k.col = 5, k.want = rows[2][5].x + 0.5f;  // (on the G: everything is near)
        auto_cap();
    }
    if (k.caret > (int)strlen(text)) k.caret = (int)strlen(text);

    auto remember = [&]() {
        if (k.undo_n == UNDO_MAX) memmove(&k.undo[0], &k.undo[1], sizeof k.undo[0] * (UNDO_MAX - 1)), k.undo_n--;
        snprintf(k.undo[k.undo_n].text, TEXT_MAX, "%s", text);
        k.undo[k.undo_n++].caret = k.caret;
    };
    auto insert = [&](ImWchar c) -> bool {  // at the cursor; false: no room
        char u[8];
        ImTextCharToUtf8(u, c);
        size_t n = strlen(u), len = strlen(text);
        if (len + n > cap - 1 || text_units(text) + 1 > max_chars) { k.full_at = now; return false; }
        memmove(text + k.caret + n, text + k.caret, len - (size_t)k.caret + 1);
        memcpy(text + k.caret, u, n);
        k.caret += (int)n;
        return true;
    };
    auto erase = [&]() {  // the character before the cursor
        int from = char_prev(text, k.caret);
        memmove(text + from, text + k.caret, strlen(text + k.caret) + 1);
        k.caret = from;
    };
    auto type = [&](ImWchar c) -> bool {
        k.held_used = true;
        remember();
        if (!insert(c)) { k.undo_n--; return false; }
        k.once = false, auto_cap();
        return true;
    };
    auto move_caret = [&](int d) { k.caret = d < 0 ? char_prev(text, k.caret) : char_next(text, k.caret); auto_cap(); };
    // (one capital - or, where one was coming by itself, none)
    auto tap_shift = [&]() { if (k.auto_cap && !k.once) k.auto_cap = false; else k.once = !k.once; };
    auto press = [&](KeyKind kind, ImWchar c = 0) {
        switch (kind) {
        case K_CHAR: type(c); break;
        case K_BACKSPACE: if (k.caret) { remember(); erase(); auto_cap(); } break;
        case K_CLEAR: if (*text) { remember(); text[k.caret = 0] = 0; auto_cap(); } break;
        case K_UNDO:
            if (k.undo_n) { k.undo_n--; snprintf(text, cap, "%s", k.undo[k.undo_n].text); k.caret = k.undo[k.undo_n].caret; auto_cap(); }
            break;
        case K_CAPS: k.caps = !k.caps; break;
        case K_SHIFT: tap_shift(); break;
        case K_LEFT: move_caret(-1); break;
        case K_RIGHT: move_caret(1); break;
        case K_SPACE: if (*text) type(' '); break;  // (no name starts with one)
        case K_CANCEL: r = -1; break;
        case K_ENTER: r = 1; break;
        }
    };

    // The controller's buttons are the keyboard's own while it's up: ImGui's navigation must not see them (its cancel
    // drops the cursor, its window menu and text input would open)
    ImGuiID own = ImGui::GetID("##oskkeys");
    for (ImGuiKey key : {ImGuiKey_GamepadFaceDown, ImGuiKey_GamepadFaceRight, ImGuiKey_GamepadFaceLeft, ImGuiKey_GamepadFaceUp,
                         ImGuiKey_GamepadDpadUp, ImGuiKey_GamepadDpadDown, ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadDpadRight,
                         ImGuiKey_GamepadLStickUp, ImGuiKey_GamepadLStickDown, ImGuiKey_GamepadLStickLeft, ImGuiKey_GamepadLStickRight,
                         ImGuiKey_GamepadL1, ImGuiKey_GamepadR1, ImGuiKey_GamepadL2, ImGuiKey_GamepadR2, ImGuiKey_GamepadL3})
        ImGui::SetKeyOwner(key, own);
    // (not in the first frame: the press that brought the keys up - a controller taking over from the mouse - is no key)
    auto hit = [&](ImGuiKey key) { return !appearing && ImGui::IsKeyPressed(key, ImGuiInputFlags_None, own); };
    auto rep = [&](ImGuiKey key) { return !appearing && ImGui::IsKeyPressed(key, ImGuiInputFlags_Repeat, own); };
    int dx = 0, dy = 0, dir = direction(own);
    bool turned = dir != k.dir;
    if (dir && (turned ? !appearing : now >= k.dir_next)) dx = dir == 1 ? -1 : dir == 2, dy = dir == 3 ? -1 : dir == 4;
    if (turned) k.dir_next = now + REPEAT_FIRST_S;  // (also one held from before the keys came up: no run across them)
    else if (dx || dy) k.dir_next = now + REPEAT_S;
    k.dir = dir;

    // typed on a keyboard while it's up: straight into the text
    for (ImWchar c : io.InputQueueCharacters)
        if ((c >= 0x20 && c < 0x7f) || (c >= 0xa0 && c <= 0xffff && !(c >= 0xd800 && c < 0xe000))) type(c);
    io.InputQueueCharacters.resize(0);
    if (ImGui::IsKeyPressed(ImGuiKey_Backspace)) press(K_BACKSPACE);
    if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) move_caret(-1);
    if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) move_caret(1);
    if (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)) r = 1;
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) r = -1;
    if (ImGui::IsKeyPressed(ImGuiKey_GamepadStart, false) || hit(ImGuiKey_GamepadR2)) r = 1;

    // shift: for as long as the trigger is held; a tap is one capital
    if (hit(ImGuiKey_GamepadL2)) k.held = true, k.held_used = false, k.held_at = now;
    if (k.held && !ImGui::IsKeyDown(ImGuiKey_GamepadL2, own)) {
        k.held = false;
        if (!k.held_used && now - k.held_at < 0.3) tap_shift();
    }
    if (hit(ImGuiKey_GamepadL3)) press(K_CAPS);

    if (!ImGui::IsKeyDown(ImGuiKey_GamepadFaceDown, own)) k.press_ours = false, k.var_n = 0, k.var_open = false;
    if (k.var_open) {  // choosing a form of the letter: left / right, and letting go keeps it
        int i = (k.var_i + dx + k.var_n) % k.var_n;
        bool back = hit(ImGuiKey_GamepadFaceRight);  // (back: the plain letter)
        if (back) i = 0;
        if (i != k.var_i) {
            ImWchar was = k.var[k.var_i];
            erase();
            if (!insert(k.var[i])) insert(was);
            else k.var_i = i;
        }
        if (back) k.var_open = false, k.var_n = 0;
    } else {
        if (dy) {
            k.row = (k.row + dy + ROWS) % ROWS;
            for (int i = 0; i < count[k.row]; i++) {
                const Key &key = rows[k.row][i];
                if (k.want >= key.x && k.want < key.x + key.w) k.col = i;
            }
        }
        if (dx) {
            k.col = (k.col + dx + count[k.row]) % count[k.row];
            k.want = rows[k.row][k.col].x + rows[k.row][k.col].w * 0.5f;
        }
        if (dx || dy) k.var_n = 0;
        const Key key = rows[k.row][k.col];
        if (hit(ImGuiKey_GamepadFaceDown)) {
            k.press_ours = true, k.var_n = 0;
            ImWchar c = key_char(key);
            if (key.kind != K_CHAR) press(key.kind);
            else if (type(c))
                for (const char *v : VARIANTS) {
                    ImWchar form[IM_ARRAYSIZE(k.var)];
                    int n = decode(v, form, IM_ARRAYSIZE(form));
                    if (form[0] != c && to_upper(form[0]) != c) continue;
                    bool upper = form[0] != c;
                    for (int i = 0; i < n; i++) k.var[i] = upper ? to_upper(form[i]) : form[i];
                    k.var_n = n, k.var_i = 0;
                }
        } else if (k.press_ours && repeats(key.kind) && rep(ImGuiKey_GamepadFaceDown)) {
            press(key.kind);
        }
        if (k.var_n && ImGui::GetKeyData(ImGuiKey_GamepadFaceDown)->DownDuration > HOLD_S) k.var_open = true;
        if (rep(ImGuiKey_GamepadFaceLeft)) press(K_BACKSPACE), k.var_n = 0;
        if (rep(ImGuiKey_GamepadFaceUp)) press(K_SPACE), k.var_n = 0;
        if (rep(ImGuiKey_GamepadL1)) move_caret(-1), k.var_n = 0;
        if (rep(ImGuiKey_GamepadR1)) move_caret(1), k.var_n = 0;
        if (hit(ImGuiKey_GamepadFaceRight)) press(K_CANCEL);
    }

    // ---- drawing (every key in the case the input above left)
    float gap = 8 * scale, width = ImGui::GetContentRegionAvail().x, unit = (width + gap) / COLS, tall = fminf(unit - gap, 78 * scale);
    float left = ImGui::GetCursorScreenPos().x;
    draw_field(text, width, scale, big, text_units(text), max_chars);
    float top = ImGui::GetCursorScreenPos().y;
    ImRect focus_rect;
    Key clicked = {};
    bool click = false;
    for (int row = 0; row < ROWS; row++)
        for (int i = 0; i < count[row]; i++) {
            const Key &key = rows[row][i];
            ImVec2 p(left + key.x * unit, top + row * (tall + gap));
            ImRect rect(p, ImVec2(p.x + key.w * unit - gap, p.y + tall));
            if (draw_key(key, row, i, rect)) clicked = key, click = true;
            if (k.row == row && k.col == i) focus_rect = rect;
        }
    if (click) press(clicked.kind, key_char(clicked));
    if (k.var_open) draw_forms(focus_rect, left, width, unit, tall, gap, scale);
    // the one thing the keys don't show themselves
    float bh = tall * 0.36f;
    ImVec2 p(left, top + ROWS * (tall + gap));
    ImGui::SetCursorScreenPos(p);
    ImGui::Dummy(ImVec2(width, bh));
    draw_badge(ImGui::GetWindowDrawList(), B_CONFIRM, ImVec2(p.x + bh / 2, p.y + bh / 2), bh);
    const char *tip = k.var_open ? UI_TR("Left / Right to choose, let go to keep it", "Esquerda / Direita escolhe, solte para confirmar")
                                 : UI_TR("Hold on a letter for accents", "Segure numa letra para acentos");
    ImGui::GetWindowDrawList()->AddText(ImGui::GetFont(), bh * 0.95f, ImVec2(p.x + bh * 1.4f, p.y), ImGui::GetColorU32(ImGuiCol_TextDisabled), tip);
    return r;
}

// close it (and give the keyboard back to ImGui's navigation)
static void finish(int result) {
    if (result > 0 && s.buf && s.size) {
        if (s.flags & ImGuiInputTextFlags_CharsUppercase)
            for (char *p = s.text; *p; p++) *p = (char)toupper((unsigned char)*p);
        snprintf(s.buf, s.size, "%s", s.text);
    }
    s.done = result, s.done_field = s.field, s.done_frame = ImGui::GetFrameCount();
    s.open = 0, s.buf = NULL;
    if (s.nav_kbd_off) ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    s.nav_kbd_off = false;
}

void osk_draw(ImFont *big, float scale) {
    bool cancel = s_cancel_req.exchange(false);
    if (!s.open) return;
    ImGuiIO &io = ImGui::GetIO();
    ImGuiContext &g = *GImGui;
    if (!ImGui::IsPopupOpen("##osk")) {
        ImGui::OpenPopup("##osk");
        s.appearing = true;
        // keys typed while it's up are text: Space / Enter / arrows must not also press the focused key
        if (io.ConfigFlags & ImGuiConfigFlags_NavEnableKeyboard) { io.ConfigFlags &= ~ImGuiConfigFlags_NavEnableKeyboard; s.nav_kbd_off = true; }
    }
    g.WantTextInputNextFrame = 1;  // (typing stays on: the backends keep text input enabled; ui_text_busy)
    float w = fminf(io.DisplaySize.x * 0.95f, 1400 * scale);
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y - 40 * scale), ImGuiCond_Always, ImVec2(0.5f, 1));
    ImGui::SetNextWindowSize(ImVec2(w, 0), ImGuiCond_Always);
    if (!ImGui::BeginPopupModal("##osk", NULL, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                                   ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize)) {
        finish(-1);
        return;
    }
    ImGui::PushFont(big);
    ImGui::TextColored(ImVec4(0.93f, 0.76f, 0.33f, 1), "%s", s.title);
    ImGui::PopFont();
    size_t room = s.size < sizeof s.text ? s.size : sizeof s.text;
    int r = cancel ? -1 : osk_keys(s.text, room, (int)room - 1, s.appearing, scale, big, false);
    s.appearing = false;
    if (r) {
        ImGui::CloseCurrentPopup();
        finish(r);
    }
    ImGui::EndPopup();
}
