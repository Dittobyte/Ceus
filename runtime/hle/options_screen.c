// Ceus's and the mods' settings inside the game's own settings screen, from the registry alone (runtime/settings_api.h).
//
// Page 0 is the game's list as it is. Every tab with a visible entry is one more page: X or ZR forward, ZL back (L / R
// change a value in this screen, so they stay the game's). A page change swaps the rows in the list the screen has and
// lets its scroll panel build them again, as the game's own tabbed lists do. No layout file and no save data changes.
//
// The row of tab names above the list: two of the list's row widgets, which it can never need (it has 14 and shows 10 at
// most), moved out of the list's clipping area to the free band under the header. A widget has three value boxes with
// a "selected" look, so the two make six tabs. They hang below the pane that fades with the screen, not the one that
// slides with a page.
//
// How a row of ours works: its kind (the game's word for "which setting") is ROW_KIND_MIN or higher, which the game's
// functions don't know, so the hooks answer for it. Texts go through the game's row builders as private label hashes
// (LABEL): the hook on the text function looks them up here instead of in the game's message file.
//
// The state is for one opening of the screen. It isn't thread-local and has no lock: the menu runs on another worker
// thread from frame to frame, never on two at once. Everything a mod may change meanwhile sits behind the registry's
// own lock, and g_rows keeps copies, so a removed entry's row stays harmless until the next pad pass swaps it out.
//
// CEUS_OPTIONS_SCREEN=0: the game's screen untouched (to bisect). CEUS_OPTIONS_LOG=1: pages, rows and changes in the log.
// CEUS_OPTIONS_TABS=<y>: the height of the tab names on the screen (default 434; 0 is the middle, 540 the top).
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "../hle.h"
#include "../hook.h"
#include "../settings.h"
#include "../settings_api.h"

#define TR(en, pt) UI_TR(en, pt)

// ---- where things are in main 1.1.1
enum {
    // hooked
    FN_BUILD_LIST = 0x112eaa4,     // (view): once per opening
    FN_BIND_ROW = 0x112f108,       // (view, row, item, slot)
    FN_DRAW_VALUE = 0x11302f4,     // (view, kind, slot, focused)
    FN_EVENT = 0x112c700,          // (state, kind, event) -> 1: a value changed
    FN_INFO_TEXT = 0x1130c58,      // (view, kind), x8: where the text buffer's address goes
    FN_SET_TEXT = 0x1130458,       // (view, label, pane name)
    FN_PAD = 0x112effc,            // (view, pad) -> 0: every input pass, after the screen's own buttons
    FN_KEY_GUIDE = 0x1131898,      // (view)
    FN_VIEW_END = 0x1131b60,       // (view)
    FN_MENU = 0x26f8de0,           // the pause menu around the screen, every frame -> 1: it is over
    // called
    FN_PUSH_ROW = 0x11329e4,       // (row vector, row)
    FN_ROW_TITLE = 0x11305ec,      // (view, slot, label)
    FN_ROW_COLUMN = 0x1130708,     // (view, column, slot, label)
    FN_ROW_SHAPE = 0x1130a04,      // (s0 shape, view, slot)
    FN_ROW_TWO = 0x112f804,        // (view, slot, title, left, right)
    FN_ROW_SLIDER = 0x112fa4c,     // (view, slot, title)
    FN_LIGHT_COLUMN = 0x113116c,   // (view, column, columns, slot, focused)
    FN_DRAW_SLIDER = 0x1131270,    // (view, step, added to the number, steps, slot, focused)
    FN_SHOW_INFO = 0x112cd5c,      // (state, kind)
    FN_SHOW_TEXT = 0x273d080,      // (text manager, pane name, language)
    FN_NO_ANIMATION = 0x112f074,   // (view) -> 1: none is running
    FN_ANIMATE = 0xc7331c,         // (view, animation)
    FN_STOP_ANIMATION = 0xc2e2d0,  // (view's controls, name)  (an unknown name is skipped)
    FN_FIND_PANEL = 0xc2ee24,      // (view's controls, name)
    FN_PANEL_SCROLL = 0x271e390,   // (panel, first row)
    FN_PANEL_CURSOR = 0x271e380,   // (panel, row in the window, 0)
    FN_PANEL_BUILD = 0x271857c,    // (panel): binds the rows, then selects one
    FN_PANEL_REFRESH = 0x271a2d0,  // (panel): binds the rows on screen again
    FN_FIND_GUIDE = 0xc6adf4,      // (view's controls, name)
    FN_GUIDE_ENTRY = 0x2714858,    // (guide, entry, icon, address of the text buffer's address)
    FN_GUIDE_SHOW = 0x2714a44,     // (guide, 1)
    FN_SOUND = 0x27354b0,          // (name)
    FN_PANE_PARENT = 0x2745e8c,    // (panes, new parent's name, name)
    FN_PANE_PLACE = 0x2744e80,     // (panes, name, address of x and y)
    FN_PANE_VISIBLE = 0x2745270,   // (panes, name, visible)  (all three write through a bad pointer for an unknown name)

    VIEW_CONTROLS = 0x180, VIEW_TEXT = 0x2c8, VIEW_MODEL = 0x5b0, VIEW_KIND = 0x5b8, VIEW_ROW = 0x5bc,
    VIEW_CALLBACK = 0x5c0,         // 0 until the opening animation is over
    VIEW_CLOSING = 0x640, VIEW_SIZE = 0x650,
    STATE_VIEW = 0x90, STATE_SIZE = 0xa8,
    MODEL_ROWS = 0x88, ROWS_DATA = 0x20, ROWS_COUNT = 0x28, ROWS_CAPACITY = 0x30,
    PANEL_PANES = 0xe8, PANEL_CURSOR = 0x880, PANEL_WINDOW = 0x8b0, PANEL_READY = 0x918, PANEL_SIZE = 0xa00,
    CURSOR_VTABLE = 0x416dde8, CURSOR_PLACE = 0x211, CURSOR_SIZE = 0x248,  // PLACE = 1: it goes to its row again, once
    WINDOW_COUNT = 0x8, WINDOW_FIRST = 0x10, WINDOW_ROWS = 0x24,
    TEXT_TEMPLATE = 0x1c0,         // text manager: the buffer FN_SHOW_TEXT reads
    PANES_TEXT = 0x58, PANES_SIZE = 0x60,  // what the pane functions work on, and its text manager
    TEXT_PANES = 0x148, TEXT_PANE_COUNT = 0x150, TEXT_SIZE = 0x1d0,
    ENTRY_PANE = 0x20, ENTRY_SIZE = 0x30,
    PANE_PARENT = 0x18, PANE_X = 0x30, PANE_WIDTH = 0x50, PANE_FLAGS = 0x58, PANE_ALPHA = 0x59, PANE_SIZE = 0xb0,
    PANE_MOVED = 0x10,             // in its flags: where it is drawn must be worked out again
    BUF_TEXT = 0x58, BUF_CAPACITY = 0x78, BUF_LENGTH = 0x7a, BUF_VALID = 0x7c, BUF_SIZE = 0x80,
    PAD_PRESSED = 0xa8, PAD_SIZE = 0xc0,
    GUIDE_ENTRY = 0x4f0,           // entry 2: icon, then its text buffer 8 further
    GUIDE_SIZE = 0x580,
};
enum { EVENT_LEFT, EVENT_RIGHT, EVENT_SELECTED, EVENT_DEFAULTS };
enum { SLIDE_FROM_RIGHT = 2, SLIDE_FROM_LEFT = 3 };
enum { ICON_X = 2, ICON_NONE = 13 };
enum { KIND_CAMERA_SPEED = 3, KIND_MOTION_SPEED = 4, KIND_LAST = 11, KIND_NONE = 12 };  // the game's own kinds: 0 to 11
#define PRESS_X 0x4ull
#define PRESS_ZL 0x100ull
#define PRESS_ZR 0x200ull
#define PRESS_CONFIRM 0x200000000ull
#define LABEL_ON 0xb7716ff893a1adf9ull   // the game's own "On" and "Off", in its language
#define LABEL_OFF 0xb7716cf893a1a8e0ull
#define LABEL_NUMBER 0x20c13d1754d1aa0eull  // what FN_DRAW_SLIDER writes its number with
typedef struct { uint64_t hash, text, length; } Name;  // (text: in main, as sounds keep the pointer)
static const Name k_panel = {0x801e693dd9658f72ull, 0x37dde2f, 15}, k_guide = {0xe2c06acab97c29c2ull, 0x378e1b1, 15},
                  k_snd_tab = {0x99ec3ab313e9662eull, 0x38278fe, 18}, k_snd_page = {0xa0f0ad69ba672bccull, 0x389ac88, 19},
                  k_snd_decide = {0xc1a949029450238full, 0x38a388a, 21};

