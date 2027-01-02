---
title: Settings
nav_order: 2
---

# Settings

Press **D-pad Up** in the game and open **Settings → Video → Frame rate**. Choose **45** or **60** and restart Ceus. This also works on Linux x86-64 with the AppImage and game update 1.1.1. Dittobyte Launcher handles setup. See [Frame rate](frame-rate.md) for platform limits.

Every row takes effect at once (or when the pause menu closes) unless marked **(restart)** in the list. Once a restart setting differs from the value the game started with, its info box says *"Restart the game to use this."*

Old `ceus.ini` files keep working. Removed keys (including the legacy `ambient_occlusion` / `gtao`, `indirect_light` / `ssgi`, `water_reflections`, `upscaler`, and `xess_quality` graphics keys whose unused Vulkan passes and XeSS runtime were removed) are ignored on load and omitted on save. Old values that have no choice in the current menu (such as `75%`, `3x`, or `FSR 3.1`) stay active and appear as `Custom (...)` until you pick a new choice.

## Video

| Row | `ceus.ini` key | Choices / Range (default) | What it does | Apply mode | Code |
| --- | --- | --- | --- | --- | --- |
| Fullscreen | `fullscreen` | Off (default) / On | Fills the screen (same as F11 / Alt+Enter). | Live | `runtime/ui/menu.mm`, `runtime/nvn/vulkan/device.c` |
| Aspect ratio | `aspect` | Unlocked (ultrawide) (default) / Original 16:9 | Reshapes the 3D view to fill the window or keeps 16:9 with bars. The 16:9 image sits on whole window pixels, so at Match display it is as sharp as the unlocked one (`python tools/test_output_rect.py` checks every window size). | When menu closes | `runtime/settings.c` (`settings_picture_choose`), `runtime/hle/widescreen.c`, `runtime/nvn/output_scale.c` |
| Frame rate **(restart)** | `frame_rate` | 30 (default) / 45 / 60 | Target frame rate; world ticks stay at 30 Hz. | Restart | `runtime/frame_rate.c` (hooks installed at boot) |
| Resolution | `resolution` | Auto (recommended) (`dynamic`, default) / Display (`match`) / 720p / 1080p (`1x`) / 1440p (`1.5x`) / 4K (`2x`) | 3D render resolution. Auto starts at display size and lowers only while the frame rate needs it. | When menu closes | `runtime/settings.c` (`settings_picture_choose`), `runtime/nvn/output_scale.c` |
| VSync | `present_mode` / `vsync` | Off (`mailbox`, default) / On (`fifo`) | Off uses Mailbox (or Immediate where Mailbox is unavailable). On locks frames to the display refresh. | Live | `runtime/nvn/vulkan/device.c` (`present_mode`, swapchain recreate) |
| HDR | `hdr` | Off (default) / On | Enables HDR10 / scRGB output when HDR is enabled in the OS. | Live | `runtime/nvn/vulkan/device.c` (swapchain recreate), `runtime/nvn/vulkan/exec.c` (`vk_hdr_encode`) |
| HDR peak brightness | `hdr_peak_nits` | 400 / 600 (default) / 800 / 1000 / 1500 nits | Brightest highlights. Shown only while HDR is on. | Live | `runtime/nvn/vulkan/exec.c` (`vk_hdr_encode`) |
| HDR menu brightness | `hdr_paper_white_nits` | 100 / 150 / 200 (default) / 250 / 300 nits | Paper white for HUD, menus and SDR baseline. Shown only while HDR is on. | Live | `runtime/nvn/vulkan/exec.c` (`vk_hdr_encode`) |
| Show FPS | `show_fps` | Off (default) / On | Shows the frame rate counter in the top-right corner. | Live | `runtime/perfmon.c`, `runtime/ui/menu.mm` |

## Graphics

The upscaler is always automatic (AMD FSR 1 / MetalFX on discrete GPUs, bilinear on integrated GPUs) and has no separate row.

