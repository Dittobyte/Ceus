---
title: Settings for mods
nav_order: 4
---

# Settings for mods

Ceus has one list of settings. It feeds the game's own settings screen, and Ceus's own options use it too. Your mod can add tabs and entries to the same list with a few C calls. Ceus draws them, handles the controller, keeps the values in range and saves them.

The calls are in [`runtime/settings_api.h`](../runtime/settings_api.h). They work from C and C++, and the Ceus program exports them.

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

`format` is a `printf` format with one of `%d`, `%f`, `%g` or `%e`. `min_text` is shown in place of the lowest value, for example `"Off"`.

## More options

- **Tabs.** Ceus has `video`, `graphics`, `audio`, `controls`, `game` and `cheats`. Any other name makes a new tab. Without `tab`, the entry goes to a tab named after its id up to the first dot.
- **Order.** Tabs and entries appear in the order you add them. A lower `order` comes first.
- **`flags`.** `CEUS_SETTING_RESTART` says the change takes effect at the next start. `CEUS_SETTING_CONFIRM` makes an action ask for a second press.
- **`enabled` and `visible`.** Functions that grey an entry out or hide it.
- **`user`.** A pointer of yours that every callback gets.
- **`get` and `set`.** For a value you keep yourself. Give both. Ceus then does not store or save it.
- **`choice_keys`.** If you translate the choices, give fixed names here. They are saved instead of the texts.
- **Changing the list.** `ceus_settings_set_choices` gives a choice a new list. `ceus_settings_remove` removes one entry. `ceus_settings_remove_all("mymod")` removes everything that starts with `mymod.`.

## Rules

- Start every id with your mod's name and a dot. Use letters, digits, `_`, `-` and `.`, up to 95 characters.
- Never change an id after a release. It is the name of the player's saved value.
- Keep descriptions under 120 characters. The game's info box is small.
- Check the result if you want to know what went wrong. Less than 0 is an error, and the log says which entry and why.
- You can add entries from any thread. Callbacks run on the thread that made the change, normally the game's. Keep them short.
- `on_change` is not called for the value loaded at the start. Read it once after adding, as the example does.
- Texts are copied, so you can free yours after the call. Use UTF-8.
- If you call `ceus_settings_get` many times per frame, keep the value in a variable and update it in `on_change`.

Values are saved in `mod-settings.ini`, next to `ceus.ini` in the Ceus data folder. Ceus writes the file in the background about half a second after the last change, and when it closes, so a held slider does not slow the game. You do not need to do anything for this. To have a change written sooner, call `ceus_settings_flush()`. Values of mods that are not active stay in the file.
