// The settings API: one list of tabs and entries behind the game's own settings screen, for Ceus itself
// (runtime/ceus_settings_rows.c) and for mods. Plain C, usable from C and C++, exported by the Ceus executable.
// Guide with a full example: docs/settings-api.md.
//
// Results: 0 or more is fine, less than 0 is an error (also written to the log with the id).
#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CEUS_SETTINGS_API_VERSION 2
int ceus_settings_api_version(void);  // the version the running Ceus has

enum {
    CEUS_SETTINGS_OK = 0,
    CEUS_SETTINGS_UNCHANGED = 1,      // nothing to do: it had that value already
    CEUS_SETTINGS_PRESS_AGAIN = 2,    // a CEUS_SETTING_CONFIRM button: the second press runs it
    CEUS_SETTINGS_CONFLICT = 3,       // KEY: applied, and another entry swapped or shares the input
    CEUS_SETTINGS_ERR_ARGUMENT = -1,  // a missing or impossible field (no choices, min over max, a bad format...)
    CEUS_SETTINGS_ERR_ID = -2,        // an id is 1 to 95 of: letters, digits, _ - .
    CEUS_SETTINGS_ERR_EXISTS = -3,    // that id is taken
    CEUS_SETTINGS_ERR_UNKNOWN = -4,   // no such entry or tab
    CEUS_SETTINGS_ERR_DISABLED = -5,  // greyed out now
    CEUS_SETTINGS_ERR_MEMORY = -6,
    CEUS_SETTINGS_ERR_RESERVED = -7,  // KEY: reserved input (Enter, Escape, F1, F11, F12, Guide)
};

// ------------------------------------------------------------------ adding settings (any thread)
enum {
    CEUS_SETTING_TOGGLE = 1,  // value 0 or 1
    CEUS_SETTING_CHOICE = 2,  // value: the choice's index, from 0
    CEUS_SETTING_SLIDER = 3,  // value: a number from min to max
    CEUS_SETTING_ACTION = 4,  // a button, no value: on_change runs with 1 when it is pressed
    CEUS_SETTING_KEY    = 5,  // a keyboard/mouse key and/or controller button binding
};
enum {
    CEUS_SETTING_RESTART = 1,  // a change takes effect at the next start (the screen says so)
    CEUS_SETTING_CONFIRM = 2,  // actions: must be pressed twice
    CEUS_KEY_CONSUME     = 4,  // KEY: hide/suppress the bound input from the game while held
    CEUS_KEY_CORE        = 8,  // KEY: Ceus's own control (swaps cleanly on collision with another CEUS_KEY_CORE)
    CEUS_KEY_NO_PAD      = 16, // KEY: keyboard/mouse only (controller buttons are ignored)
};

// Leave out what you don't need (0 / NULL). Everything is copied: nothing here has to stay in memory after the call.
typedef struct CeusSetting {
    uint32_t size;            // sizeof(CeusSetting)
    const char *id;           // "mymod.grass": unique, starts with your mod's name, never changes (it names the saved value)
    const char *tab;          // "video", "graphics", "audio", "controls", "game", "cheats" or your own.
                              // An unknown tab is made, titled after its id. NULL: a tab named after the id up to its first dot
    const char *label;        // the row's name
    const char *description;  // the info box: two lines of 48 characters (docs/settings-api.md)
    int type;                 // CEUS_SETTING_TOGGLE, ...
    unsigned flags;           // CEUS_SETTING_RESTART, ...
    int order;                // lower comes first; the same order: as added

    const char *const *choices;      // CHOICE: the texts, choice_count of them
    const char *const *choice_keys;  // CHOICE: what is saved in place of the texts (only if you translate them)
    int choice_count;

    double min, max, step;    // SLIDER; step 0: a fitting one is picked
    const char *format;       // SLIDER: printf format for the value, one of %d %f %g %e ("%d%%", "%.1f m"); NULL: "%g"
    const char *min_text;     // SLIDER: shown in place of the lowest value ("Off")

    double default_value;

    // Values kept elsewhere: give both, and Ceus neither keeps nor saves the value. NULL: Ceus does.
    double (*get)(void *user);
    void (*set)(double value, void *user);

    void (*on_change)(const char *id, double value, void *user);  // after a change; not called for the value loaded at the start
    bool (*enabled)(void *user);  // false: greyed out
    bool (*visible)(void *user);  // false: left out
    void *user;                   // handed to every callback

    // V2 (CEUS_SETTING_KEY): appended after `user` so V1 callers (smaller `size`) remain ABI compatible.
    const char *default_key;      // KEY: default keyboard/mouse name ("Space", "M", "MouseLeft", "None"/NULL)
    const char *default_pad;      // KEY: default controller button name ("R", "L3", "ZL", "None"/NULL)
    void (*on_key)(const char *id, bool pressed, void *user);  // KEY: press/release edge callback (not called while suppressed)
    // KEY values kept elsewhere (e.g. Ceus's own controls in ceus.ini): give both, and Ceus does not save to mod-settings.ini.
    void (*get_key)(char *key_out, int key_cap, char *pad_out, int pad_cap, void *user);
    void (*set_key)(const char *key, const char *pad, void *user);
} CeusSetting;

