# Ceus documentation

## For players

- [Ceus Legends guide](guide.md) — setup, requirements, features, controls, and FAQ
- [Settings](settings.md) — every setting per page, what it does, defaults and which rows need a restart
- [On-screen keyboard](on-screen-keyboard.md) — typing names with a controller: buttons, accents, and its test switches
- [Instant text](instant-text.md) — messages that appear all at once: the setting, its test switch and its limits
- [Mods](mods/index.md) — installing, ordering, and enabling mods in the Mods tab

## For modders

- [Making a mod](mods/making-a-mod.md) — mod folder layout, `mod.toml`, mod settings, and mod-loader switches
- [Changing the game's files](mods/changing-files.md) — editing game settings and text with `changes/` TOML files, whole-file overrides, and patches
- [Code mods](mods/code-mods.md) — writing native code mods with function hooks, memory access, and events
- [Settings for mods](settings-api.md) — adding tabs and controls to the in-game settings screen (`runtime/settings_api.h`)
- [Key binds for mods](mods/key-binds.md) — adding rebindable keyboard, mouse, and controller inputs with `CEUS_SETTING_KEY`
- [File ownership and atomic state](mods/ownership.md) — mod file ownership inspection, `CEUS_MODS_OWNERSHIP`, per-mod active/merged/shadowed stats, and atomic mod state writes

## For developers

- [Building on Windows](BUILD-windows.md) — building, packaging, and running shader tests on Windows x86-64
- [Building on Linux](linux.md) — dependencies, building, and packaging the Linux x86-64 AppImage
- [Vulkan built-in shader test](builtin-shader-test.md) — run `python tools/test_builtin_shaders.py` to catch missing shader sources before launching the game
- [Release media](media-release.md) — permanent `media` release for release-note pictures and videos, naming rules, and `tools/ceus/check-release-media.py`
- [45 and 60 FPS modes](frame-rate.md) — in-game steps for Windows and Linux, architecture, `CEUS_SMOOTH60*` switches, CSV output, logs, tests, and hook rules
- [Auto resolution](auto-resolution.md) — how `resolution = dynamic` follows the chosen frame rate, switches, log lines and tests
- [Controller rumble](rumble.md) — SDL gamepad vibration mapping, timing watchdog, and rumble tests
- [Controller sticks at rest](controller-sticks.md) — left stick dead zone (`CEUS_STICK_DEADZONE`), background input, sticks after a menu closes, and `tools/test_stick_rest.c`
- [Audio preroll](audio-preroll.md) — lock-free monotonic audio preroll, `CEUS_AUDIO_PREROLL_MS`, and `tools/test_audio_preroll.c`
- [Switch package importer](ceusimport.md) — `tools/ceusimport` Arceus-only selection, per-package error resilience, `.ncz` peeking, and `tools/test_ceusimport.py`
- [Vulkan present recovery](present-recovery.md) — stuck-window and `VK_KHR_present_wait` recovery state machine, `CEUS_*_WATCH` switches, retry cap, and `tools/test_present_recover.c`
- [Build and file checks](build-and-file-checks.md) — pre-build `main` patch-site verification (`tools/test_ceus_patches.py`) and incomplete-RomFS crash explanation (`tools/test_crash_explain.c`)
- [Kernel sync and sleep performance](kernel-performance.md) — targeted `WaitSynchronization` wakes, deferred wake-after-unlock, adaptive spin (`CEUS_KSPIN_US`), opt-in `CEUS_KTRACE`, EWMA `CEUS_PRECISE_SLEEP`, and `tools/test_kernel_perf.c`
- [Render queue and pool registration performance](rqueue-pool-performance.md) — lock-free `rqueue` completion fast path (`CEUS_RQ_FAST_SYNC`), no-op texture/sampler pool registration skip (`CEUS_POOL_REG_SKIP_SAME`), and `tools/test_rqueue_pool_perf.c`
- [Vulkan replay CPU performance](vk-replay-performance.md) — selective uniform range invalidation (`CEUS_VK_GCOPY_RANGE`), fragment descriptor fast-skip (`CEUS_VK_FRAG_SKIP`), redundant bind filter (`CEUS_VK_BIND_FILTER`), 4-way `SetCache` LRU, dirty draw keys (`CEUS_VK_DRAWCUT`), and `tools/test_vk_exec_perf.c`
- [RomFS startup recovery](romfs-startup.md) — directory checks, safe recovery, re-import steps and regression tests
- [Texture ASTC and RomFS performance](textures-fs-performance.md) — multi-threaded ASTC decode offload (`CEUS_TEX_ASTC_MT`), discrete `<= 4 GB` VRAM budget guard (`CEUS_VK_TEX_BUDGET`), RomFS `dir_hash` root validation, parallel RomFS reads (`CEUS_FS_PARALLEL_READ`), and `tools/test_romfs_perf.c`
- [Vulkan graphics pipeline library fast-link](vk-gpl.md) — active `VK_EXT_graphics_pipeline_library` fast-link (`CEUS_VK_GPL`, `CEUS_VK_GPL_LTO`), bounded 4-part caches, async LTO upgrade, and `tools/test_vk_gpl.c`
- [GPU compute ASTC texture decoder](vk-astc.md) — Vulkan compute ASTC LDR decoder (`CEUS_VK_ASTC=auto|gpu|cpu|check`), 32 MiB bounded scratch buffer, CPU fallback, and `tools/test_vk_astc.c`
- [Runtime performance hooks](perf-hooks.md) — boot/loading spin-yield (`CEUS_PERF_SPIN_YIELD`), interpolated-frame far shadow cascade skip (`CEUS_PERF_SHADOW_SKIP`), opt-in grass density LOD (`CEUS_GRASS_DENSITY_LOD`), and `tools/test_perf_hooks.c`
- [Depth clamp](depth-clamp.md) — which draws get it, why the ground needs it near the camera, `CEUS_VK_GROUND_CLAMP`, and `tools/test_depth_clamp.c`
- [Shadows](shadows.md) — GPU-tier shadow defaults, tall-caster depth clamp & near-plane auto-fit, extended shadow distance, optional 4-cascade pipeline (`shadow_cascades` / `CEUS_SHADOW_CASCADES`), and `tools/test_shadows.py`
- [Pre-HUD SMAA, feedback snapshots, and FSR camera cuts](smaa-and-feedback.md) — `CEUS_SMAA_PRE_HUD`, 3-state feedback snapshot invalidation, FSR 2/3 cutscene cut fixes, and `tools/test_smaa_feedback.c`
- [Shadows](shadows.md) — sharper shadow maps, GPU-tier defaults, tall-caster depth clamping, and longer shadow distance
- [Single-shader replacement and soft shadows](shader-replacement.md) — shader overrides by hash, post-translation GLSL rewrites, soft shadow PCF, and `CEUS_SHADER_REPLACE`

## Testing

- [Bulk playtesting](testing/README.md) — running `tools/playtest/playtest.py` across `offline`, `code`, `frozen`, and `full` levels
- [Writing scenarios](testing/scenarios.md) — plain-text, JSON, and Python playtest scenario formats
- [Console commands](testing/commands.md) — live developer console and TCP bridge commands (`CEUS_DEV`, `CEUS_BRIDGE_PORT`)
- [The lab](testing/lab.md) — headless deterministic modes (`--lab=code`, `--lab=frozen`, `--lab`)
- [Smoothness analysis](testing/smoothness.md) — measuring 60 FPS frame motion and visual artifacts (`smoothness.py`)
- [Playtest tools reference](testing/tools.md) — `offline.py`, `compare.py`, `coverage.py`, `bridge.py`, and `game.py`

## Graphics remaster
- [Painted trees and flowers](remaster/trees.md) — artist files, switches and distance levels
- [Trees grown from a seed](remaster/tree-generator.md) — the ordinary trees: kinds, choice per place, loading and tests

- [Remaster overview](remaster/README.md) — graphics remaster index
- [Painted light](remaster/light.md) — cool shade, golden low sun, layered distance: setting, test switches, limits
- [Ambient occlusion](remaster/ambient-occlusion.md) — the game's own corner shadows, switched on by a setting
- [Undergrowth](remaster/undergrowth.md) — woodland plants, settings and model generation
- [Ambient particles](remaster/particles.md) — seeds, fireflies, falling leaves, splashes and their slider, and `tools/test_remaster_particles.py`
- [Ground and rocks](remaster/ground.md) — painted soil, cliffs, boulders and the texture packs
- [Painted grass](remaster/grass.md) — mesh replacement, area palettes, leaf packing and offline tests
- [Water](remaster/water.md) — water remaster notes
- [Areas](remaster/areas.md) — area remaster notes
- [Shots](remaster/shots.md) — water and grass comparisons, capture routes, wind timing and running clips
- [Painted flowers](remaster/flowers.md) — procedural wildflowers, palettes, wind sway, and `CEUS_REMASTER_FLOWERS`
- [Sculpted cliffs and mossy boulders](remaster/cliffs.md) — procedural cliff relief, faceted stone shading, mossy boulders, and `CEUS_CLIFF_SCULPT`
- [Tree placement and ground details](remaster/tree-placement.md) — grass and path checks, the placement test, density limits, logs and rocks
- [Composed-still remaster mode](remaster/still.md) — deterministic `t = 0` still mode via `CEUS_REMASTER_STILL=1` and `tools/test_remaster_still.py`

## Older notes

- [Arceus port notes (EN)](ARCEUS.md) — early Arceus port notes in English
- [Arceus port notes (PT-BR)](ARCEUS.pt-BR.md) — early Arceus port notes in Portuguese
- [LASRecomp README](LASRecomp-README.md) — upstream LASRecomp project README
- [Xbox attack layout](XBOX-ATTACK-LAYOUT.md) — historical controller attack-layout notes
- [Ceus–Violet sync](ceus-violet-sync.md) — historical cross-project sync notes
