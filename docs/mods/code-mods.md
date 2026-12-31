---
title: Code mods
parent: Mods
nav_order: 4
---

# Code mods

A code mod is a small program that runs with the game: it can change what the game's functions do, read and write the game's memory, and react to events.
You need a C compiler, such as clang. C++, Rust and Zig work too. Many mods need no code at all: look at
[Changing the game's files](changing-files.md) first.

Ceus uses the interface of [Modtopia](https://github.com/Dittobyte/modtopia). Everything a mod can call is in one header,
[`modtopia.h`](../../modloader/core/include/modtopia/modtopia.h).

## A complete example

This mod mutes the sounds of the menus. It has one hook and one setting. Take it from the repository, [quiet-menus](../../modloader/examples/quiet-menus):
the place of the hook (`target` and `word`) is only made up on this page.

`mod.toml`:

```toml
id = "quiet_menus"
name = "Quiet Menus"
version = "1.0.0"
authors = ["The Ceus contributors"]
description = "An example of a code mod: the menus make no sounds."
license = "MIT"
game = ["1.1.1"]
affects = "audio"

[[settings]]
key = "quiet"
type = "bool"
default = true
label = "Mute menu sounds"
description = "Buttons, cursors and tabs make no sound."

[[hooks."1.1.1"]]
name = "menu_sound"
target = "main+0x1234560"   # not the real place
word = 0xd10083ff
kind = "take_over"
```

`src/mod.c`:

```c
#include <modtopia/modtopia.h>

MT_DECLARE_MOD()

static const MtHost *H;

/* Runs in place of the game's function. MT_CONTINUE: the game's function runs after all */
static int menu_sound(MtHookCtx *ctx, void *user) {
    MtMod *mod = user;
    if (!H->config_bool(mod, "quiet")) return MT_CONTINUE;
    H->reg_set(ctx, 0, 0);   /* the result: nothing was played */
    return MT_HANDLED;
}

MT_EXPORT int mod_init(const MtHost *host, MtMod *mod) {
    H = host;
    return host->hook(mod, "menu_sound", menu_sound, mod);
}
```

Build it in the mod's folder. `<Ceus>` is a copy of the Ceus repository:

```
mkdir -p bin/windows-x64 bin/linux-x64
clang -O2 -shared -I<Ceus>/modloader/core/include -o bin/windows-x64/mod.dll src/mod.c          (on Windows)
clang -O2 -shared -fPIC -I<Ceus>/modloader/core/include -o bin/linux-x64/mod.so src/mod.c       (on Linux)
```

Then:

1. Put the folder in `mods` and start the game.
2. In the settings screen, open the **Mods** tab, select **Allow the code of Quiet Menus** and press A twice.
3. Close the game and start it again. The log, `logs/Ceus.log`, says `[loader] quiet_menus 1.0.0 started`.

Ceus asks again after every build, because the program is a new one.

## Hooks

A hook is a stop at one of the game's functions. It is declared in `mod.toml`, for each version of the game:

| Field | |
|---|---|
| `name` | your name for it. The code asks for the hook by this name |
| `target` | `"main+0x..."`: where the function starts in the game's main program |
| `word` | the first instruction there, as a number. The hook is refused if the game has another one |
| `kind` | see below |

| Kind | What your function can do |
|---|---|
| `observe` | look at the registers. The game goes on as if nothing happened |
| `take_over` | change registers and memory, then let the game's function run (`MT_CONTINUE`) or skip it (`MT_HANDLED`) |
| `replace` | do the function's work, and call the game's own with `call_original` when you want it |

**Only the start of a function can be hooked.** An address inside a function is refused, and the mod is off with the reason in the Mods tab and the log.
Ceus runs the game as a program that was translated in advance, so there is no place to stop at in the middle.

When a hook starts, the function's arguments are in the registers `x0` to `x7` (decimal numbers in `v0` to `v7`). The result goes in `x0` or `v0`:

```c
static int before_damage(MtHookCtx *ctx, void *user) {
    uint64_t amount = H->reg_get(ctx, 0);
    H->reg_set(ctx, 0, amount / 2);
    return MT_CONTINUE;
}
```

Several mods can hook the same function. They run in the order they load. The first one that returns `MT_HANDLED` ends it, and the others don't run.

Finding functions means reading the game's code with a disassembler, from your own copy of the game. Share only addresses, never the code.

## Memory and calls

```c
uint64_t at = H->module_base("main") + 0x1000;
uint32_t v;
if (H->mem_read(at, &v, sizeof v) == MT_OK) { /* ... */ }
```

- `mem_read` and `mem_write` return `MT_ERR_FAULT` for an address that isn't there, so a wrong address doesn't end the game.
- `call_guest` calls a function of the game. It works in hooks and in events, not in a thread of your own. Use `defer` to get there.
- `guest_alloc` gives your mod memory the game's functions can use. There is up to 1 MB for a mod and no way to give it back: ask once and keep it.

## Events

```c
static int each_frame(MtMod *mod, const MtEvent *ev, void *user) { return MT_EVENT_CONTINUE; }

H->subscribe(mod, "FrameStart", MT_PRIORITY_NORMAL, each_frame, NULL);
```

- `FrameStart`: every picture of the game
- `SaveWritten`: the game has saved
- Your own, named `"<your mod's id>:<name>"`, with `post`

## What Ceus has and doesn't have

| Works | Not yet |
|---|---|
| hooks at function starts, registers, `call_original`, `call_guest` | hooks inside functions |
| `mem_read`, `mem_write`, `module_base`, `guest_alloc` | names for the game's functions: `resolve` only knows `"main+0x..."` |
| `FrameStart`, `SaveWritten`, own events, `defer` | `SaveLoaded`, `AreaEntered`, `PointerClick`, Link Play events |
| settings, `on_config_changed`, `config_set` | `notify`, `screenshot`, drawing, questions to the player |
| `save_dir`, `data_dir`, `mod_dir`, `key_down`, `log`, `time_ns` | the controller (`pad_...`), the pointer, sound, network |
| `provide` and `find`, for mods that work together | |

A call Ceus doesn't have returns `MT_ERR_VERSION`. Check the result and go on without it: a later Ceus may have it.

## Good to know

- **Threads.** The game has many. A hook may run on several at once. Keep it short, and use atomic variables for what you count.
- **Starting again.** When the game restarts itself without closing Ceus, your program stays loaded and `mod_init` doesn't run again.
  Memory from `guest_alloc` keeps its address and contents; the game's own memory does not, so don't keep addresses from the game for long: read them again where you need them.
- **A crash at the start.** If the game stops while your `mod_init` runs, the mod is held at the next start until the player allows it again.
- **Settings.** A change in the Mods tab reaches `config_bool` and the others at once. `on_config_changed` tells you if you need to know.
- **Two systems.** Build for Windows and Linux. On a system you have no library for, the mod is off, with a message.
- **Ceus's own hooks.** Ceus hooks a few functions of the settings screen itself. Its hooks run before yours.