// ---- ours
enum { ROW_KIND_MIN = 0x100, ROW_KIND_MAX = 0xf00000, MAX_ROWS = 256, MAX_TABS = 64, MAX_OWN = 32, POLL = 16 };
// Room in characters: what a pane stores less its end, or what is seen of it
enum { TITLE_MAX = 41, VALUE_MAX = 33, NUMBER_MAX = 12, GUIDE_MAX = 32, TWO_MAX = 22, THREE_MAX = 13 };
enum { INFO_COLUMNS = 48, INFO_LINES = 2 };  // (the longest lines of the game's own texts here)
enum { TAB_SLOT = 12, TAB_WIDGETS = 2, TAB_BOXES = 3, TABS_SHOWN = TAB_WIDGETS * TAB_BOXES };
enum { TAB_LATIN = 7, TAB_WIDE = 13, TAB_ROOM = 13 * TAB_LATIN };  // a tab's box: 13 Latin letters or 7 of the wide ones
#define TAB_PITCH 257.5f   // from box to box, also from one widget's last to the next one's first
#define TAB_MIDDLE 35.0f   // from the first box to its widget's middle
#define LABEL_OURS 0xce05e770ull  // upper half of our label hashes: no label of common/option has it
#define LABEL(kind, part) (LABEL_OURS << 32 | (uint64_t)(kind) << 8 | (part))
enum { PART_EMPTY, PART_TITLE, PART_VALUE, PART_PLACE, PART_CHOICE };  // PART_CHOICE + i: choice i's name
enum { KIND_TABS = 1 };  // no row's kind: LABEL(KIND_TABS, i) is the name in box i of the tab row
#define STILL_S 10.0      // the menu's picture is needed for that long when nothing more is heard of the menu...
#define MENU_GONE_S 0.3  // ... and once the menu is over
enum { FORM_TWO, FORM_THREE, FORM_LIST, FORM_SLIDER, FORM_ACTION, FORM_OFF };

typedef struct {
    char id[96], label[128], value[128];
    int type, form, choices, index;  // index: the chosen one
    float part;              // how far the slider's handle is, 0 to 1
    unsigned flags;
    bool enabled, restart_pending;
} Row;
typedef struct { char id[96], title[128]; } Tab;

static struct {
    uint64_t view, state;    // this opening's; state: known from its first event on
    bool on;                 // false: the game's own screen only
    int page, npages;        // 0: the game's; else g_tabs[page - 1]
    int turn;                // a page button waiting for the slide to end
    bool changed, guide;     // look at the entries again; our key guide entry is shown
    bool sliding;            // a page is on its way in
    bool opened, menu;       // opened just now, by the menu whose turn it is; that menu is known (g_menu)
    uint32_t generation, kind, next_kind;  // kind: the page's first row's
    unsigned passes;
    int nrows, nown;
    uint64_t panes;          // the tab row: for the pane functions, once all its panes are known to exist
    int tabs;                // names it has room for now, 0: not shown
    bool moved[TAB_WIDGETS], no_tabs;  // no_tabs: this screen isn't as expected, so it goes without
    uint64_t own[MAX_OWN];   // the game's rows
    char number[128];        // while FN_DRAW_SLIDER runs for a row of ours: the text for its number
    int key_serial;          // last seen ceus_settings_key_last_result serial
    char key_msg_id[96];     // entry id for key_msg feedback in the info box
    char key_msg[128];       // conflict/swap/cancel/timeout/reserved note
    bool info_dirty;         // refresh the info box on the next sync
} S;
static uint64_t g_menu;      // the pause menu the screen was opened from, until that is over
static Row g_rows[MAX_ROWS], g_new[MAX_ROWS];
static Tab g_tabs[MAX_TABS];

static bool logging(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("CEUS_OPTIONS_LOG"); on = e && *e && strcmp(e, "0"); }
    return on;
}
#define TRACE(...) do { if (logging()) LOG("[options] " __VA_ARGS__); } while (0)

// ------------------------------------------------------------------ guest memory
static bool ok(uint64_t p, uint64_t size) { return p >= GUEST_LO && p <= GUEST_HI - size && !(p & 7); }

typedef struct { uint64_t rows, data, count, capacity; } Model;
static bool model_get(uint64_t view, Model *m) {
    uint64_t model = LD64(view + VIEW_MODEL);
    if (!ok(model, 0x100)) return false;
    m->rows = model + MODEL_ROWS;
    m->data = LD64(m->rows + ROWS_DATA), m->count = LD64(m->rows + ROWS_COUNT);
    m->capacity = LD64(m->rows + ROWS_CAPACITY);
    return m->count <= m->capacity && m->capacity >= 1 && m->capacity <= 0x10000 && ok(m->data, m->capacity * 8);
}

#define CALL(c, fn, ...) game_call(c, MAIN_BASE + (fn), (const uint64_t[]){__VA_ARGS__}, \
                                   (int)(sizeof((const uint64_t[]){__VA_ARGS__}) / 8))

// Room on the guest's stack for what a call takes by address, given back by c->sp = sp
static uint64_t scratch(Cpu *c, uint64_t size) { return c->sp = (c->sp - size) & ~15ull; }

static uint64_t call_named(Cpu *c, uint32_t fn, uint64_t view, const Name *name) {  // view 0: the name is the only argument
    uint64_t sp = c->sp, at = scratch(c, 64);
    ST64(at, name->hash), ST64(at + 8, MAIN_BASE + name->text), ST64(at + 16, name->length), ST64(at + 24, 0);
    uint64_t r = view ? CALL(c, fn, view + VIEW_CONTROLS, at) : CALL(c, fn, at);
    c->sp = sp;
    return r;
}

static void shape(Cpu *c, uint64_t view, uint64_t slot, float frame) {  // a row widget's: 1 is three boxes
    GameRegs r;
    game_regs_save(c, &r);
    uint32_t bits;
    memcpy(&bits, &frame, 4);
    c->v[0] = bits;
    c->x[0] = view, c->x[1] = slot;
    guest_call(c, MAIN_BASE + FN_ROW_SHAPE);
    game_regs_restore(c, &r);
}