| Row | `ceus.ini` key | Choices / Range (default) | What it does | Apply mode | Code |
| --- | --- | --- | --- | --- | --- |
| Draw distance | `draw_distance` | Standard (1x) / High (2.5x, default) / Ultra (4x) | Scales entity, Pokémon and tree draw radius. | Live (background scan) | `runtime/services/fs.c`, `runtime/settings_api.c` (`SETTINGS_LATER_DRAW`) |
| Field of view | `fov` | 45°–90°, step 5 (60° default) | Widens or narrows the 3D camera. | Live | `runtime/hle/widescreen.c` |
| Shadows **(restart)** | `shadow_resolution` + `shadow_sharpness` | Standard (1x, default) / High (2x) / Ultra (4x) | Shadow map resolution and filter sharpness together. | Restart | `runtime/nvn/vulkan/textures.c` (`tex_shadow_scale`), `runtime/nvn/vulkan/exec.c` |
| Soft shadows **(restart)** | `shadow_soft` | Off (default) / On | Rotated Vogel disk PCF soft shadow edges and cascade feathering. | Restart | `runtime/nvn/vulkan/shader_replace.c` |
| Ambient occlusion | `game_ao` | Off (default) / On | Enables the game's own `DynamicAOEnable` shadows in corners and contact points. | Live | `runtime/hle/light_values.c` |
| Smoothing | `antialias` + `temporal_aa` | Off (game's, default) / SMAA / FSR | Edge smoothing. Off uses the game's own; SMAA runs 3-pass SMAA; FSR runs AMD FSR 2 and turns SMAA off. | Live | `runtime/nvn/vulkan/exec.c` (`post_process`, `fsr2_copy`) |
| Sharpening | `sharpening` | Auto (default) / Off / Low / Medium / High | AMD FSR 1 RCAS sharpening pass. Auto runs only when scaling up. | Live | `runtime/nvn/vulkan/exec.c` (`post_process`) |
| Textures | `tex_hd` | Original / HD (default) | Loads replacement textures from `textures/hd/`. | Live | `runtime/nvn/vulkan/textures.c`, `runtime/nvn/vulkan/device.c` |
| Texture filtering | `aniso16` | Game's / High (16x, default) | Forces 16x anisotropic and trilinear filtering on mipmapped samplers. | Live | `runtime/nvn/vulkan/textures.c` |
| Color filter | `screen_filter` | Off (original) / Game Boy / Game Boy Color / Grayscale / Hisui Vibrant (default) / Hisui Cinematic | Post-process color grading in the present shader. | Live | `runtime/nvn/screen_filter.h`, `runtime/nvn/vulkan/exec.c` |

## Remaster

Sub-rows are greyed out while **Graphics remaster** (or their parent part) is off.

| Row | `ceus.ini` key | Choices / Range (default) | What it does | Apply mode | Code |
| --- | --- | --- | --- | --- | --- |
| Graphics remaster | `remaster` | Off (default) / On | Master switch for all remaster features below. | Live | `runtime/settings.c` (`settings_remaster_publish`), `runtime/remaster/remaster_scene.c` |
| Light | `remaster_light` | Original (default) / Painted | Clearer sky, cooler shade and softer distance. | Live | `runtime/nvn/vulkan/light.inc`, `runtime/hle/light_values.c` |
| Sun shafts | `remaster_sun_shafts` | Off (default) / On | Adds soft volumetric sunbeams through trees and hills. | Live | `runtime/nvn/vulkan/light.inc` |
| Water | `remaster_water` | Original / Painted (default) | Painted water surface with shore foam and movement rings. | Live | `runtime/remaster/remaster_scene.c`, `runtime/nvn/vulkan/exec.c` |
| Water vibrance | `remaster_water_vibrance` | 0%–200%, step 5 (70% default) | Water color intensity. | Live | `runtime/remaster/remaster_config.c` |
| Trees | `remaster_trees` | Original / Painted (default) | Painted scenery tree and shrub meshes. | Live | `runtime/nvn/vulkan/exec.c`, `runtime/nvn/vulkan/vegetation.inc` |
| Tree density **(restart)** | `remaster_tree_density` | 100%–160%, step 1 (100% default) | Adds solid trees to area placement tables. | Restart | `runtime/remaster/remaster_tree_generate.c` |
| Tree sway | `remaster_tree_sway` | 0%–300%, step 10 (100% default) | Scales tree and branch wind sway (0% off, 100% normal, 200%–300% exaggerated). Big trees always move less than small ones. | Live | `runtime/remaster/remaster_trees.c` |
| Logs and rocks **(restart)** | `remaster_debris_amount` | 0%–200%, step 5 (100% default) | Adds fallen logs and rocks near trees (small pieces live, solid ones on restart). | Restart | `runtime/nvn/vulkan/debris.inc`, `runtime/remaster/remaster_tree_generate.c` |
| Flowers | `remaster_flowers` | Original (default) / Painted | Painted meadow and garden flower meshes. | Live | `runtime/nvn/vulkan/flowers.inc`, `runtime/remaster/remaster_flowers.c` |
| Grass | `remaster_grass` | Original / Painted (default) | Painted grass blades and ground tint. | Live | `runtime/remaster/remaster.c`, `runtime/nvn/vulkan/exec.c` |
| Wind | `remaster_grass_wind` | 0x–2x, step 0.05 (0.3x default) | How much grass bends in the wind. | Live | `runtime/remaster/remaster_grass_config.c` |
| Gust size | `remaster_grass_gust` | 300–2000 cm, step 50 (1750 cm default) | Width of each wind gust. | Live | `runtime/remaster/remaster_grass_config.c` |
| Gust speed | `remaster_grass_speed` | 0–300 cm/s, step 2 (72 cm/s default) | How fast gusts cross the grass. | Live | `runtime/remaster/remaster_grass_config.c` |
| Grass distance | `remaster_grass_distance` | 8–36 m, step 1 (32 m default) | Distance at which grass blades fade out. | Live | `runtime/remaster/remaster_grass_config.c` |
| Grass height | `remaster_grass_height` | 50%–500%, step 5 (225% default) | Height of short grass (hiding grass keeps original height). | Live | `runtime/remaster/remaster_grass_config.c` |
| Grass color | `remaster_grass_colour` | Fresh / Meadow (default) / Late summer / Dry | Color palette for grass and ground tint. | Live | `runtime/remaster/remaster_grass_config.c` |
| Grass vibrance | `remaster_grass_vibrance` | 0%–200%, step 5 (100% default) | Color intensity of grass and ground tint. | Live | `runtime/remaster/remaster_grass_config.c` |
| Match ground to grass | `remaster_grass_ground` | Off / On (default) | Tints ground to match painted grass. | Live | `runtime/remaster/remaster_grass_config.c` |
| Undergrowth | `remaster_undergrowth_amount` | 0%–200%, step 5 (100% default) | Shrubs and tufts near trees (needs Trees and Grass on). | Live | `runtime/nvn/vulkan/undergrowth.inc` |
| Distance from trees | `remaster_undergrowth_distance` | 2–20 m, step 1 (12 m default) | How far undergrowth spreads from trunks. | Live | `runtime/nvn/vulkan/undergrowth.inc` |
| Ambient particles | `remaster_particles` | 0%–200%, step 5 (100% default) | Falling leaves, seeds, fireflies and splashes. | Live | `runtime/nvn/vulkan/particles.inc` |
| Stone and path textures | `remaster_ground` | Off / On (default) | Stylized cliff, path, sand, mud and rock textures. | Live | `runtime/nvn/vulkan/exec.c` (`ground_upload_one`) |

## Audio

| Row | `ceus.ini` key | Choices / Range (default) | What it does | Apply mode | Code |
| --- | --- | --- | --- | --- | --- |
| Overall volume (Ceus) | `volume` | 0%–800%, step 10 (300% default) | Master audio gain on top of the game's own mixers. | Live | `runtime/services/audio.c` |
| Room reverb | `reverb` | Off / On (default) | Echo in caves, buildings and large rooms. | Live | `runtime/services/audio.c` |
| Movie audio | `movie_audio` | Off / On (default) | Audio in cutscene videos (from the next movie on). | Live (next movie) | `runtime/hle/movie.c` |

## Controls

| Row | `ceus.ini` key | Choices / Range (default) | What it does | Apply mode | Code |
| --- | --- | --- | --- | --- | --- |
| Rumble | `rumble` | Off / On (default) | Controller vibration. | Live | `runtime/hle/input.c` |
| Rumble strength | `rumble_strength` | 25% / 50% / 75% / 100% (default) | Vibration intensity (needs Rumble on). | Live | `runtime/hle/input.c` |
| Button icons | `prompts` | Auto (default) / Nintendo / Xbox / PlayStation / Keyboard / Steam Deck | Controller glyph set shown in game. | Live (background worker) | `runtime/hle/pl.c`, `runtime/services/fs.c` |
| Battle moves by position | `battle_abxy_position` | Off (default) / On | While ZL is held, A/B/X/Y map by physical position. | Live | `runtime/hle/input.c` |
| Xbox attack layout **(restart)** | `xbox_attack_layout` | Off (default) / On | Battle move visual overlay matching Xbox face buttons. | Restart | `runtime/services/fs.c` |
| Confirm button | `menu_confirm` | Game layout / Controller convention (default) | Confirm button in Ceus's own menus (F1). | Live | `runtime/ui/pad_nav.mm` |
| Background input | `background_input` | Off / On (default, off on macOS) | Controllers stay active when another window is focused. | Live | `runtime/hle/input.c` (`input_apply_background`) |
| Right stick snap | `rstick_snap` | Off (default) / 10° / 15° / 20° / 25° | Snaps near-horizontal right-stick input to level camera turns. | Live | `runtime/hle/input.c` |
| Mouse camera | `mouse_camera` | Off / Hold the right button / Always (default) | Controls how the mouse turns the camera. | Live | `runtime/hle/input.c` |
| Mouse camera speed | `mouse_sens` | 0.10–5.00, step 0.05 (1.00 default) | Mouse camera sensitivity. | Live | `runtime/hle/input.c` |
| Mouse: left / right / middle / back / forward button | `bind_mouse_*` | Switch button or unbound (left=ZR, right=ZL) | Button pressed by each mouse button (when Mouse camera is Always). | Live | `runtime/hle/input.c`, `runtime/hle/bindings.c` |
| Reset mouse buttons *(game only)* | *(action)* | — | Resets mouse button bindings to defaults. | Live | `runtime/ceus_settings_rows.c` |
| Switch buttons (`Button A`–`D-pad Down`) | `bind_key_*`, `bind_pad_*`, `bind_mouse_*` | Any non-reserved key, mouse or controller button | Rebinds each Switch input in game ("Press a key..."). Collisions between Ceus controls swap cleanly; Esc or 5 s cancels. | Live | `runtime/ceus_settings_rows.c`, `runtime/hle/options_screen.c`, `runtime/hle/bindings.c` |
| Keyboard stick keys (`Left/Right stick Up/Down/Left/Right`) | `bind_key_ls_*`, `bind_key_rs_*` | Any non-reserved keyboard key | Rebinds keyboard stick directions in game. | Live | `runtime/ceus_settings_rows.c`, `runtime/hle/bindings.c` |

## Game

| Row | `ceus.ini` key | Choices / Range (default) | What it does | Apply mode | Code |
| --- | --- | --- | --- | --- | --- |
| Instant text *(game only)* | `instant_text` | Off (default) / On | Messages appear a whole page at a time, whatever the game's own Text Speed is set to. See [Instant text](instant-text.md). | Live | `runtime/hle/instant_text.c` |
| Game language **(restart)** | `language` | Auto (default) + 11 game languages | Text language served to the game. | Restart | `runtime/services/am.c`, `runtime/hle/pl.c` |
| In-game menu language *(launcher only)* | `launcher_language` | Auto (default) / English / Português | Language of Ceus's own UI strings. | Next start | `runtime/settings.c` |
| Discord status *(game only)* | `discord_presence` | Off / On (default) | Shows "Playing Ceus" on Discord. | Live | `runtime/discord_presence.c` |
| Quit Ceus *(game only)* | *(action)* | — | Closes the game after a second confirmation press. | Live | `runtime/ceus_settings_rows.c` |

## Troubleshooting

All troubleshooting switches take effect on the next start and are intended for diagnosing graphics driver crashes or shader stutter.

| Row | `ceus.ini` key | Choices (default) | What it does | Apply mode | Code |
| --- | --- | --- | --- | --- | --- |
| Shader loading **(restart)** | `gpu_prepare_shaders` | Auto (default) / Preload all / Quick Play | Controls whether known shaders are prepared at startup (`CEUS_SHADER_PREP`). | Restart | `runtime/settings.c` (`gpu_feature_on`), `runtime/nvn/shader_prep.c` |
| Dynamic vertex input **(restart)** | `gpu_dynamic_vertex` | Auto (default) / On / Off | Toggles `VK_EXT_vertex_input_dynamic_state` (`CEUS_VK_DYN_VERTEX`). | Restart | `runtime/nvn/vulkan/device.c` |
| CPU / GPU overlap **(restart)** | `gpu_overlap` | Auto (default) / On / Off | Overlaps CPU frame build with GPU execution (`CEUS_GPU_OVERLAP`). | Restart | `runtime/nvn/vulkan/exec.c` |
| Straight-line shaders **(restart)** | `gpu_straight_shaders` | Auto (default) / On / Off | Toggles flat shader translation (`CEUS_SHADER_FLAT`). | Restart | `runtime/nvn/maxwell/translate.c` |
| Skinning mirror **(restart)** | `gpu_xfb_mirror` | Auto (default) / On / Off | Toggles transform feedback mirror (`CEUS_VK_XFB_MIRROR`). | Restart | `runtime/nvn/vulkan/exec.c` |
| Robust GPU access **(restart)** | `gpu_robust_access` | Auto (default) / On / Off | Toggles `VK_EXT_robustness2` (`CEUS_VK_ROBUST2`). | Restart | `runtime/nvn/vulkan/device.c` |
| Early texture uploads **(restart)** | `gpu_texture_prefetch` | Auto (default) / On / Off | Uploads textures on registration (`CEUS_TEX_PREFETCH`). | Restart | `runtime/nvn/vulkan/textures.c` |
| Wide page tracking **(restart)** | `gpu_pages_outside` | Auto (default) / On / Off | Tracks guest memory writes outside main heap (`CEUS_VK_PAGES_OUTSIDE`). | Restart | `runtime/nvn/vulkan/exec.c` |
