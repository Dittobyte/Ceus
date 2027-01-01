# Changelog

## [v0.31.1](https://github.com/Dittobyte/Ceus/releases/tag/v0.31.1)

- **Faster rendering and less shader stutter:** adds Vulkan graphics pipeline library (GPL) fast-linking with background optimization, GPU compute ASTC texture decoding, and lower per-draw descriptor and command recording overhead.
- **Smoother 45 and 60 FPS frame pacing & world HUD icons:** cuts render-thread stalls and skips redundant far shadow-cascade work on interpolated frames, re-projects mission waypoints, requests, map pins, Investigate/Talk prompts, enemy plates, NPC popups, and battle target plates smoothly at 45 and 60 FPS instead of jittering at 30 Hz when moving the camera, and improves thread wakeups and sleep timing on Windows.
- **Pre-HUD SMAA & cleaner cutscenes:** SMAA now runs on the 3D scene before HUD and text are drawn so character models and cutscenes are anti-aliased while field and menu text stays sharp, alongside fixes for Vulkan depth-feedback snapshot reuse and FSR 2/3 cutscene flicker.
- **Cleaner audio startup and low-VRAM support:** adds a short silence preroll before playback starts so audio streams open without pops, clicks, or early underruns, and automatically turns on Vulkan texture budgeting on 4 GB discrete GPUs.
- **More reliable game import, display recovery, and diagnostics:** `ceusimport` skips unrelated or damaged packages and checks `.ncz` headers before expanding them, caps repeated swapchain recovery loops on drivers with broken present-wait behavior, verifies game patch sites before building, and explains incomplete RomFS dumps clearly.

### Graphics and HUD

- **Pre-HUD SMAA:** SMAA now runs on the 3D scene before HUD and text are drawn, so character models and cutscenes are anti-aliased while field and menu text stays sharp (`CEUS_SMAA_PRE_HUD=0` restores legacy post-HUD SMAA).
- **Smooth mission waypoints & world HUD icons in 45/60 FPS:** Mission waypoints, requests, map pins, Investigate/Talk prompts, enemy plates, NPC popups, and battle target plates now re-project smoothly at 45 and 60 FPS instead of jittering at 30 Hz when moving the camera (`CEUS_SMOOTH60_HUD=0` disables).
- **Feedback snapshot & cutscene flicker fixes:** Fixes stale depth snapshot reuse across passes/frames in Vulkan feedback loops and improves FSR 2/3 scene-pass jitter filtering and cutscene camera-cut detection.

### Performance

- **Vulkan pipeline compilation:** uses `VK_EXT_graphics_pipeline_library` (GPL) to fast-link pipelines with asynchronous library builds off the render thread and background link-time optimization (LTO), cutting first-encounter shader hitches.
- **Texture decoding and streaming:** decodes ASTC textures on the GPU via compute shaders with a multi-threaded CPU fallback, and speeds up RomFS file loading with parallel reads and gap-only zeroing.
- **Draw and queue overhead:** trims per-draw descriptor writes and command-recorder traffic, uses lock-free render-queue waits, and skips no-op texture and sampler pool re-registrations.
- **Frame pacing and CPU scheduling:** skips redundant far shadow-cascade draws on interpolated 45 and 60 FPS frames, improves kernel wait wakeups with targeted signaling, adaptive spinning, and high-resolution sleep timing on Windows, and adds spin-wait backoff during boot and loading screens.
- **Remaster shader work:** adds early-outs in remaster shaders to skip invisible or unneeded work while keeping the rendered image unchanged.

### Stability and compatibility

- **Game import (`ceusimport`):** selects only Pokémon Legends: Arceus packages when scanning a folder, keeps going past unrelated or damaged packages, and peeks `.ncz` headers before expanding compressed files.
- **Integrity checks and clearer errors:** validates the RomFS directory hash table on startup, checks game patch sites before building, and prints clear explanations when missing RomFS files point to an incomplete dump.
- **Low-VRAM discrete GPUs:** automatically enables Vulkan texture memory budgeting on discrete graphics cards with 4 GB of VRAM or less.
- **Swapchain recovery:** caps repeated present-recovery attempts and falls back cleanly when drivers misbehave with `VK_KHR_present_wait`.
- **Audio and mod state:** adds a lock-free silence preroll when audio streams open, and writes mod-loader state files atomically with rollback if saving fails.

### For developers and modders

