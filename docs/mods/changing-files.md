---
title: Changing the game's files
parent: Mods
nav_order: 3
---

# Changing the game's files

Two mods often want to change the same file. The Ceus Mod Loader compares each mod's version with the game's own and puts the changes
together, so both work. This page shows how to write a mod that gets along with others, and what happens when two mods want different
things.

There are three ways to change a file. The first one that fits is the best one:

| Way | Folder in your mod | Good for |
|---|---|---|
| A changes file | `changes/` | settings and texts: you write only what is different |
| A whole file | `assets/` or `romfs/` | your own pictures, models, sounds and screens |
| A patch | `patches/` | other files of the game, without putting a game file in your mod |

## Changes files

A changes file is a small text file in the TOML format. Its path is the path of the game's file with `.toml` behind it:

```
my_mod/
  mod.toml
  changes/
    bin/misc/app_config/pokemon_rare.bin.toml
    bin/message/English/common/option.dat.toml
```

Everything you don't write stays as it is, or as another mod has it. You need no tools, and nothing of the game is in your mod.

### Settings of the game

The game keeps thousands of numbers and switches in `bin/misc/app_config/*.bin`. Write the name of a setting and its new value.
This is a complete file, `changes/bin/misc/app_config/pokemon_rare.bin.toml`:

```toml
# more tries for a shiny Pokémon with the Shiny Charm
TryCount_Item = 5
TryCount_ResearchPerfect = 4
```

| Value | Write |
|---|---|
| a number | `12`, `0.25`, `-3` |
| a text | `"OUT_QUAD"` |
| a switch | `true` or `false` |
| a setting with several values | `[1, 2.5, 3]`. A shorter list changes only the first ones: `[1]` or `1` |

- A name the file doesn't have is left out, with a message that names the line.
- Each setting also has a lowest and a highest value. The game doesn't check them, so be careful with large steps.
- `app_config_list.bin` is only the list of these files. It takes no changes file.

### Texts

Texts are in `bin/message/<language>/`, in pairs: `option.dat` has the texts and `option.tbl` the names of the lines. The changes file is
for the `.dat`. This is a complete file, `changes/bin/message/English/common/option.dat.toml`:

```toml
msg_ui_option_01 = "How fast people talk"

msg_ui_option_01_info = """
The first line.
The second line."""

[new]
my_mod_hello = "Good morning, {{friend}!"
```

- Each language has its own folder. A language you leave out keeps the game's text.
- **New lines** go under `[new]`, with a name no other mod will use. A name outside of `[new]` that the game doesn't have is left out with a
  message, so a typo can't go unnoticed.
- **Codes.** Some texts hold codes for names, colours or pauses. Write them in braces as hexadecimal numbers, for example `{0114 0000}`: the code,
  then its values. Keep the codes of the game's text, otherwise a name may be missing on the screen.
- **A brace** itself is `{{`. A closing `}` needs nothing.
- **Any other character** can be written by its number: `{=E305}` is the character U+E305.

### Finding the names

Ceus can write down all names in a file, with the game's values. Set the environment variable `CEUS_MODS_SHOW` to the file's path in the game and start
the game once. Several paths have `|` between them. A path that ends with `/` means every file below it that takes changes files.

On Windows, in a Command Prompt in Ceus's folder:

```
set "CEUS_MODS_SHOW=bin/misc/app_config/|bin/message/English/common/option.dat"
Ceus.exe
```

On Linux:

```
CEUS_MODS_SHOW='bin/misc/app_config/|bin/message/English/common/option.dat' ./Ceus.AppImage
```

The result is in `mods/.loader/names/`, as changes files. Copy only the lines you want to change into your mod. These files hold the game's own values and
texts: don't share them.

### Files changes files don't work for

Other kinds of files have no names for their values yet. The loader says so in the log. Use a whole file or a patch.

The example [lucky-charm](../../modloader/examples/lucky-charm) is a complete mod with a changes file.

## Whole files

Put your file at its path in the game, in `assets/` (or `romfs/`). It takes the place of the game's file, or adds a new one. When only one mod
brings a file and nobody else changes it, the game gets exactly that file.

When several mods bring the same file, each one is compared with the game's own. What a mod left as the game has it is not a change.

| File | What is compared |
|---|---|
| settings, `bin/misc/app_config/*.bin` | each value. New settings are added |
| texts, `bin/message/<language>/**.dat` with `.tbl` | each line, by its name. New lines are added |
| screens, `.arc` | each file inside. A file inside that two mods changed is compared again |
| packs, `.gfpak` | each file inside, as it is packed |
| text files, like `.json`, `.lua` or `.txt` | each line, as long as the changes don't touch each other |
| everything else | the bytes, as long as the file keeps its size and the changes are in different places |

So a mod that changes one picture of a screen works together with a mod that moves its buttons.

### Files in packs

Most models and map files are inside `.gfpak` packs. **Don't bring the whole pack.** Put the single file at its own path in `assets/`, as if there
were no pack:

```
assets/bin/pokemon/pm0025/pm0025_00_00/mdl/my_file.bntx      good: one small file
assets/bin/archive/pokemon/pm0025_00_00.gfpak                works, but has everything in it
```

Whole packs are merged too. But many tools pack every file in them again, and then each one looks different from the game's although nothing in
it changed. The loader notices this, lets the other mods' changes to the pack go first and writes a message to the log.

## Conflicts

Two mods are in conflict when they set **the same thing to different values**: the same setting, the same line of text, the same file inside a
screen. Then the later mod in the player's order is used for that one thing. The rest of both mods still works.

- The same change in two mods is not a conflict.
- A value in a changes file counts as wanted even if it is the game's own. A whole file with the game's value has no opinion about it.
- Some files can't be taken apart: another size, or changes in the same place. Then the later mod's whole file is used, and the conflict is about
  "the whole file".

Players see each conflict in the log (`logs/Ceus.log`):

```
conflict in bin/misc/app_config/pokemon_rare.bin, TryCount_Item: Lucky Charm wins over Shiny Hunter
```

To let the other mod win, change the order of the mods.

A damaged file never stops the game. It is left out with a message that names the mod, and everything else goes on.

## Settings Ceus changes too

The draw distance setting of Ceus changes three values in `field_common_config.bin`: `kArea00NpcPokeLoadRadius`, `kArea00NpcLoadRadius` and
`kTreeVisibleDistance`. If your mod sets one of them with a changes file, your value is used and Ceus's setting has no effect on it. Tell your
players.

## Good habits

- Change only what your mod is about. A whole file made from an old version of the game takes back what the update changed.
- Make your files from version 1.1.1 of the game.
- Never put a file of the game in your mod, changed or not. Changes files and patches hold only your part.