// ------------------------------------------------------------------ text
static uint32_t utf8_next(const char **s) {
    const unsigned char *p = (const unsigned char *)*s;
    int n = *p < 0x80 ? 1 : *p >= 0xc2 && *p < 0xe0 ? 2 : *p >= 0xe0 && *p < 0xf0 ? 3 : *p >= 0xf0 && *p < 0xf5 ? 4 : 0;
    uint32_t ch = n == 1 ? *p : n ? *p & (0x7f >> n) : 0;
    for (int i = 1; i < n; i++) {
        if ((p[i] & 0xc0) != 0x80) { n = 0; break; }
        ch = ch << 6 | (p[i] & 0x3f);
    }
    if (!n || (ch >= 0xd800 && ch < 0xe000) || ch > 0x10ffff) { ++*s; return '?'; }
    *s += n;
    return ch;
}

static int cut(uint16_t *t, int n) {  // where t can end before n: no half character, no space in front of the "..."
    if (n > 0 && t[n - 1] >= 0xd800 && t[n - 1] < 0xdc00) n--;
    while (n > 0 && (t[n - 1] == ' ' || t[n - 1] == '\n')) n--;
    return n;
}

// At most max characters, "..." when cut. Control characters become spaces: 0x10 starts one of the game's tags, with
// its length behind it. lines: keep line breaks.
static int utf16(const char *s, uint16_t *out, int max, bool lines) {
    int n = 0;
    while (*s) {
        uint32_t ch = utf8_next(&s);
        if ((ch < 0x20 && !(lines && ch == '\n')) || ch == 0x7f) ch = ' ';
        int k = ch > 0xffff ? 2 : 1;
        if (n + k > max) {
            n = cut(out, n < max ? n : max - 1);
            out[n++] = 0x2026;
            break;
        }
        if (k == 2) out[n++] = (uint16_t)(0xd800 + ((ch - 0x10000) >> 10)), ch = 0xdc00 + (ch & 0x3ff);
        out[n++] = (uint16_t)ch;
    }
    return n;
}

static bool buffer_put(uint64_t buf, const uint16_t *t, int n) {  // into one of the game's text buffers
    if (!ok(buf, BUF_SIZE) || !LD8(buf + BUF_VALID)) return false;
    uint64_t text = LD64(buf + BUF_TEXT);
    int room = LD16(buf + BUF_CAPACITY);
    if (room < 1 || text < GUEST_LO || text > GUEST_HI - 0x20000 || (text & 1)) return false;
    if (n > room - 1) n = cut((uint16_t *)t, room - 1);
    for (int i = 0; i < n; i++) ST16(text + 2 * (uint64_t)i, t[i]);
    ST16(text + 2 * (uint64_t)n, 0);
    ST16(buf + BUF_LENGTH, n);
    return true;
}

static uint64_t template_buffer(uint64_t view) {
    uint64_t manager = LD64(view + VIEW_TEXT);
    return ok(manager, TEXT_SIZE) ? LD64(manager + TEXT_TEMPLATE) : 0;
}

static int columns(uint16_t ch) {  // Chinese, Japanese and Korean characters are twice as wide
    return (ch >= 0x1100 && ch < 0x1200) || (ch >= 0x2e80 && ch < 0xd7b0) || (ch >= 0xf900 && ch < 0xfb00) ||
           (ch >= 0xff00 && ch < 0xff61) ? 2 : 1;
}

// t in lines of INFO_COLUMNS, broken at spaces where there are any, to out (room for 2 * n). -1: more than INFO_LINES
static int wrap(const uint16_t *t, int n, uint16_t *out) {
    int k = 0, lines = 1, col = 0, space = -1, space_col = 0;
    for (int i = 0; i < n; i++) {
        if (t[i] == '\n') { out[k++] = '\n', lines++, col = 0, space = -1; continue; }
        int w = columns(t[i]);
        if (t[i] == ' ') space = k, space_col = col;
        else if (col + w > INFO_COLUMNS) {
            if (space >= 0) out[space] = '\n', col -= space_col + 1;
            else out[k++] = '\n', col = 0;
            space = -1, lines++;
        }
        out[k++] = t[i], col += w;
    }
    return lines <= INFO_LINES ? k : -1;
}

// The info box: the description, then what else there is to know. The description is cut where both don't fit.
static int info_text(const char *id, uint16_t out[1200]) {
    CeusSettingInfo e;
    if (!ceus_settings_info(id, &e)) return 0;
    char cap_id[96] = "";
    const char *note = "";
    if (e.type == CEUS_SETTING_KEY && ceus_settings_key_capture_active(cap_id, (int)sizeof cap_id, NULL) && !strcmp(cap_id, id))
        note = TR("Esc cancels.", "Esc cancela.");
    else if (e.type == CEUS_SETTING_KEY && S.key_msg[0] && !strcmp(S.key_msg_id, id))
        note = S.key_msg;
    else if (!e.enabled) note = TR("Not available right now.", "Indisponível agora.");
    else if (e.restart_pending) note = TR("Restart the game to use this.", "Reinicie o jogo para usar isso.");
    uint16_t t[600], tail[160];
    int n = cut(t, utf16(e.description, t, 511, true)), ntail = utf16(note, tail, 150, false), whole = n;
    for (;;) {
        int k = n;
        if (n < whole) t[k++] = 0x2026;
        if (k && ntail) t[k++] = ' ';
        memcpy(t + k, tail, (size_t)ntail * 2);
        k = wrap(t, k + ntail, out);
        if (k >= 0 || !n) return k < 0 ? 0 : k;
        for (int i = 0; i < n; i++) if (t[i] == '\n') t[i] = ' ';  // (no room for breaks of its own)
        int m = n - 1;
        while (m > 0 && t[m] != ' ') m--;
        n = cut(t, m > 0 && n - m < 24 ? m : n - 1);
        while (n > 0 && strchr(",;:.", t[n - 1] < 0x80 ? t[n - 1] : 'x')) n--;
    }
}

// ------------------------------------------------------------------ the registry's side
static bool fits(const char *s, int max) {
    uint16_t t[128];
    return utf16(s, t, 127, false) <= max;
}

static void row_set(Row *r, const CeusSettingInfo *e) {
    memset(r, 0, sizeof *r);  // (rows are compared whole)
    snprintf(r->id, sizeof r->id, "%s", e->id);
    snprintf(r->label, sizeof r->label, "%s", e->label);
    snprintf(r->value, sizeof r->value, "%s", e->value_text);
    r->type = e->type, r->flags = e->flags, r->choices = e->choice_count, r->enabled = e->enabled;
    r->restart_pending = e->restart_pending;
    switch (e->type) {
    case CEUS_SETTING_TOGGLE: r->form = FORM_TWO, r->index = e->value == 0; break;  // ("On" is the left one, as in the game)
    case CEUS_SETTING_SLIDER:
        r->form = FORM_SLIDER;
        if (e->max > e->min) r->part = (float)((e->value - e->min) / (e->max - e->min));
        r->part = r->part > 0 ? r->part < 1 ? r->part : 1 : 0;
        break;
    case CEUS_SETTING_CHOICE: {
        int n = e->choice_count, max = n == 2 ? TWO_MAX : THREE_MAX;
        r->index = (int)e->value, r->form = n == 2 ? FORM_TWO : n == 3 ? FORM_THREE : FORM_LIST;
        for (int i = 0; i < n && r->form != FORM_LIST; i++) {
            char name[128];
            if (!ceus_settings_choice_text(r->id, i, name, sizeof name) || !fits(name, max)) r->form = FORM_LIST;
        }
        break;
    }
    case CEUS_SETTING_KEY:
        r->form = FORM_ACTION;
        break;
    default:
        r->form = FORM_ACTION;
        if (!r->value[0]) snprintf(r->value, sizeof r->value, "%s", TR("Press A", "Aperte A"));
    }
    if (!e->enabled) r->form = FORM_OFF;  // its value in the colour of a value not chosen, and nothing highlighted
}