- Set `CEUS_REMASTER_STILL=1` for deterministic composed-still captures when testing remaster changes.
- Set `CEUS_MODS_OWNERSHIP=1` to print per-file mod ownership summaries (backed by ABI-compatible mod-loader API extensions).
- Opt into `CEUS_GRASS_DENSITY_LOD=1` or `2` to test distance-based grass density scaling.
- New documentation pages in `docs/` cover the new internals and switches (see `docs/README.md`, including `docs/smaa-and-feedback.md`, `docs/vk-gpl.md`, `docs/vk-astc.md`, `docs/vk-replay-performance.md`, `docs/rqueue-pool-performance.md`, `docs/textures-fs-performance.md`, `docs/kernel-performance.md`, `docs/present-recovery.md`, `docs/ceusimport.md`, `docs/build-and-file-checks.md`, and `docs/perf-hooks.md`).

## [v0.31.0](https://github.com/Dittobyte/Ceus/releases/tag/v0.31.0)

- **Graphics remaster:** painted water, grass, trees, undergrowth, stone and paths, with leaves, seeds and fireflies in the air. It is off by default. Turn it on with **Settings → Remaster → Graphics remaster**, in the game or in Dittobyte Launcher.
- **Trees:** new oaks, birches, pines and more, with full crowns, real shade and many different shapes. You can also set how many trees, logs and rocks there are.
- **45 and 60 FPS, early versions:** 45 is new and made for handhelds. 60 no longer drops to 30 for several seconds after a short hitch. You may still see glitches. Choose under **Settings → Video → Frame rate** and restart. 30 remains the default.
- **New settings menu:** clearer pages in the game and in Dittobyte Launcher, a **Remaster** page, and **(restart)** next to settings that need one.
- **Auto resolution:** starts at your display's own size and goes lower only while the game cannot hold the chosen frame rate.
- **Light:** a clear blue sky and soft blue shade by day, a violet and gold dusk, and layers of air over the distance. It is its own choice: set **Settings → Remaster → Light** to **Painted**.
- **Ambient occlusion:** soft shadows in corners and under objects, using an effect the game contains but never turns on. It is off by default and works without the graphics remaster, under **Settings → Graphics**.
- Slider handles in the settings now follow every step, and no longer show in the wrong place in some rows.

### Graphics remaster

Open **Settings → Remaster** and turn on **Graphics remaster**. Water, trees, grass, and stone and path textures then start as painted. **Light** and the **Frame rate** stay as you set them. You can switch each part back to **Original** and adjust it while you play. Only **Tree density** and the larger logs and rocks need a restart.

The remaster needs a stronger graphics card, and the trees need the most. If the game gets slow, set **Trees** to **Original** first, then choose a lower **Resolution**.

