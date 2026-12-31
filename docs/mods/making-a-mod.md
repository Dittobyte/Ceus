---
title: Making a mod
parent: Mods
nav_order: 2
---

# Making a mod

A mod is a folder with a file `mod.toml` and the things it changes. You need a text editor, nothing else. This page makes a small, complete mod.

## Your first mod

In your Ceus data folder, make these two files:

```
mods/
  my_first_mod/
    mod.toml
    changes/
      bin/message/English/common/report.dat.toml
```

`mod.toml` says what the mod is:

```toml
id = "my_first_mod"
name = "My First Mod"
version = "1.0.0"
authors = ["Your name"]
description = "Another text on the button that saves."
license = "MIT"
game = ["1.1.1"]
affects = "ui"
```

`report.dat.toml` has the new text. It has the path of the game's file, with `.toml` behind it:

```toml
msg_ui_report_select_02 = "Keep this adventure"
```

Start the game, open the menu and go to the Save page. (Is your game not in English? Use your language's folder in place of `English`.)

The log, `logs/Ceus.log`, shows what the loader did (two files, because a text file goes together with the list of its names):

```
[loader] My First Mod: 2 of the game's files, 0 inside packs, 0 new
```

How to find the names in the game's files, and all the other ways to change them: [Changing the game's files](changing-files.md).

## The folder

| In the mod's folder | What it is |
|---|---|
| `mod.toml` | the mod's description. Without it, only `romfs/` and `changes/` are used |
| `changes/` | single values and texts by name ([more](changing-files.md#changes-files)) |
| `assets/` or `romfs/` | your own files, at the path they have in the game |
| `patches/` | the differences to a file of the game |
| `bin/windows-x64/mod.dll`, `bin/linux-x64/mod.so` | a program ([Code mods](code-mods.md)) |

## mod.toml

| Field | |
|---|---|
| `id` | needed. 2 to 64 small letters, digits, `_` and `-`, starting with a letter. Never change it once others use your mod |
| `version` | needed, three numbers: `1.0.0` |
| `name`, `authors`, `description`, `license`, `homepage` | what players see |
| `game` | the versions of the game it works with. For Ceus: `["1.1.1"]` |
| `loader` | the versions of Modtopia it works with, for example `">=0.10"`. This is not the version of the Ceus Mod Loader. Leave it out if you don't need it |
| `platforms` | `["windows-x64", "linux-x64"]`. Leave it out for all |
| `affects` | what it changes: `"gameplay"`, `"visual"`, `"texture"`, `"ui"`, `"audio"`... |
| `enabled` | `false`: off until the player switches it on |
| `conflicts` | ids of mods it can't be on together with |

A mod that needs another one, or has to load after it:

```toml
[[dependencies]]
id = "some_library"
version = "^1.2"      # 1.2 or newer, but not 2.0
required = true       # false: it also works without it
order = "after"       # load after it. Or "before"
```

The mod that loads later wins where both change the same thing.

## Settings

A mod can have settings. They show up in the **Mods** tab of the game's settings screen, below the mod's switch:

```toml
[[settings]]
key = "speed"
type = "number"
min = 0.5
max = 3.0
step = 0.1
default = 1.5
label = "Run speed"
description = "How fast you run."

[[settings]]
key = "style"
type = "choice"
choices = ["Calm", "Lively"]
default = "Calm"
label = "Style"
restart = true
```

- Types: `bool` (on or off), `number`, `choice`, `text`, `key`, and `action` (a button).
- `restart = true`: a change counts from the next start.
- The player's values are in `config/<id>.toml` in the data folder. `text` and `key` settings can only be changed there; the settings screen
  doesn't show them.
- Only code can read settings. A mod with only files has no use for them.
- The description has room for two short lines.

If your mod is a program, you don't need the [settings API](../settings-api.md) for this. It is there for other needs.

## Try it and share it

- Restart the game after every change to the mod.
- Test it together with other mods. The log names every conflict.
- To share it, make a `.zip` of the folder and name it `my_first_mod-1.0.0.pkmod`. A plain `.zip` works too.
- **Only share what is yours.** Never put a file of the game in a mod, changed or not. Use changes files and patches for the game's own files.

Two complete examples are in the Ceus repository: [lucky-charm](../../modloader/examples/lucky-charm) (only files) and
[quiet-menus](../../modloader/examples/quiet-menus) (code).

## For testing

| Environment variable | |
|---|---|
| `CEUS_MODS_DIR=<folder>` | another `mods` folder. Its settings are in `config` beside that folder |
| `CEUS_MODS_SHOW=<path>` | writes the names and values of one of the game's files ([more](changing-files.md#finding-the-names)) |
| `CEUS_MODLOADER=0` | no mod loader |
| `CEUS_MODLOADER=<file>` | this mod loader library and no other |
