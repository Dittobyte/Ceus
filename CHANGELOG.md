# Changelog

## [v0.32.7](https://github.com/Dittobyte/Ceus/releases/tag/v0.32.7)

- **Quicker camera at 45 and 60 FPS:** the camera now follows the right stick and the mouse in every picture instead of 30 times a second. Turning responds up to one picture sooner and looks more even. The game world keeps its normal speed.
- Includes everything from [v0.32.6](https://github.com/Dittobyte/Ceus/releases/tag/v0.32.6).

## [v0.32.6](https://github.com/Dittobyte/Ceus/releases/tag/v0.32.6)

- **Instant text** shows a whole page of dialogue at once. Turn it on under **Settings → Game**. It starts off and takes effect immediately.
- **Extra trees stay clear of paths.** Increasing Painted tree density now adds trees only on grass with room around the trunk. Original trees stay in place.
- **Startup recovery** lets Ceus open game files with a duplicated directory entry in the root lookup table. The fix stays in memory. If Ceus cannot safely open the directory, it explains how to re-import your files without deleting saves.
- **Finding 45 and 60 FPS** on Linux and Windows is covered in the updated guide. Press **D-pad Up** in the game, choose **Settings → Video → Frame rate** and restart Ceus.
- Includes everything from [v0.32.5](https://github.com/Dittobyte/Ceus/releases/tag/v0.32.5).

## [v0.32.5](https://github.com/Dittobyte/Ceus/releases/tag/v0.32.5)

- **No more red flicker on the ground:** red leaves no longer flash over grassy ground, for example after leaving the Galaxy Team building. Fallen leaves now lie only under trees, as intended.
- Includes everything from [v0.32.4](https://github.com/Dittobyte/Ceus/releases/tag/v0.32.4).

## [v0.32.4](https://github.com/Dittobyte/Ceus/releases/tag/v0.32.4)

- **Labels in the right place:** in windows that aren't 16:9 (16:10, ultrawide), tilted labels such as "Tasks with unreported data" on the Pokédex no longer slide off what they label, and texts stay on the Pokédex's pages while they turn.
- Includes everything from [v0.32.3](https://github.com/Dittobyte/Ceus/releases/tag/v0.32.3).

## [v0.32.3](https://github.com/Dittobyte/Ceus/releases/tag/v0.32.3)

- **Smoother Jubilife Village:** looking towards the Galaxy Team building drops far fewer frames. Ceus repeated a slow settings check for every object it drew, in every area.
- **Sharper picture:** the 16:9 picture sits on whole pixels in windows and on 16:10 screens, and Auto resolution goes back up when the graphics card has time to spare.
- **Trees stay put:** trees no longer snap back to where they started in the wind, and big trees stand firm.
- **Calmer painted world:** grass grows in gradually instead of popping up in a ring, the ground no longer flashes in patches when the camera is low, soil keeps its size on slopes, and there are far fewer floating seeds.
- **Controllers and 60 FPS:** a resting left stick no longer makes you walk, and the brackets around a targeted Pokémon move with the picture at 45 and 60 FPS.
- Includes everything from [v0.32.2](https://github.com/Dittobyte/Ceus/releases/tag/v0.32.2).

## [v0.32.2](https://github.com/Dittobyte/Ceus/releases/tag/v0.32.2)

- **Fix crash when entering the field:** restores the built-in Vulkan lighting shaders (`light_sun.frag`, `light_look.frag`) and clear shaders that were accidentally removed during the 0.32.0 settings cleanup. This fixes "no built-in shader light_sun.frag".
- Includes everything from [v0.32.1](https://github.com/Dittobyte/Ceus/releases/tag/v0.32.1).

## [v0.32.1](https://github.com/Dittobyte/Ceus/releases/tag/v0.32.1)

- **Fix startup crash on field load:** restores the built-in Vulkan `gfast_merge.comp` compute shader that was accidentally removed during the 0.32.0 settings cleanup.
- **Procedural painterly bushes across all six outdoor areas:** adds compact, grounded fine-leaf woodland shrubs beside trees, forest edges, and boulders with biome-matched shading, wind shake, and actor sightline fades.
- Includes everything from [v0.32.0](https://github.com/Dittobyte/Ceus/releases/tag/v0.32.0).

![Procedural painterly bushes before and after](https://github.com/Dittobyte/Ceus/releases/download/media/Ceus-0.32.1-bushes.jpg)

## [v0.32.0](https://github.com/Dittobyte/Ceus/releases/tag/v0.32.0)

- **Expanded graphics remaster:** painted wildflowers, sculpted cliffs and mossy boulders, volumetric sun shafts through trees, crystal-clear riverbed pebbles and caustics, fallen leaves, painterly clouds and storms, weather-reactive wet surfaces, puddles, and snow, universal painted grass with wind waves and foot trails, 3-tier tree wind sway (with a live slider), and painted ground across all six outdoor areas.
- **Faster rendering and less shader stutter:** adds Vulkan graphics pipeline library (GPL) fast-linking with background optimization (auto-disabled on AMD proprietary LLPC), GPU compute ASTC texture decoding, GPU-tier soft shadows, faster Auto resolution recovery, and lower CPU draw, queue, and RomFS overhead.
- **Smoother 45 and 60 FPS with steady HUD markers:** world-projected HUD icons — mission waypoints, requests, map pins, Investigate/Talk prompts, enemy plates, NPC speech popups, and battle target plates — now move smoothly at 45 and 60 FPS instead of jittering at 30 Hz, alongside improved 45 FPS pacing, Windows sleep precision, and reduced shadow work on interpolated frames.
- **Sharp text with SMAA and a redesigned controller keyboard:** SMAA now runs before the HUD so 3D models and cutscenes are anti-aliased while field and menu text stays sharp, and the controller on-screen keyboard now has a full keyboard layout with lowercase, symbols, accents, cursor bumpers, Clear, and Undo.
- **Stability, audio, and setup fixes:** fixes Vulkan depth-feedback snapshot reuse and FSR 2/3 cutscene cuts, adds audio startup preroll, auto-enables texture memory budgeting on 4 GB discrete GPUs, caps swapchain recovery loops, and makes `ceusimport` skip unrelated or damaged packages and check `.ncz` headers before expanding.

### Graphics remaster

- **Painted wildflowers and drifting petals:** replaces decorative meadow, garden, stalk, and alpine flowers with original procedural painted clusters that sway with the grass wind and emit matching ambient petals, while keeping harvestable herbs, berries, and crops untouched.
- **Sculpted cliffs, mossy boulders, and 6-area ground:** adds procedural cliff and mountain face relief, faceted stone shading, and mossy boulder clusters, and expands painted ground textures across all six outdoor areas.
- **Volumetric sun shafts and sky atmosphere:** adds dappled volumetric sun shafts streaming through tree canopies alongside painterly cloud layers and storm precipitation.
- **Weather-reactive surfaces and fallen leaves:** rain darkens and wets ground and stone with reflective puddles, snow adds frost and snow dusting, and woodland floors gain fallen leaf carpets with autumn leaf drift.
- **Crystal-clear water:** adds riverbed pebbles and softened underwater caustics to painted water.
- **Universal painted grass and wind waves:** expands painted grass blades across terrain with darker, distinct hiding grass, traveling wind waves, and staggered foot trails behind moving characters.
- **3-tier tree wind sway and foliage fixes:** upgrades trees with three-tier wind motion, a live **Tree sway** slider, reactive bush shake, fixed loose twigs, and a clean live toggle.
- **Shadows:** adds GPU-tier shadow defaults (Standard, High, Ultra), optional four shadow cascades with PSSM splits, depth-clamped tall-caster shadows, longer shadow fade distance, and rotated Vogel-disk soft shadow edges.

![Universal painted grass and wildflowers](https://github.com/Dittobyte/Ceus/releases/download/media/Ceus-0.32.0-universal-grass.jpg)

**[Watch the video: three-tier tree wind sway](https://github.com/Dittobyte/Ceus/releases/download/media/Ceus-0.32.0-tree-sway.mp4)**

![Woodland floor with fallen leaf carpet](https://github.com/Dittobyte/Ceus/releases/download/media/Ceus-0.32.0-leaf-carpet.jpg)

![Crystal-clear water with riverbed pebbles and caustics](https://github.com/Dittobyte/Ceus/releases/download/media/Ceus-0.32.0-river-pebbles.jpg)

**[Watch the video: riverbed pebbles and caustics](https://github.com/Dittobyte/Ceus/releases/download/media/Ceus-0.32.0-river-pebbles.mp4)**

![Sculpted cliffs and mossy boulders](https://github.com/Dittobyte/Ceus/releases/download/media/Ceus-0.32.0-cliffs.jpg)

![Rain-wet stone and reflective puddles](https://github.com/Dittobyte/Ceus/releases/download/media/Ceus-0.32.0-rain-puddles.jpg)

![Snow dusting and frost on terrain](https://github.com/Dittobyte/Ceus/releases/download/media/Ceus-0.32.0-snow-dusting.jpg)

![Painterly sky clouds and atmosphere](https://github.com/Dittobyte/Ceus/releases/download/media/Ceus-0.32.0-painterly-sky.jpg)

### Performance and frame pacing

- **Vulkan pipeline compilation:** adds `VK_EXT_graphics_pipeline_library` (GPL) fast-linking with asynchronous library builds off the render thread and background link-time optimization (LTO), automatically disabled on AMD proprietary LLPC drivers to avoid driver issues.
- **Texture decoding and RomFS streaming:** decodes ASTC textures on the GPU via compute shaders with a multi-threaded CPU fallback, and speeds up RomFS reads with parallel I/O.
- **Lower CPU draw and queue overhead:** trims per-draw descriptor writes and command-recorder traffic, uses lock-free render-queue waits, and skips no-op texture and sampler pool re-registrations.
- **Frame pacing and CPU scheduling:** improves 45 FPS pacing, speeds up Auto resolution recovery, skips redundant far shadow-cascade draws on interpolated frames, improves kernel wait wakeups with adaptive spinning and higher-precision Windows sleep timing, and adds spin-wait backoff during boot and loading screens.

### Rendering, HUD, and controls

- **Pre-HUD SMAA:** runs SMAA on the 3D scene before HUD and text are drawn so 3D models and cutscenes are anti-aliased while field and menu text stays sharp (`CEUS_SMAA_PRE_HUD=0` restores legacy post-HUD SMAA).
- **Smooth 45 and 60 FPS world HUD icons:** mission waypoints, requests, map pins, Investigate/Talk prompts, enemy plates, NPC speech popups, and battle target plates now track camera motion smoothly at 45 and 60 FPS (`CEUS_SMOOTH60_HUD=0` disables).
- **Redesigned controller on-screen keyboard:** full keyboard layout with lowercase, symbols, accented characters, bumper cursor movement, Clear, Undo, and trigger-rest filtering so light trigger rest never causes accidental input.
- **Cleaned up graphics menu:** removes unused legacy graphics options (XeSS, GTAO, SSGI, and water SSR).

### Stability and compatibility

- **Vulkan feedback and FSR 2/3 cutscenes:** adds 3-state feedback snapshot invalidation to stop stale depth reuse across passes and frames, and improves FSR 2/3 scene-pass jitter filtering and cutscene translation/FOV cut detection.
- **Audio startup preroll:** adds a lock-free silence preroll when audio streams open to eliminate startup pops, clicks, and early underruns.
- **Game import (`ceusimport`):** selects only Pokémon Legends: Arceus packages, skips unrelated or damaged packages when scanning a folder, and peeks `.ncz` headers before expanding compressed files.
- **Diagnostics and integrity checks:** validates the RomFS directory hash table on startup, prints clear explanations when missing files indicate an incomplete dump, and verifies game patch sites before building.
- **Low-VRAM GPUs and swapchain recovery:** automatically enables Vulkan texture memory budgeting on discrete GPUs with 4 GB of VRAM or less, caps repeated swapchain recovery loops, and falls back cleanly when drivers misbehave with `VK_KHR_present_wait`.
- **Atomic mod state:** writes mod-loader state files atomically with rollback if saving fails.

### For developers and modders

- **Single-shader replacement:** replace translated game shaders by hash or apply post-translation GLSL rewrites with automatic fallback and isolated SPIR-V cache keys (see `docs/shader-replacement.md`).
- **Remaster and mod switches:** use `CEUS_REMASTER_STILL=1` for deterministic composed-still captures, `CEUS_MODS_OWNERSHIP=1` for per-file mod ownership summaries, `CEUS_KBD_INPUT` (`tools/test_osk.py`) for automated on-screen keyboard testing, and opt-in `CEUS_GRASS_DENSITY_LOD=1` or `2` for distance-based grass density scaling.
- **Documentation:** see `docs/README.md` for full guides covering the remaster, shadows, shader replacement, performance hooks, and test tools.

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