static int rows_read(const char *tab, Row *out) {
    int n = 0;
    CeusSettingInfo e;
    for (int i = 0; ceus_settings_entry_info(tab, i, &e); i++) {
        if (!e.visible) continue;
        if (n == MAX_ROWS) { TRACE("tab %s: only its first %d rows are shown\n", tab, MAX_ROWS); break; }
        row_set(&out[n++], &e);
    }
    return n;
}

static bool tabs_read(void) {  // true: other tabs, names or order than before
    CeusSettingTabInfo t;
    int n = 0;
    bool other = false;
    S.generation = ceus_settings_generation();  // (first: a change from here on is seen next time)
    for (int i = 0; n < MAX_TABS && ceus_settings_tab_info(i, &t); i++) {
        CeusSettingInfo e;
        bool any = false;
        for (int k = 0; !any && ceus_settings_entry_info(t.id, k, &e); k++) any = e.visible;
        if (!any) continue;
        other |= strcmp(g_tabs[n].id, t.id) || strcmp(g_tabs[n].title, t.title);
        memcpy(g_tabs[n].id, t.id, sizeof t.id);
        memcpy(g_tabs[n].title, t.title, sizeof t.title);
        n++;
    }
    other |= S.npages != n + 1;
    S.npages = n + 1;
    return other;
}

static const char *page_title(int page) { return page ? g_tabs[page - 1].title : TR("Settings", "Ajustes"); }

static Row *row_of(uint32_t kind) {
    return S.on && S.page && kind >= S.kind && kind - S.kind < (uint32_t)S.nrows ? &g_rows[kind - S.kind] : NULL;
}

// ------------------------------------------------------------------ the page
static void pages_show(Cpu *c, uint64_t view);

// Something isn't as the analysis says: this opening goes on as the game's own screen
static void give_up(uint64_t view, const char *why) {
    LOG("[options] %s: only the game's own settings this time\n", why);
    Model m;
    if (S.on && model_get(view, &m) && m.capacity >= (uint64_t)S.nown) {  // (it had them all once: there is room)
        for (int i = 0; i < S.nown; i++) ST64(m.data + 8 * (uint64_t)i, S.own[i]);
        ST64(m.rows + ROWS_COUNT, S.nown);
    }
    S.on = false, S.page = 0;
}

// Puts S.page's rows into the screen's list, with the cursor on row sel. first: the top row wanted
static bool build(Cpu *c, uint64_t view, int sel, int first) {
    Model m;
    uint64_t panel = call_named(c, FN_FIND_PANEL, view, &k_panel);
    uint64_t window = ok(panel, PANEL_SIZE) && LD8(panel + PANEL_READY) == 1 ? LD64(panel + PANEL_WINDOW) : 0;
    if (!ok(window, 0x30) || !model_get(view, &m) || LD32(window + WINDOW_COUNT) != m.count) {
        give_up(view, "the list isn't where it should be");
        pages_show(c, view);
        return false;
    }
    int n = S.page ? S.nrows : S.nown, shown = (int)LD32(window + WINDOW_ROWS);
    if (shown < 1 || shown > 14) shown = 9;
    if (sel >= n) sel = n - 1;
    if (sel < 0) sel = 0;
    if (first > sel) first = sel;
    if (first < sel - shown + 1) first = sel - shown + 1;
    if (first > n - shown) first = n - shown;
    if (first < 0) first = 0;

    uint64_t sp = c->sp, row = scratch(c, 64);
    ST64(m.rows + ROWS_COUNT, 0);
    for (int i = 0; i < n; i++) {
        ST64(row, S.page ? S.kind + (uint64_t)i : S.own[i]);
        CALL(c, FN_PUSH_ROW, m.rows, row);
    }
    c->sp = sp;
    bool good = model_get(view, &m) && m.count == (uint64_t)n;
    if (!good) {
        give_up(view, "the list doesn't take the rows");
        sel = first = 0;
    }
    // Nothing selected: the panel would draw the old row's value on a widget that shows another row by now
    ST32(view + VIEW_KIND, KIND_NONE);
    ST32(view + VIEW_ROW, 0xffffffffu);
    CALL(c, FN_PANEL_SCROLL, panel, (uint64_t)first);
    CALL(c, FN_PANEL_CURSOR, panel, (uint64_t)(sel - first), 0);
    CALL(c, FN_PANEL_BUILD, panel);
    if (!good) pages_show(c, view);
    TRACE("page %d of %d: %d rows, row %d, kind %x selected\n", S.page, S.npages, n, sel, LD32(view + VIEW_KIND));
    return good;
}

static void rows_count(int n) {  // g_rows has n other rows: they get kinds no row had before
    S.nrows = n;
    S.kind = S.next_kind;
    S.next_kind += (uint32_t)n;
    if (S.next_kind > ROW_KIND_MAX) S.next_kind = ROW_KIND_MIN;
}

static bool page_open(Cpu *c, uint64_t view, int page) {
    int n = page ? rows_read(g_tabs[page - 1].id, g_rows) : 0;
    if (page && !n) page = 0;  // (hidden since tabs_read; the list must never be empty)
    S.page = page;
    rows_count(n);
    bool r = build(c, view, 0, 0);
    if (r) pages_show(c, view);
    return r;
}

// "Graphics 2/7" next to X at the bottom, for the page shown
static void guide_show(Cpu *c, uint64_t view) {
    bool want = S.on && S.npages > 1;
    if (!want && !S.guide) return;
    uint64_t guide = call_named(c, FN_FIND_GUIDE, view, &k_guide), buf = template_buffer(view);
    if (!ok(guide, GUIDE_SIZE) || !ok(LD64(guide + GUIDE_ENTRY + 8), BUF_SIZE)) return;
    char place[32] = "";
    uint16_t t[GUIDE_MAX + 1], end[32];
    if (want) snprintf(place, sizeof place, " %d/%d", S.page + 1, S.npages);
    int nend = utf16(place, end, 31, false), n = 0;
    if (want) n = utf16(page_title(S.page), t, GUIDE_MAX - nend, false);
    memcpy(t + n, end, (size_t)nend * 2);
    if (!buffer_put(buf, t, n + nend)) return;
    uint64_t sp = c->sp, at = scratch(c, 64);
    ST64(at, buf);
    CALL(c, FN_GUIDE_ENTRY, guide, 2, want ? ICON_X : ICON_NONE, at);
    c->sp = sp;
    CALL(c, FN_GUIDE_SHOW, guide, 1);
    S.guide = want;
}

// ------------------------------------------------------------------ the row of tab names
static uint64_t name_hash(const char *s) {
    uint64_t h = 0xcbf29ce484222645ull;  // (FNV-1a with the game's own start value)
    for (; *s; s++) h = (h ^ (uint8_t)*s) * 0x100000001b3ull;
    return h;
}

enum { NAME_ROOM = 80 };
static uint64_t name_put(uint64_t at, const char *s) {  // a Name for the game, its text right behind it
    size_t n = strlen(s);
    ST64(at, name_hash(s)), ST64(at + 8, at + 32), ST64(at + 16, n), ST64(at + 24, 0);
    for (size_t i = 0; i <= n; i++) ST8(at + 32 + i, s[i]);
    return at;
}