int ceus_settings_add(const CeusSetting *setting);
int ceus_settings_add_tab(const char *id, const char *title);
int ceus_settings_tab_order(const char *tab, int order);  // lower comes first (Ceus's own tabs: below 0; the rest: 0)

double ceus_settings_get(const char *id);  // 0 for an unknown id and for actions
int ceus_settings_set(const char *id, double value);  // clamped, on_change called, saved soon after
int ceus_settings_set_choices(const char *id, const char *const *choices, const char *const *choice_keys, int count);

// Callbacks may still be running on the game's thread: remove from there before unloading their code.
// Saved values stay in the file for the next time.
int ceus_settings_remove(const char *id);
int ceus_settings_remove_all(const char *prefix);  // "mymod": the entry and tab "mymod", and every "mymod.<...>"

// ------------------------------------------------------------------ the read side, for the settings screen
// Everything is copied out, so nothing dangles when a mod changes the list. Callbacks run on the calling thread, which
// must be the game's. enabled / visible may depend on other entries: read the infos again after a change.
typedef struct CeusSettingTabInfo {
    char id[96], title[128];
    int entry_count;
} CeusSettingTabInfo;

typedef struct CeusSettingInfo {
    char id[96], label[128], description[512];
    char value_text[128];     // as shown, UTF-8 ("On", "High", "60°"; "" for an action)
    int type;
    unsigned flags;
    int choice_count;
    double value, default_value, min, max, step;
    bool enabled, visible;
    bool restart_pending;     // CEUS_SETTING_RESTART and changed since it was added
} CeusSettingInfo;

uint32_t ceus_settings_generation(void);  // changes whenever tabs or entries are added, removed or reordered
int ceus_settings_tab_count(void);
bool ceus_settings_tab_info(int tab, CeusSettingTabInfo *out);
int ceus_settings_entry_count(const char *tab);
bool ceus_settings_entry_info(const char *tab, int index, CeusSettingInfo *out);
bool ceus_settings_info(const char *id, CeusSettingInfo *out);
bool ceus_settings_choice_text(const char *id, int choice, char *out, int size);

// The player's input. dir: -1 left, 1 right. wrap: past the last choice back to the first (sliders always stop)
int ceus_settings_step(const char *id, int dir, bool wrap);
int ceus_settings_activate(const char *id);  // the confirm button: flips a toggle, next choice, runs an action
int ceus_settings_reset(const char *id);     // back to the default

// ------------------------------------------------------------------ key bindings (CEUS_SETTING_KEY)
#define CEUS_KEY_CAPTURE_MS 5000

enum {
    CEUS_KEY_CAP_NONE = 0,
    CEUS_KEY_CAP_SET = 1,       // bound cleanly
    CEUS_KEY_CAP_SWAPPED = 2,   // Ceus core control collided with another core control and swapped
    CEUS_KEY_CAP_SHARED = 3,    // mod+game or mod+mod collision: bound with warning, sharing the input
    CEUS_KEY_CAP_CANCELLED = 4, // cancelled with Escape
    CEUS_KEY_CAP_TIMEOUT = 5,   // timed out after 5 seconds
    CEUS_KEY_CAP_RESERVED = 6,  // reserved key/button pressed and rejected
};

