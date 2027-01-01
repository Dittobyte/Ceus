---
title: Mods
nav_order: 5
has_children: true
---

# Mods

Ceus has a mod loader, the **Ceus Mod Loader**. You put mods in a folder and play. It works on Windows and Linux.

## Install a mod

1. Open your Ceus data folder: the one with `ceus.ini` and `save` in it. If there is no `mods` folder yet, make one.
2. Put the mod in `mods`. Any of these works:
   - a folder with `mod.toml` in it, or a `.pkmod` or `.zip` file of one, as you downloaded it;
   - an older Switch / LayeredFS mod for this game (as a folder or a `.zip` archive): a `romfs/` folder (any capitalization, such as `RomFS/`), an `atmosphere/contents/<title-id>/romfs/` layout, or one inside an extra wrapper folder (up to three levels deep).
3. Start the game.

```
mods/
  lucky-charm/
    mod.toml
    changes/...
  better-screens.pkmod
  old-texture-mod/
    romfs/
      bin/...
```

To remove a mod, take it out of the folder. The game's own files are never changed.

## The Mods tab

In the game, open the settings and go to the **Mods** tab, the last one. Each mod has a switch there, and its own settings below it. Turning a mod on
or off counts from the next start. If something is wrong with a mod, select it to read why.

### Mods with programs in them

Some mods bring a program of their own. Such a mod can do everything you can do on your computer, so Ceus doesn't start it before you say so:

1. Start the game with the mod installed. The mod waits, all other mods work.
2. In the **Mods** tab, select **Allow the code of ...** and press A twice.
3. Close the game and start it again.

Only allow mods from people you trust. When the mod is updated, Ceus asks again. When the game stopped while such a mod was starting, the mod waits
at the next start too, so a broken mod can't lock you out.

## The order

Most mods work together, also when they change the same file: the loader puts their changes together
([what is put together](changing-files.md#whole-files)). The order only matters when two mods want different things in the same place. Then one of
them wins, and the log says which.

- **In Dittobyte Launcher**, the mod higher in the list wins.
- **In `mods/mods.toml`**, the later mod in `order` wins. The loader writes this file; you can edit it while the game is closed:

```toml
order = ["lucky_charm", "fs-old-texture-mod"]
disabled = ["better_screens"]
```

A mod without `mod.toml` has the name of its folder with `fs-` in front. Both Dittobyte Launcher and the in-game Mods tab update `mods/mods.toml` directly. If you upgraded from an older Ceus version, your previous mod order and disabled mods from `ceus.ini` are imported into `mods/mods.toml` automatically once. New mods go to the end.

## When something doesn't work

- **The log** has a line for every mod and every conflict: `logs/Ceus.log` in the data folder. The lines start with `[loader]`.
- **If the mod loader is missing or fails to start**, Ceus still starts without mods and says so clearly in `logs/Ceus.log`. Reinstall Ceus or update the mod loader in Dittobyte Launcher to restore mods.
- **"none of its files is one of the game's"**: the folders in the mod are one level too deep or not deep enough. `romfs` (or `assets`) must be directly
  in the mod's folder, and have `bin` in it.
- **To switch off one mod**, use the Mods tab, or put `_` before its folder's name.
- **To play without any mods**, start Ceus with the environment variable `CEUS_MODLOADER=0`.
- Mods for other versions of the game than 1.1.1 may not work.

## Make your own

- [Making a mod](making-a-mod.md): the folder, `mod.toml` and settings
- [Changing the game's files](changing-files.md): values, texts, pictures, and how mods share a file
- [Code mods](code-mods.md): programs that run with the game
- [Key binds for mods](key-binds.md): custom keyboard, mouse, and controller keys in the settings screen

## The loader's version

The mod loader has its own version, separate from Ceus, because it can be updated alone. Ceus brings one in its `modloader` folder. A newer one can be put
in `modloader` in the data folder: `ceus-modloader.dll` (Linux: `libceus-modloader.so`) and `VERSION`. Ceus uses the newer one of the two, and
its own if the other one doesn't work.

The loader is built on [Modtopia](https://github.com/Dittobyte/modtopia)'s core.