// "" is the widget. The rest is its bar and the title's box, both hidden here
static const char *const k_tab_parts[] = {"", "_W_base_00", "_W_heading_00", "_W_heading_ds_00"};
enum { TAB_PARTS = sizeof k_tab_parts / sizeof *k_tab_parts };
#define TAB_PARENT "pane_N_wacl_00"
static void tab_pane(char out[NAME_ROOM - 32], int widget, int part) {
    snprintf(out, NAME_ROOM - 32, "pane_L_settings_list_%02d%s", TAB_SLOT + widget, k_tab_parts[part]);
}

static uint64_t pane_find(uint64_t table, uint64_t count, const char *name) {
    uint64_t hash = name_hash(name), i = 0;
    while (i < count && LD64(table + i * ENTRY_SIZE) != hash) i++;
    uint64_t pane = i < count ? LD64(table + i * ENTRY_SIZE + ENTRY_PANE) : 0;
    return ok(pane, PANE_SIZE) ? pane : 0;
}

static uint64_t pane_table(Cpu *c, uint64_t view, uint64_t *panes, uint64_t *count) {  // 0: not as expected
    uint64_t panel = call_named(c, FN_FIND_PANEL, view, &k_panel);
    *panes = ok(panel, PANEL_SIZE) ? LD64(panel + PANEL_PANES) : 0;
    uint64_t text = ok(*panes, PANES_SIZE) ? LD64(*panes + PANES_TEXT) : 0;
    uint64_t table = ok(text, TEXT_SIZE) ? LD64(text + TEXT_PANES) : 0;
    *count = table ? LD64(text + TEXT_PANE_COUNT) : 0;
    return *count && *count < 0x10000 && ok(table, *count * ENTRY_SIZE) ? table : 0;
}

// Looks at everything the tab row will write to before anything is written: whole or not at all
static bool tabs_find(Cpu *c, uint64_t view) {
    uint64_t panes, count, table = pane_table(c, view, &panes, &count), buf = template_buffer(view);
    char name[NAME_ROOM - 32] = "the pane table";
    bool good = ok(buf, BUF_SIZE) && LD8(buf + BUF_VALID) && table;
    if (good) snprintf(name, sizeof name, TAB_PARENT), good = pane_find(table, count, name);
    for (int i = 0; good && i < TAB_WIDGETS * TAB_PARTS; i++) {
        tab_pane(name, i / TAB_PARTS, i % TAB_PARTS);
        uint64_t pane = pane_find(table, count, name);
        good = pane && ok(LD64(pane + PANE_PARENT), PANE_SIZE);  // (it is taken out of its parent first)
    }
    if (good) S.panes = panes;
    else LOG("[options] no row of tab names this time: %s isn't as expected\n", name);
    return good;
}

static void tabs_place(Cpu *c, uint64_t view, int n) {  // room for n names, centred
    const char *e = getenv("CEUS_OPTIONS_TABS");
    float y = e && *e ? strtof(e, NULL) : 434;
    uint64_t sp = c->sp, name = scratch(c, 2 * NAME_ROOM + 16), other = name + NAME_ROOM, at = other + NAME_ROOM;
    for (int i = 0; i < TAB_WIDGETS; i++) {
        uint64_t slot = TAB_SLOT + (uint64_t)i;
        char s[NAME_ROOM - 32];
        tab_pane(s, i, 0), name_put(name, s);
        if (i * TAB_BOXES >= n) {
            if (S.moved[i]) CALL(c, FN_PANE_VISIBLE, S.panes, name, 0);
            continue;
        }
        if (!S.moved[i]) CALL(c, FN_PANE_PARENT, S.panes, name_put(other, TAB_PARENT), name);
        S.moved[i] = true;
        float to[2] = {(float)(i * TAB_BOXES) * TAB_PITCH - (float)(n - 1) / 2 * TAB_PITCH + TAB_MIDDLE, y};
        uint32_t bits[2];
        memcpy(bits, to, sizeof bits);
        ST32(at, bits[0]), ST32(at + 4, bits[1]);
        CALL(c, FN_PANE_PLACE, S.panes, name, at);
        for (int part = 1; part < TAB_PARTS; part++) {
            tab_pane(s, i, part);
            CALL(c, FN_PANE_VISIBLE, S.panes, name_put(other, s), 0);
        }
        CALL(c, FN_ROW_TITLE, view, slot, LABEL(KIND_TABS, TABS_SHOWN));  // (no such box: an empty text)
        shape(c, view, slot, 1);
        // (not through the widget's control: the list would hide every shown one when it is built again)
        CALL(c, FN_PANE_VISIBLE, S.panes, name, 1);
    }
    c->sp = sp;
    S.tabs = n;
    TRACE("tab row: room for %d of %d names, height %g\n", n, S.npages, y);
}

static int tabs_first(void) {  // the page in the first box: the one shown stays in sight, with two before it if there are
    int first = S.page - 2, last = S.npages - TABS_SHOWN;
    if (first > last) first = last;
    return first < 0 ? 0 : first;
}

static int tab_text(int i, uint16_t out[TITLE_MAX + 1]) {  // "<" and ">" at the ends where there are more
    int page = tabs_first() + i, n = 0, room = TAB_ROOM, w = 0, fit = 0;
    if (!S.on || i >= TABS_SHOWN || page >= S.npages) return 0;
    bool before = !i && page, after = i == TABS_SHOWN - 1 && page < S.npages - 1;
    if (before) out[n++] = '<', out[n++] = ' ';
    room -= (before + after) * 2 * TAB_LATIN;
    uint16_t t[128];
    int len = utf16(page_title(page), t, 127, false);
    for (int k = 0; k < len; k++) {
        w += columns(t[k]) == 2 ? TAB_WIDE : TAB_LATIN;
        if (w <= room - TAB_LATIN) fit = k + 1;
    }
    if (w > room) len = cut(t, fit), t[len++] = 0x2026;
    memcpy(out + n, t, (size_t)len * 2), n += len;
    if (after) out[n++] = ' ', out[n++] = '>';
    return n;
}

static void tabs_show(Cpu *c, uint64_t view) {
    int n = !S.on || S.npages < 2 ? 0 : S.npages < TABS_SHOWN ? S.npages : TABS_SHOWN;
    if (S.no_tabs || (!n && !S.tabs)) return;
    if (!S.panes && !tabs_find(c, view)) { S.no_tabs = true; return; }
    if (n != S.tabs) tabs_place(c, view, n);
    int lit = S.page - tabs_first();
    for (int i = 0; i * TAB_BOXES < n; i++) {
        uint64_t slot = TAB_SLOT + (uint64_t)i;
        for (int k = 0; k < TAB_BOXES; k++)  // (all three: a box without a tab still has the layout's text)
            CALL(c, FN_ROW_COLUMN, view, (uint64_t)k, slot, LABEL(KIND_TABS, (uint64_t)(i * TAB_BOXES + k)));
        CALL(c, FN_LIGHT_COLUMN, view, lit / TAB_BOXES == i ? (uint64_t)(lit % TAB_BOXES) : 0xffffffffu, TAB_BOXES, slot, 1);
    }
}

static void pages_show(Cpu *c, uint64_t view) {  // which page this is: at the bottom, and in the row of names
    guide_show(c, view);
    tabs_show(c, view);
}