Known: the new stone and path textures do not cover every area yet. Jubilife Village, for example, keeps its original ground. If something looks wrong, switch that part back to **Original** and [report it](https://github.com/Dittobyte/Ceus/issues).

### Trees

![Painted trees on a slope in the Obsidian Fieldlands](https://github.com/Dittobyte/Ceus/releases/download/v0.31.0/Ceus-0.31.0-trees-fieldlands.jpg)

![Birches and undergrowth in the Obsidian Fieldlands](https://github.com/Dittobyte/Ceus/releases/download/v0.31.0/Ceus-0.31.0-trees-birch.jpg)

![Painted trees in the Crimson Mirelands](https://github.com/Dittobyte/Ceus/releases/download/v0.31.0/Ceus-0.31.0-trees-mirelands.jpg)

Trees that matter in the game keep their original look: trees that shake, trees with berries or items, and the king trees.

### Water

![Original and painted water side by side](https://github.com/Dittobyte/Ceus/releases/download/v0.31.0/Ceus-0.31.0-water.jpg)

**[Watch the video: water before and after](https://github.com/Dittobyte/Ceus/releases/download/v0.31.0/Ceus-0.31.0-water.mp4)**

### Grass

![Original and painted grass side by side](https://github.com/Dittobyte/Ceus/releases/download/v0.31.0/Ceus-0.31.0-grass.jpg)

**[Watch the video: grass before and after](https://github.com/Dittobyte/Ceus/releases/download/v0.31.0/Ceus-0.31.0-grass.mp4)**

Hiding grass keeps its height, so you can still see where you can hide.

### 45 and 60 FPS

Both are early versions and may have visual glitches. The picture gets smoother while the game world keeps its original speed. 45 needs less power than 60 and looks best on a screen with VRR or 90 Hz. On other screens it can look uneven. If something looks wrong, switch back to 30.

### Settings

Old settings files keep working. A value the new menu no longer offers stays active and shows as **Custom** until you choose a new one. Settings for graphics driver problems are now under **Troubleshooting**.

### For modders

`docs/remaster/` explains how each part of the remaster works and how to change it. `docs/settings.md` lists every setting.

## [v0.30.0](https://github.com/Dittobyte/Ceus/releases/tag/v0.30.0)

- **60 FPS, early version:** the game is now playable at 60 FPS, but you may still run into visual glitches or slowdowns. Turn it on with **Settings → Video → Frame rate**, in the game or in Dittobyte Launcher, then restart. 30 FPS remains the default.
- Ceus settings now live in the game's own settings screen, in the tabs **Video**, **Graphics**, **Audio**, **Controls**, **Game**, **Cheats** and **Mods**.
- The new Ceus Mod Loader lets mods that change the same game files work together.
- Fixed garbled and flickering text in menus, names and dialogue.
- Ceus is now shown as **Ceus Legends**, with a new logo and icon. Saves, settings and folders stay where they are.

### 60 FPS

![30 FPS and 60 FPS side by side](https://github.com/Dittobyte/Ceus/releases/download/v0.30.0/Ceus-0.30.0-60fps.jpg)

**[Watch the video: 30 and 60 FPS side by side](https://github.com/Dittobyte/Ceus/releases/download/v0.30.0/Ceus-0.30.0-60fps.mp4)**

The picture runs at 60 while the game world keeps its original speed. Camera, characters, objects and effects are drawn smoothly in between. On a PC that cannot hold 60, Ceus changes to an even 30 for a few seconds and then tries again. If something looks wrong, switch back to 30 and [report it](https://github.com/Dittobyte/Ceus/issues). On slower devices, set **Internal resolution** to **Dynamic**.

Known: small icons placed in the world, such as the **Investigate** prompt, still move at 30 while you turn the camera quickly.

### In-game settings

![Ceus options in the game's own settings screen](https://github.com/Dittobyte/Ceus/releases/download/v0.30.0/Ceus-0.30.0-settings.jpg)

Open the game's settings menu to change Ceus options while you play. Changes are saved by themselves. Resolution and aspect ratio apply when the menu closes. **F1** is now a small menu for key bindings, shortcuts and live information.

### Ceus Mod Loader

Mods can be folders with a `mod.toml`, `.pkmod` or `.zip` files, or the `romfs/` folders used so far. Turn mods on or off, allow code mods and change mod settings in the **Mods** tab. Your existing mod choices are taken over once. The loader has its own version, and Dittobyte Launcher keeps it up to date.

### For modders

`docs/settings-api.md` explains how a mod adds its own settings to the game's settings screen. `docs/mods/` explains file mods, changes files and code mods.

## [v0.29.1](https://github.com/Dittobyte/Ceus/releases/tag/v0.29.1)

- Fixed blank dialogue boxes and missing scene backgrounds on Linux and SteamOS devices with AMD graphics.
- Ceus now logs font loading and Vulkan memory details to help diagnose missing text and graphics.

## [v0.29.0](https://github.com/Dittobyte/Ceus/releases/tag/v0.29.0)

- Gameplay is capped at 30 FPS to keep feeding, menus and dialogue at their intended speed. Frame generation is disabled.
- Frame pacing now corrects small delays gradually in every VSync mode. Dynamic resolution targets 30 FPS.
- Choose Quick Play to load shaders as you play or Preload all to prepare known shaders before gameplay.
- Set up Ceus directly from an NSZ or XCZ base game and use either an NSP or NSZ update.
- Volume changes are smoother, loud peaks are limited and buffering accounts for your audio device’s sample rate.

### Shader loading

Choose a mode under **F1 → Advanced Video → Compatibility** and restart Ceus. Auto uses Quick Play on AMD GPUs and Preload all elsewhere. Effects missing from the known shader set may still cause a brief pause on first use.

### Compressed game files

Keep the base game, update **1.1.1** and `prod.keys` together in one folder. Leave extra space on the Ceus data drive for temporary files during import. Existing NSP, XCI and extracted installations need no conversion.

## [v0.28.0](https://github.com/Dittobyte/Ceus/releases/tag/v0.28.0)

- Install, set up and update Ceus in Dittobyte Launcher.
- Manage settings, controller bindings, mods and saves from the Ceus tabs.
- View setup logs and export diagnostics from About.
- Game updates keep your saves and settings in a separate data folder.
- After setup, use `--play` to start Ceus directly.

First-time setup requires a Dittobyte Launcher version with Ceus support. If Ceus is missing from your library, keep your current installation until the launcher update arrives.

## [v0.27.3](https://github.com/Dittobyte/Ceus/releases/tag/v0.27.3)

- Fixed rendering of area names and battle style text during transitions.
- Improved recovery from failed builds and damaged game libraries on Windows.
- Enabled Vulkan robustness2 by default on supported AMD GPUs on Linux.
- Flagged cheats that conflict with the built-in 60 FPS mode.

[All releases](https://github.com/Dittobyte/Ceus/releases)
