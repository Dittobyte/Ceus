---
title: Settings for mods
nav_order: 4
---

# Settings for mods

Ceus has one list of settings. It feeds the game's own settings screen, and Ceus's own options use it too. Your mod can add tabs and entries to the same list with a few C calls. Ceus draws them, handles the controller, keeps the values in range and saves them.

The calls are in [`runtime/settings_api.h`](../runtime/settings_api.h). They work from C and C++, and the Ceus program exports them.

The Remaster tab includes [painted water](remaster/water.md),
[painted grass](remaster/grass.md#player-controls),
[painted trees](remaster/trees.md),
[ambient particles](remaster/particles.md) and
[stone and path textures](remaster/ground.md) (`ceus.remaster_ground`).
Sub-rows are greyed out while `ceus.remaster` (or their parent switch) is off.

## Example

A graphics choice, a slider and a toggle:

```c
#include <stdio.h>
#include "settings_api.h"

static int grass = 1;

static void grass_changed(const char *id, double value, void *user) {
    grass = (int)value;  // 0 Low, 1 Medium, 2 High
    printf("grass is now %d\n", grass);
}

void mymod_settings(void) {
    // In Ceus's own Graphics tab
    ceus_settings_add(&(CeusSetting){
        .size = sizeof(CeusSetting),
        .id = "mymod.grass", .tab = "graphics",
        .label = "Grass detail", .description = "How much grass is drawn.",
        .type = CEUS_SETTING_CHOICE,
        .choices = (const char *const[]){"Low", "Medium", "High"}, .choice_count = 3,
        .default_value = 1,
        .on_change = grass_changed});
    grass = (int)ceus_settings_get("mymod.grass");  // the player's saved choice, or the default

    // In a tab of your own
    ceus_settings_add_tab("mymod", "My Mod");
    ceus_settings_add(&(CeusSetting){
        .size = sizeof(CeusSetting),
        .id = "mymod.speed", .tab = "mymod",
        .label = "Run speed", .description = "How fast you run.",
        .type = CEUS_SETTING_SLIDER,
        .min = 50, .max = 200, .step = 10, .format = "%d%%",
        .default_value = 100});
    ceus_settings_add(&(CeusSetting){
        .size = sizeof(CeusSetting),
        .id = "mymod.fog", .tab = "mymod",
        .label = "Morning fog", .description = "Fog in the fields until noon.",
        .type = CEUS_SETTING_TOGGLE,
        .default_value = 1});
}
```

Read a value whenever you need it:

```c
double speed = ceus_settings_get("mymod.speed");
```

In C++, fill in a variable instead: `CeusSetting s{}; s.size = sizeof s; s.id = "mymod.fog"; ... ceus_settings_add(&s);`

## Types

| Type | Value | Fields | Saved as |
|---|---|---|---|
| `CEUS_SETTING_TOGGLE` | 0 or 1 | | `on` / `off` |
| `CEUS_SETTING_CHOICE` | the choice's number, from 0 | `choices`, `choice_count` | the choice's text |
| `CEUS_SETTING_SLIDER` | a number | `min`, `max`, optional `step`, `format`, `min_text` | the number |
| `CEUS_SETTING_ACTION` | none | `on_change` runs when it is pressed | nothing |
| `CEUS_SETTING_KEY` | 0 or 1 (held) | `default_key`, `default_pad`, optional `on_key` | key name (e.g. `M` or `Space \| R`) |

`format` is a `printf` format with one of `%d`, `%f`, `%g` or `%e`. `min_text` is shown in place of the lowest value, for example `"Off"`.

For a full example of `CEUS_SETTING_KEY` — including `CEUS_KEY_CONSUME`, press/release callbacks, conflict detection, and reserved keys — see [Key binds for mods](mods/key-binds.md).

## More options

- **Tabs.** Ceus has `video`, `graphics`, `remaster`, `audio`, `controls`, `game`, `cheats` and `troubleshooting`. Any other name makes a new tab. Without `tab`, the entry goes to a tab named after its id up to the first dot.
- **Order.** Tabs and entries appear in the order you add them. A lower `order` comes first.
- **`flags`.** `CEUS_SETTING_RESTART` shows `(restart)` after the row's name in the list automatically, and appends `"Restart the game to use this."` to its info box once its value differs from the value at startup. `CEUS_SETTING_CONFIRM` makes an action ask for a second press. `CEUS_KEY_CONSUME` hides a `CEUS_SETTING_KEY` input from the game while it is held. `CEUS_KEY_NO_PAD` makes a key row keyboard/mouse only.
- **Key bindings.** Query held state with `ceus_settings_key_held`, inspect or update bindings with `ceus_settings_key_get` / `ceus_settings_key_set`, check collisions with `ceus_settings_key_conflict`, and check reserved inputs (`Enter`, `Escape`, `F1`, `F11`, `F12`, `Guide`) with `ceus_settings_key_is_reserved`. See [Key binds for mods](mods/key-binds.md).
- **`enabled` and `visible`.** Functions that grey an entry out or hide it.
- **`user`.** A pointer of yours that every callback gets.
- **`get` and `set`.** For a value you keep yourself. Give both. Ceus then does not store or save it.
- **`choice_keys`.** If you translate the choices, give fixed names here. They are saved instead of the texts.
- **Changing the list.** `ceus_settings_set_choices` gives a choice a new list. `ceus_settings_remove` removes one entry. `ceus_settings_remove_all("mymod")` removes everything that starts with `mymod.`.

## In the game's settings screen

The player opens the settings in the pause menu. The game's own settings are the first page, and every tab with a visible entry is one more page. X or ZR goes to the next page, ZL to the one before.

The names of the pages are in a row at the top, with the current one highlighted.

- About 13 Latin letters fit in a name, or 7 Chinese, Japanese or Korean characters. Longer names are cut and end in "…", so give your tab a short title.
- The row shows six names. With more pages it moves along with the player, and `<` and `>` in the outer names show that there are more. Those two names have room for two letters less.
- Ceus itself has eight tabs, so a tab of yours usually is the tenth page. If you have only a few entries, one of Ceus's tabs may be a better place.

"Restore Defaults" (Y) puts every entry of the page back to its `default_value`.

For testing:

- `CEUS_OPTIONS_LOG=1` writes pages, rows and changes to the log.
- `CEUS_OPTIONS_SCREEN=0` leaves the game's screen as it is, without any of our pages.
- `CEUS_OPTIONS_TABS=<y>` sets the vertical position of the tab name row (default `434`; `0` is the middle, `540` is the top).
- `CEUS_SETTINGS=<path>` and `CEUS_MOD_SETTINGS=<path>` point Ceus at alternate `ceus.ini` and `mod-settings.ini` files so test runs never touch the player's settings.
- `CEUS_VIDEO_PROFILE=light|medium|high|ultra` and `CEUS_INTEGRATED=0|1` override auto-detected hardware profiles for testing default video recommendations.

## Rules

- Start every id with your mod's name and a dot. Use letters, digits, `_`, `-` and `.`, up to 95 characters.
- Never change an id after a release. It is the name of the player's saved value.
- Keep descriptions under about 96 characters: the game's info box has two lines of 48. Ceus adds `"Restart the game to use this."` (29 characters) once a `CEUS_SETTING_RESTART` entry changes, and `"Not available right now."` (24) while an entry is greyed out, so keep those descriptions under about 65. What does not fit is cut and ends in "…".
- Labels keep 41 characters, but only about 22 are visible. Put the important word first.
- Check the result if you want to know what went wrong. Less than 0 is an error, and the log says which entry and why.
- You can add entries from any thread. Callbacks run on the thread that made the change, normally the game's. Keep them short.
- `on_change` is not called for the value loaded at the start. Read it once after adding, as the example does.
- Texts are copied, so you can free yours after the call. Use UTF-8.
- If you call `ceus_settings_get` many times per frame, keep the value in a variable and update it in `on_change`.

Values are saved in `mod-settings.ini`, next to `ceus.ini` in the Ceus data folder. Ceus writes the file in the background about half a second after the last change, and when it closes, so a held slider does not slow the game. You do not need to do anything for this. To have a change written sooner, call `ceus_settings_flush()`. Values of mods that are not active stay in the file.