// The arrow beside the selected row is put there once, by where the row is at that moment: with a page still sliding in
// that is beside its place. So it is put there again in every pass up to the first one after the slide.
static void cursor_follow(Cpu *c, uint64_t view) {
    bool over = CALL(c, FN_NO_ANIMATION, view) & 1;
    uint64_t panel = call_named(c, FN_FIND_PANEL, view, &k_panel);
    uint64_t cursor = ok(panel, PANEL_SIZE) ? LD64(panel + PANEL_CURSOR) : 0;
    if (ok(cursor, CURSOR_SIZE) && LD64(cursor) == MAIN_BASE + CURSOR_VTABLE) ST8(cursor + CURSOR_PLACE, 1);
    S.sliding = !over;
}

// Follows what changed in the registry: tabs and entries that came, went or are hidden now, and other values. Only from
// the pad hook: the panel is in the middle of its rows in the other ones.
static void sync(Cpu *c, uint64_t view) {
    int page = S.page;
    Tab now = {.id = ""};
    if (page) now = g_tabs[page - 1];
    S.changed = false;
    bool other = tabs_read();
    if (page) {
        page = 0;
        for (int i = 1; i < S.npages; i++) if (!strcmp(g_tabs[i - 1].id, now.id)) page = i;
        if (!page) {  // its tab is gone: the one in its place
            TRACE("tab %s is gone\n", now.id);
            page_open(c, view, S.page < S.npages ? S.page : S.npages - 1);
            return;
        }
    }
    S.page = page;
    if (other) pages_show(c, view);
    if (!page) return;

    int n = rows_read(now.id, g_new), sel = (int)(LD32(view + VIEW_KIND) - S.kind);
    if (!n) { S.changed = true; return; }  // (just now: the next pass finds the tab gone)
    if (sel < 0 || sel >= S.nrows) sel = 0;
    bool same = n == S.nrows;
    for (int i = 0; same && i < n; i++) same = !strcmp(g_new[i].id, g_rows[i].id);
    if (!same) {  // the cursor stays on its entry, or where that was
        uint64_t panel = call_named(c, FN_FIND_PANEL, view, &k_panel);
        uint64_t window = ok(panel, PANEL_SIZE) ? LD64(panel + PANEL_WINDOW) : 0;
        int first = ok(window, 0x30) ? (int)LD32(window + WINDOW_FIRST) : 0, at = -1;
        for (int i = sel; at < 0 && i >= 0; i--)
            for (int k = 0; at < 0 && k < n; k++) if (!strcmp(g_new[k].id, g_rows[i].id)) at = k;
        memcpy(g_rows, g_new, (size_t)n * sizeof *g_rows);
        rows_count(n);
        build(c, view, at, first);
        return;
    }
    if (!memcmp(g_rows, g_new, (size_t)n * sizeof *g_rows)) {
        if (S.info_dirty && S.state) {
            S.info_dirty = false;
            CALL(c, FN_SHOW_INFO, S.state, S.kind + (uint64_t)sel);
        }
        return;
    }
    bool info = S.info_dirty || g_rows[sel].enabled != g_new[sel].enabled ||
                g_rows[sel].restart_pending != g_new[sel].restart_pending ||
                (g_rows[sel].type == CEUS_SETTING_KEY && strcmp(g_rows[sel].value, g_new[sel].value));
    S.info_dirty = false;
    memcpy(g_rows, g_new, (size_t)n * sizeof *g_rows);
    uint64_t panel = call_named(c, FN_FIND_PANEL, view, &k_panel);
    if (ok(panel, PANEL_SIZE)) CALL(c, FN_PANEL_REFRESH, panel);
    if (info && S.state) CALL(c, FN_SHOW_INFO, S.state, S.kind + (uint64_t)sel);
}

// ------------------------------------------------------------------ one row on its widget
#define HANDLE_WAY 616.0f  // the handle's, from end to end around the middle
#define BAR_LONG 620.0f    // the coloured bar when full...
#define BAR_LEAST 20.0f    // ... and the shortest its two round ends allow

// A widget has three animations that place its slider's handle: for 11, 5 and 4 positions. One that was started goes on
// writing the handle, also after the widget got another row, so the others must be stopped.
static void slider_stop(Cpu *c, uint64_t view, uint64_t slot, const char *steps) {
    char s[96];
    snprintf(s, sizeof s, "anime_L_settings_list_%02d_L_option_slider_00_control_slider%s", (int)slot, steps);
    uint64_t sp = c->sp;
    CALL(c, FN_STOP_ANIMATION, view + VIEW_CONTROLS, name_put(scratch(c, 32 + sizeof s), s));
    c->sp = sp;
}

// The game's own animation knows 11 places and jumps from one to the next, so it is stopped and the handle and the bar
// are put where the value is. An animation that is started again writes all of this, so no other row is left with it.
static void slider_place(Cpu *c, uint64_t view, uint64_t slot, float part) {
    uint64_t panes, count, table = pane_table(c, view, &panes, &count), found[2] = {0, 0};
    for (int i = 0; table && i < 2; i++) {
        char s[96];
        snprintf(s, sizeof s, "pane_L_settings_list_%02d_L_option_slider_00_%s", (int)slot,
                 i ? "W_slider_gauge_00" : "N_slider_knob_00");
        found[i] = pane_find(table, count, s);
    }
    if (!found[0] || !found[1]) {  // it stays at the nearest of the 11
        TRACE("slot %d: no handle to place\n", (int)slot);
        return;
    }
    slider_stop(c, view, slot, "");
    float x = HANDLE_WAY * (part - 0.5f), width = fmaxf(BAR_LONG * part, BAR_LEAST);
    uint32_t bits[2];
    memcpy(&bits[0], &x, 4), memcpy(&bits[1], &width, 4);
    ST32(found[0] + PANE_X, bits[0]), ST32(found[1] + PANE_WIDTH, bits[1]);
    ST8(found[1] + PANE_ALPHA, part > 0 ? 255 : 0);
    for (int i = 0; i < 2; i++) ST8(found[i] + PANE_FLAGS, LD8(found[i] + PANE_FLAGS) | PANE_MOVED);
}

static void row_draw(Cpu *c, uint64_t view, uint32_t kind, uint64_t slot, bool focused, bool texts) {
    const Row *r = row_of(kind);
    uint64_t col = 0, cols = 2;
    switch (r->form) {
    case FORM_SLIDER:
        slider_stop(c, view, slot, "_step5"), slider_stop(c, view, slot, "_step4");
        snprintf(S.number, sizeof S.number, "%s", r->value[0] ? r->value : " ");
        CALL(c, FN_DRAW_SLIDER, view, (uint64_t)lroundf(10 * r->part), 0, 10, slot, focused);
        S.number[0] = 0;
        slider_place(c, view, slot, r->part);
        return;
    case FORM_TWO: col = (uint64_t)r->index; break;
    case FORM_THREE: col = (uint64_t)r->index, cols = 3; break;
    case FORM_OFF: col = 2, focused = false;  /* fallthrough */
    default:
        if (texts) {
            CALL(c, FN_ROW_COLUMN, view, 0, slot, LABEL(kind, PART_VALUE));
            CALL(c, FN_ROW_COLUMN, view, 1, slot, LABEL(kind, r->form == FORM_LIST ? PART_PLACE : PART_EMPTY));
        }
    }
    CALL(c, FN_LIGHT_COLUMN, view, col, cols, slot, focused);
}

