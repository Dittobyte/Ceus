---
title: Key binds for mods
parent: Mods
nav_order: 5
---

# Key binds for mods

A code mod can add its own inputs — for example a key that opens a map, toggles a free camera, or triggers a quick action. Players can rebind each input to any keyboard key, mouse button, or controller button right inside the game's settings screen.

The calls live in [`runtime/settings_api.h`](../../runtime/settings_api.h) and work from both C and C++.

## Complete example

This mod adds a **Toggle Map** key bind (default `M` on keyboard and `L3` on controller). While the key is held, `CEUS_KEY_CONSUME` hides that press from the game so one press does not do two things at once.

```c
#include <stdbool.h>
#include <stdio.h>
#include "settings_api.h"

static bool map_open = false;

static void on_map_key(const char *id, bool pressed, void *user) {
    (void)id;
    (void)user;
    if (pressed) {
        map_open = !map_open;
        printf("Map is now %s\n", map_open ? "open" : "closed");
    }
}

void mymod_init_keys(void) {
    if (ceus_settings_api_version() < 2) return;

    ceus_settings_add_tab("mymod", "My Mod");
    ceus_settings_add(&(CeusSetting){
        .size = sizeof(CeusSetting),
        .id = "mymod.toggle_map",
        .tab = "mymod",
        .label = "Toggle map",
        .description = "Opens or closes the mod map overlay.",
        .type = CEUS_SETTING_KEY,
        .flags = CEUS_KEY_CONSUME,
        .default_key = "M",
        .default_pad = "L3",
        .on_key = on_map_key,
    });
}

// You can also poll whether the input is currently held:
bool mymod_map_button_held(void) {
    return ceus_settings_key_held("mymod.toggle_map");
}
```

## Two ways to react

- **Poll held state:** call `ceus_settings_key_held("mymod.toggle_map")` (or `ceus_settings_get("mymod.toggle_map") != 0`).
- **Press and release callbacks:** set `on_key` on `CeusSetting`. Ceus calls `on_key(id, true, user)` on press and `on_key(id, false, user)` on release.

While the player is typing text (such as the name entry or on-screen keyboard) or picking a new key bind in the settings screen, mod key binds are automatically suppressed: `ceus_settings_key_held` returns `false`, active held keys receive a clean release callback, and new presses are ignored.

## Hiding inputs from the game

Pass `.flags = CEUS_KEY_CONSUME` if you do not want the game to see the key, mouse button, or controller button while your mod's bind is held. Leave the flag off when you want to observe a key without blocking the game.

## Key, mouse, and controller names

Bindings are saved by human-readable name in `mod-settings.ini`, matching Modtopia conventions:

- **Keyboard:** `"A"`–`"Z"`, `"0"`–`"9"`, `"Space"`, `"Tab"`, `"Backspace"`, `"Left Shift"`, `"Left Ctrl"`, `"Left Alt"`, `"F2"`–`"F10"`, `"Keypad 0"`–`"Keypad 9"`, arrow keys (`"Up"`, `"Down"`, `"Left"`, `"Right"`), etc.
- **Mouse:** `"MouseLeft"`, `"MouseRight"`, `"MouseMiddle"`, `"MouseX1"`, `"MouseX2"`.
- **Controller:** `"A"`, `"B"`, `"X"`, `"Y"`, `"L"`, `"R"`, `"ZL"`, `"ZR"`, `"L3"`, `"R3"`, `"Plus"`, `"Minus"`, `"D-pad Up"`, `"D-pad Down"`, `"D-pad Left"`, `"D-pad Right"`, `"Capture"`.
- **Unbound:** `NULL`, `""`, or `"None"`.

A single row holds both a keyboard/mouse binding and a controller button (shown as `"Space / R"` in the settings screen). When only a keyboard or mouse key is used (and `default_pad` is unset), `mod-settings.ini` writes the plain key name directly (for example `mymod.toggle_map = M`). When a controller button is also bound, it is saved as `mymod.toggle_map = M | L3`.

## Rebinding in game

1. Open the game's settings screen and switch to your mod's tab (or Ceus's **Controls** tab for the game's own buttons).
2. Select a key-bind row and press **A**. The row changes to **Press a key...**.
3. Press any keyboard key, mouse button, or controller button. Ceus intercepts the press before the game sees it, saves it, and updates the row.
4. Press **Esc** or wait **5 seconds** to cancel without changing the binding.

## Conflicts, reserved keys, and Restore Defaults

- **Ceus's own controls swap:** if two of Ceus's own controls are given the same key or controller button, Ceus swaps them cleanly and shows which button moved.
- **Mod collisions warn and share:** if a mod key collides with a game control or with another mod's key, Ceus warns which action already uses that input and allows both to share it. You can also check conflicts in code with `ceus_settings_key_conflict`.
- **Reserved keys:** `Enter` (`Return`, `Keypad Enter`), `Escape`, `F1`, `F11`, `F12`, and the controller `Guide` button cannot be bound (`ceus_settings_key_is_reserved` returns `true` and `ceus_settings_key_set` returns `CEUS_SETTINGS_ERR_RESERVED`).
- **Restore Defaults:** pressing **Y** on a settings page restores every key bind on that page to its default (`default_key` and `default_pad`), and menu navigation keeps fixed controls so the player can never get locked out.