typedef struct CeusSettingKeyConflict {
    char id[96];          // conflicting entry's id
    char label[128];      // conflicting entry's label
    bool is_core;         // true if Ceus's own control (CEUS_KEY_CORE)
    bool is_pad;          // true if conflict is on the controller button, false if keyboard/mouse
} CeusSettingKeyConflict;

// Query whether a keybind is currently held (false while suppressed by OSK / text input / active capture).
bool ceus_settings_key_held(const char *id);
// Read the current human-readable key/mouse and controller button names (empty string = unbound).
bool ceus_settings_key_get(const char *id, char *key_out, int key_cap, char *pad_out, int pad_cap);
// Change a keybind programmatically. Pass NULL for key or pad to leave that device unchanged; "" or "None" unbinds it.
// Returns CEUS_SETTINGS_OK, CEUS_SETTINGS_UNCHANGED, CEUS_SETTINGS_CONFLICT, or a negative error code.
int ceus_settings_key_set(const char *id, const char *key, const char *pad);
// True for reserved inputs (Enter/Return, Keypad Enter, Escape, F1, F11, F12, Guide) that cannot be bound.
bool ceus_settings_key_is_reserved(const char *name);
// Find another CEUS_SETTING_KEY entry currently bound to `input_name` (`is_pad` = false for keyboard/mouse, true for pad).
bool ceus_settings_key_conflict(const char *exclude_id, const char *input_name, bool is_pad,
                                CeusSettingKeyConflict *out);

// In-game "Press a key..." capture (options_screen.c, input.c, and tests).
int ceus_settings_key_capture_begin(const char *id);
void ceus_settings_key_capture_cancel(void);
bool ceus_settings_key_capture_active(char *id_out, int id_cap, int *ms_left);
// Feed a host input transition (keyboard key, mouse button, or controller button).
// Returns true when the input is consumed (active capture, release of a just-captured input, or CEUS_KEY_CONSUME).
bool ceus_settings_key_input(const char *input_name, bool is_pad, bool down);
// True while the host input is hidden from the game by an active CEUS_KEY_CONSUME binding or capture isolation.
bool ceus_settings_key_is_consumed(const char *input_name, bool is_pad);
// Suppress mod keybinds while the player is typing text (OSK / name entry / menu text field).
void ceus_settings_key_set_suppressed(bool suppressed);
bool ceus_settings_key_suppressed(void);
// Last capture/conflict outcome for UI feedback (*serial increments on each outcome).
int ceus_settings_key_last_result(char *id_out, int id_cap, char *conflict_label, int conflict_cap, int *serial);

// Canonical name conversions (portable across standalone tests without SDL3 linked).
const char *ceus_settings_key_from_scancode(int scancode);
int ceus_settings_key_to_scancode(const char *name);
const char *ceus_settings_key_from_mouse(int mouse_button);  // MOUSEB_LEFT..MOUSEB_X2 -> "MouseLeft".."MouseX2"
int ceus_settings_key_to_mouse(const char *name);             // "MouseLeft".."MouseX2" -> MOUSEB_LEFT..MOUSEB_X2 (-1 if not mouse)
const char *ceus_settings_key_from_pad(int pad_button);       // PADB 0..27 -> "B", "A", ..., "ZL", "ZR"
int ceus_settings_key_to_pad(const char *name);               // "R", "rshoulder", "L3", ... -> PADB 0..27 (-1 if unknown)

// Changes are saved in the background, about half a second after the last one, and when Ceus closes. This asks for the
// pending save now, without waiting for it (the settings screen calls it when it closes).
void ceus_settings_flush(void);

// Ceus's own entries (runtime/ceus_settings_rows.c): once at boot, after settings_load
void ceus_settings_rows_init(void);

#ifdef __cplusplus
}
#endif