// Every text and the shape each time: the widget may have shown any other row before
static void row_bind(Cpu *c, uint64_t view, uint32_t kind, uint64_t slot, bool focused) {
    const Row *r = row_of(kind);
    uint64_t title = LABEL(kind, PART_TITLE);
    TRACE("slot %d: %s = %s%s\n", (int)slot, r->id, r->value, focused ? " (selected)" : "");
    switch (r->form) {
    case FORM_SLIDER: CALL(c, FN_ROW_SLIDER, view, slot, title); break;
    case FORM_TWO:
        if (r->type == CEUS_SETTING_TOGGLE) CALL(c, FN_ROW_TWO, view, slot, title, LABEL_ON, LABEL_OFF);
        else CALL(c, FN_ROW_TWO, view, slot, title, LABEL(kind, PART_CHOICE), LABEL(kind, PART_CHOICE + 1));
        break;
    case FORM_THREE:
        CALL(c, FN_ROW_TITLE, view, slot, title);
        for (uint64_t i = 0; i < 3; i++) CALL(c, FN_ROW_COLUMN, view, i, slot, LABEL(kind, PART_CHOICE + i));
        shape(c, view, slot, 1);
        break;
    default:
        CALL(c, FN_ROW_TWO, view, slot, title, LABEL(kind, PART_VALUE), LABEL(kind, r->form == FORM_LIST ? PART_PLACE : PART_EMPTY));
    }
    row_draw(c, view, kind, slot, focused, false);
}

static int label_text(uint64_t label, uint16_t out[TITLE_MAX + 1]) {
    int part = (int)(label & 0xff);
    const Row *r = row_of((uint32_t)label >> 8);
    char b[128] = "";
    if ((uint32_t)label >> 8 == KIND_TABS) return tab_text(part, out);
    if (!r) return 0;
    if (part == PART_TITLE) {
        if (r->flags & CEUS_SETTING_RESTART) {
            const char *mark = TR(" (restart)", " (reiniciar)");
            uint16_t m[32];
            int mlen = utf16(mark, m, 31, false);
            int n = utf16(r->label, out, TITLE_MAX - mlen, false);
            memcpy(out + n, m, (size_t)mlen * 2);
            return n + mlen;
        }
        return utf16(r->label, out, TITLE_MAX, false);
    }
    if (part == PART_VALUE) snprintf(b, sizeof b, "%s", r->value);
    else if (part == PART_PLACE) snprintf(b, sizeof b, "%d / %d", r->index + 1, r->choices);
    else if (part >= PART_CHOICE) ceus_settings_choice_text(r->id, part - PART_CHOICE, b, sizeof b);
    return utf16(b, out, VALUE_MAX, false);
}

// ------------------------------------------------------------------ the hooks
static bool ready(void);

GAME_HOOK(options_build_list, MAIN_BASE + FN_BUILD_LIST) {
    uint64_t view = c->x[0];
    options_build_list_original(c);
    memset(&S, 0, sizeof S);
    if (!ready()) return;
    S.view = view, S.next_kind = ROW_KIND_MIN;
    Model m;
    bool good = ok(view, VIEW_SIZE) && model_get(view, &m) && m.count >= 1 && m.count <= MAX_OWN;
    for (uint64_t i = 0; good && i < m.count; i++) {
        S.own[i] = LD64(m.data + 8 * i);
        good = (uint32_t)S.own[i] <= KIND_LAST && (i || !(uint32_t)S.own[i]);  // (the screen opens on kind 0)
    }
    if (!good) { give_up(view, "the game's rows aren't the ones expected"); return; }
    S.nown = (int)m.count;
    S.on = S.opened = true;
    ceus_settings_key_last_result(NULL, 0, NULL, 0, &S.key_serial);
    settings_picture_still(STILL_S);
    tabs_read();
    TRACE("opened: %d rows of the game, %d pages\n", S.nown, S.npages);
}

static bool mine(uint64_t view) { return S.on && view == S.view; }

GAME_HOOK(options_bind_row, MAIN_BASE + FN_BIND_ROW) {
    uint64_t view = c->x[0];
    uint32_t row = (uint32_t)c->x[1], slot = (uint32_t)c->x[3];
    Model m;
    if (mine(view) && S.page) {  // (never the game's: it would read past a shorter list, where its own rows were)
        uint32_t kind = model_get(view, &m) && row < m.count ? LD32(m.data + 8 * (uint64_t)row) : 0;
        if (row_of(kind) && slot < 100) row_bind(c, view, kind, slot, kind == LD32(view + VIEW_KIND));
        return;
    }
    if (mine(view) && slot < 100 && model_get(view, &m) && row < m.count) {  // back on the game's page: our slider's
        uint32_t kind = LD32(m.data + 8 * (uint64_t)row);
        if (kind == KIND_CAMERA_SPEED || kind == KIND_MOTION_SPEED) slider_stop(c, view, slot, "");
    }
    __attribute__((musttail)) return options_bind_row_original(c);
}

GAME_HOOK(options_draw_value, MAIN_BASE + FN_DRAW_VALUE) {
    uint64_t view = c->x[0];
    uint32_t kind = (uint32_t)c->x[1], slot = (uint32_t)c->x[2];
    if (kind >= ROW_KIND_MIN) {
        Row *r = mine(view) ? row_of(kind) : NULL;
        CeusSettingInfo e;
        if (r && slot < 100 && ceus_settings_info(r->id, &e)) {
            Row now;
            row_set(&now, &e);
            if (now.form == r->form) memcpy(r, &now, sizeof now);  // (else the widget must be bound again: sync does)
            row_draw(c, view, kind, slot, c->x[3] & 1, true);
        }
        return;
    }
    __attribute__((musttail)) return options_draw_value_original(c);
}

GAME_HOOK(options_event, MAIN_BASE + FN_EVENT) {
    uint64_t state = c->x[0];
    uint32_t kind = (uint32_t)c->x[1], event = (uint32_t)c->x[2];
    bool here = S.on && ok(state, STATE_SIZE) && LD64(state + STATE_VIEW) == S.view;
    if (here) S.state = state;
    if (event != EVENT_SELECTED && (kind >= ROW_KIND_MIN || (here && S.page))) {  // never the game's: Y would reset its options
        uint64_t result = 0;
        if (ceus_settings_key_capture_active(NULL, 0, NULL)) {
            c->x[0] = 0;
            return;
        }
        Row *r = here ? row_of(kind) : NULL;
        if (event == EVENT_DEFAULTS && here && S.page) {
            // From the last one: an entry that another one shows goes back before that one hides it. Then again for
            // those that only now can be changed.
            for (int i = S.nrows - 1; i >= 0; i--) ceus_settings_reset(g_rows[i].id);
            for (int i = 0; i < S.nrows; i++) ceus_settings_reset(g_rows[i].id);
            S.key_msg[0] = 0;
            TRACE("page %d back to its defaults\n", S.page);
            S.changed = true;
            result = 1;
        } else if (r && event <= EVENT_RIGHT) {
            int dir = event == EVENT_LEFT ? -1 : 1;
            if (r->type == CEUS_SETTING_TOGGLE) dir = -dir;  // ("On" is on the left)
            int e = ceus_settings_step(r->id, dir, false);
            TRACE("%s %s: %d\n", r->id, event == EVENT_LEFT ? "left" : "right", e);
            S.changed = true;  // (also when nothing did: it may have disarmed a "Press again")
            result = e == CEUS_SETTINGS_OK;
        }
        c->x[0] = result;
        return;
    }
    __attribute__((musttail)) return options_event_original(c);
}

GAME_HOOK(options_info_text, MAIN_BASE + FN_INFO_TEXT) {
    uint32_t kind = (uint32_t)c->x[1];
    if (kind >= ROW_KIND_MIN) {  // (the game looks its text up without a check: it gets a kind it has)
        uint64_t view = c->x[0], result = c->x[8];
        c->x[1] = 0;
        options_info_text_original(c);
        const Row *r = mine(view) ? row_of(kind) : NULL;
        uint16_t t[1200];
        int n = r ? info_text(r->id, t) : 0;
        if (ok(result, 8)) buffer_put(LD64(result), t, n);
        return;
    }
    __attribute__((musttail)) return options_info_text_original(c);
}

GAME_HOOK(options_set_text, MAIN_BASE + FN_SET_TEXT) {
    uint64_t view = c->x[0], label = c->x[1];
    bool number = label == LABEL_NUMBER && S.number[0] && mine(view);
    if (label >> 32 == LABEL_OURS || number) {
        uint16_t t[TITLE_MAX + 1];
        int n = number ? utf16(S.number, t, NUMBER_MAX, false) : mine(view) ? label_text(label, t) : 0;
        if (buffer_put(template_buffer(view), t, n)) CALL(c, FN_SHOW_TEXT, LD64(view + VIEW_TEXT), c->x[2], 10);
        return;
    }
    __attribute__((musttail)) return options_set_text_original(c);
}

GAME_HOOK(options_key_guide, MAIN_BASE + FN_KEY_GUIDE) {
    uint64_t view = c->x[0];
    options_key_guide_original(c);
    if (mine(view)) S.guide = false, pages_show(c, view);
}

static void confirm(Cpu *c, uint64_t view) {
    Row *r = row_of(LD32(view + VIEW_KIND));
    if (!r) return;
    bool action = r->type == CEUS_SETTING_ACTION || r->type == CEUS_SETTING_KEY;
    char id[96];
    memcpy(id, r->id, sizeof id);
    if (r->type == CEUS_SETTING_KEY) S.key_msg[0] = 0, S.info_dirty = true;
    int e = ceus_settings_activate(id);
    TRACE("%s confirmed: %d\n", id, e);
    S.changed = true;
    if (e == CEUS_SETTINGS_OK || e == CEUS_SETTINGS_PRESS_AGAIN) call_named(c, FN_SOUND, 0, action ? &k_snd_decide : &k_snd_page);
}

static bool key_poll_result(Cpu *c) {
    char rid[96] = "", conf[128] = "";
    int serial = 0, kind = ceus_settings_key_last_result(rid, (int)sizeof rid, conf, (int)sizeof conf, &serial);
    if (serial == S.key_serial) return false;
    S.key_serial = serial;
    snprintf(S.key_msg_id, sizeof S.key_msg_id, "%s", rid);
    switch (kind) {
    case CEUS_KEY_CAP_SWAPPED:
        snprintf(S.key_msg, sizeof S.key_msg, TR("Swapped with %s.", "Trocado com %s."), conf);
        call_named(c, FN_SOUND, 0, &k_snd_page);
        break;
    case CEUS_KEY_CAP_SHARED:
        snprintf(S.key_msg, sizeof S.key_msg, TR("Also used by %s.", "Também usado por %s."), conf);
        call_named(c, FN_SOUND, 0, &k_snd_page);
        break;
    case CEUS_KEY_CAP_SET:
        S.key_msg[0] = 0;
        call_named(c, FN_SOUND, 0, &k_snd_page);
        break;
    case CEUS_KEY_CAP_RESERVED:
        snprintf(S.key_msg, sizeof S.key_msg, "%s", TR("Reserved key.", "Tecla reservada."));
        break;
    case CEUS_KEY_CAP_CANCELLED:
        snprintf(S.key_msg, sizeof S.key_msg, "%s", TR("Cancelled.", "Cancelado."));
        break;
    case CEUS_KEY_CAP_TIMEOUT:
        snprintf(S.key_msg, sizeof S.key_msg, "%s", TR("Timed out.", "Tempo esgotado."));
        break;
    default:
        S.key_msg[0] = 0;
        break;
    }
    S.changed = true;
    S.info_dirty = true;
    return true;
}

GAME_HOOK(options_pad, MAIN_BASE + FN_PAD) {
    uint64_t view = c->x[0], pad = c->x[1];
    if (mine(view) && ok(pad, PAD_SIZE) && LD64(view + VIEW_CALLBACK) && !LD8(view + VIEW_CLOSING)) {
        settings_picture_still(STILL_S);
        if (S.sliding) cursor_follow(c, view);
        bool capturing = ceus_settings_key_capture_active(NULL, 0, NULL);
        bool key_done = key_poll_result(c);
        uint64_t pressed = capturing ? 0 : LD64(pad + PAD_PRESSED);
        if (pressed & (PRESS_X | PRESS_ZR)) S.turn = 1;
        else if (pressed & PRESS_ZL) S.turn = -1;
        bool a = !S.turn && S.page && (pressed & PRESS_CONFIRM);
        // (now and then without a reason too: values also change elsewhere, and "Press again" runs out)
        bool look = S.changed || capturing || key_done || S.generation != ceus_settings_generation() || ++S.passes % POLL == 0;
        if ((S.turn || a || look) && (CALL(c, FN_NO_ANIMATION, view) & 1)) {
            if (a) confirm(c, view), look = true;
            if (look || S.turn) sync(c, view);
            int turn = S.turn;
            S.turn = 0;
            if (turn && S.on && S.npages > 1 && page_open(c, view, (S.page + turn + S.npages) % S.npages)) {
                CALL(c, FN_ANIMATE, view, turn > 0 ? SLIDE_FROM_RIGHT : SLIDE_FROM_LEFT);
                S.sliding = true;
                call_named(c, FN_SOUND, 0, &k_snd_tab);
            }
        }
    }
    __attribute__((musttail)) return options_pad_original(c);
}

GAME_HOOK(options_view_end, MAIN_BASE + FN_VIEW_END) {
    if (S.view && c->x[0] == S.view) {
        TRACE("closed\n");
        ceus_settings_key_capture_cancel();
        if (S.on) ceus_settings_flush();
        if (S.on && !S.menu) settings_picture_still(MENU_GONE_S);
        memset(&S, 0, sizeof S);
    }
    __attribute__((musttail)) return options_view_end_original(c);
}

// The still picture behind the pause menu is made once, when it opens: a change that would lose it waits until the menu
// is over (settings_picture_choose). Its last frames come after this function's last one. Other menus run here too, some
// perhaps for as long as the game does: only the one with our screen counts.
GAME_HOOK(options_menu, MAIN_BASE + FN_MENU) {
    uint64_t menu = c->x[0];
    options_menu_original(c);
    if (S.opened) g_menu = menu, S.opened = false, S.menu = true;
    if (!g_menu || menu != g_menu) return;
    bool over = c->x[0] & 1;
    settings_picture_still(over ? MENU_GONE_S : STILL_S);
    if (over) g_menu = 0;
}

static bool ready(void) {  // all or nothing: half of them would show rows nobody answers for
    const char *e = getenv("CEUS_OPTIONS_SCREEN");
    return !(e && !strcmp(e, "0")) && options_build_list_original && options_bind_row_original && options_draw_value_original &&
           options_event_original && options_info_text_original && options_set_text_original && options_pad_original &&
           options_key_guide_original && options_view_end_original;
}

RT_ON_RESET(options_reset) { ceus_settings_key_capture_cancel(); memset(&S, 0, sizeof S), g_menu = 0; }
