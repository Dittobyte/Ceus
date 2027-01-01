# Shadows

Ceus improves sun shadows in four coordinated parts, all implemented at runtime with **no game-code rebuild** (`GAMELIB_ID` is unchanged).

## 1. Sharper shadow maps & GPU-tier defaults (PR #68)

The game renders its sun shadow cascades at `1024×1024` (D32F depth + R8UI object-ID array), which makes shadow edges blocky at PC render resolutions.

- **Single coupled setting:** **Graphics > Shadows** (`shadow_resolution` in `ceus.ini`) controls both shadow map resolution and filter sharpness together:
  - **Standard (`1`)**: `1024×1024` (~10 MB VRAM for 2 cascades), original filter width.
  - **High (`2`)**: `2048×2048` (~40 MB VRAM), 2× sharper filter.
  - **Ultra (`4`)**: `4096×4096` (~160 MB VRAM), 4× sharper filter.
  - Legacy `shadow_resolution = 3` (`Custom (3x)`) and explicit `shadow_sharpness` values continue to load and save cleanly.
- **GPU-tier automatic defaults:** When `shadow_resolution` is unset or set to `auto` in `ceus.ini`, Ceus selects a safe default from the Vulkan physical device at startup:
  - Integrated / handheld GPUs (e.g. Steam Deck, Z1 Extreme, Intel UHD) or `< 4 GB` VRAM → **Standard (`1×`)**.
  - Mid-range discrete GPUs (`4–7 GB` VRAM or older discrete tiers) → **High (`2×`)**.
  - High-end discrete GPUs (`>= 8 GB` VRAM, modern tier) → **Ultra (`4×`)**.
  - Any explicit player choice in `ceus.ini` or the settings menu is always preserved.
- **Environment overrides:**
  - `CEUS_SHADOW_SCALE=1..4` overrides shadow map scale (`textures.c`).
  - `CEUS_SHADOW_SHARP=1..4` overrides filter sharpness (`exec.c`); when unset and `shadow_sharpness` was not explicitly customized, sharpness automatically tracks the scaled shadow map.

## 2. Keep shadows from tall and distant casters (PR #69)

By default, cliffs, tall trees, and buildings outside the near plane of a shadow cascade frustum are dropped in two places: CPU-side frustum culling (because the game's near-plane offset only extends a few meters past each cascade sphere toward the sun) and GPU-side near-plane clipping (because the game does not enable depth clamping on its shadow passes).

Ceus fixes both without altering the shadow orthographic matrix:

1. **GPU depth clamping (`runtime/nvn/vulkan/exec.c`, `device.c`):** On square shadow-map passes (2–4 layer cascade arrays or depth-only square targets), Ceus enables Vulkan `depthClampEnable` whenever the physical device supports `depthClamp`.
   - **Receiver-Z and bias invariance:** Because the orthographic projection matrix is untouched, every caster inside `[0, 1]` writes bit-for-bit identical depth to what all shadow-receiving shaders expect (zero depth-bias drift, zero peter-panning, zero self-shadow regression).
   - Tall casters behind the near plane clamp to the near depth boundary and properly shadow receivers inside the cascade; casters past the far plane clamp to the far boundary and never produce false shadows.
2. **Engine caster-bounds near-plane auto-fit (`runtime/nvn/vulkan/exec.c`):** A runtime hook on the shadow cascade update supplies the engine's built-in auto-fit sentinel (`-1`) for the shadow near-plane offset, so CPU-side culling expands the sun-side near plane to enclose registered casters.

- **Configuration:** Enabled by default (`shadow_tall_casters = 1` in `ceus.ini`). Set `shadow_tall_casters = 0` or `CEUS_SHADOW_TALL_CASTERS=0` to disable for A/B comparison (`CEUS_VK_NO_DEPTH_CLAMP=1` disables all Vulkan depth clamping).

## 3. Longer shadow distance with softer cut-off (PR #70)

In open field areas, the game fades out sun shadows at `50 m` with a steep power curve (`10.0`), causing shadows to pop out abruptly in the last 10% of their range.

- **Synchronized cascade-fit and shader-constant scaling:** Runtime hooks keep both the CPU cascade fitter and the lighting constant buffer strictly synchronized:
  - Open-field shadow fade distance (`50 m`) scales by the configured multiplier (default **`2.0×` → `100 m`** whenever shadow resolution is `>= 2×`; stays **`1.0×`** at `1×` Standard so `1024×1024` texels are not stretched).
  - Interior / cave scenes that already use a `100 m` fade distance stay at `100 m` at `2×` and scale smoothly only at higher multipliers (`> 2×`).
  - **Near-cascade texel preservation (2-cascade mode):** Cascade 0's split fraction is divided by the effective distance scale (e.g. `0.33 → 0.165` at `2×`, clamped to `[0.08, 0.95]`), keeping Cascade 0's world-space coverage and texel sharpness identical to vanilla while Cascade 1 expands to cover the extended distance.
  - **Softer distance cut-off:** When shadow distance is extended, steep fade powers (`> 4.5`) are softened to `4.5` so distant shadows fade gradually without a hard edge while close shadows (`< 50%` distance) remain `> 95%` full strength.
- **Configuration:**
  - `shadow_distance = auto` (default: `2.0×` when `shadow_resolution >= 2`, `1.0×` at `1×`) or an explicit multiplier in `[1.0, 3.0]` in `ceus.ini`.
  - `CEUS_SHADOW_DISTANCE=<1.0..3.0|auto>` overrides the multiplier at launch.

## 4. Optional four shadow cascades (PR #71)

By default, the game allocates and renders **2** sun shadow cascades even though its render-graph views, material shadow techniques, wind bindings, shadow constant buffers, and both deferred and forward receiver shaders already support up to **4** cascades end to end.

- **Strictly opt-in (default `2`):**
  - `shadow_cascades = 2` (default) keeps the exact 2-cascade pipeline with **zero extra passes, zero extra VRAM, and bit-identical behavior** for low-end and handheld hardware.
  - Set `shadow_cascades = 4` in `ceus.ini` or launch with `CEUS_SHADOW_CASCADES=4` (takes effect on next start; `CEUS_SHADOW_CASCADES=2` overrides `ceus.ini` back to 2).
- **No game-code rebuild:** Implemented purely via runtime hooks (`runtime/nvn/vulkan/exec.c`, `runtime/shadow_math.h`) that request 4 available cascades during graphics startup and synchronize the active cascade level and split distances between the CPU cascade fitter and the lighting constant buffer every frame. Single-cascade lights (e.g. special cutscenes) remain at 1 cascade without running wasted passes.
- **Practical Split Scheme (PSSM) harmonized with `shadow_distance`:**
  Instead of the game's narrow built-in cascade split defaults, 4-cascade mode computes logarithmic/uniform Practical Split Scheme thresholds (`lambda = 0.75`, `near = 1.0 m`) from the effective shadow fade distance so each cascade transition is a smooth ~2.1–2.4× step in texel density:

| Effective fade distance | Cascade 0 | Cascade 1 | Cascade 2 | Cascade 3 | Split fractions |
|---|---|---|---|---|---|
| `50 m` (1× field) | `0 – 5.3 m` | `5.3 – 11.7 m` | `11.7 – 23.5 m` | `23.5 – 50.0 m` | `0.106 / 0.234 / 0.471 / 1.0` |
| `100 m` (2× field / caves) | `0 – 8.8 m` | `8.8 – 20.1 m` | `20.1 – 42.5 m` | `42.5 – 100.0 m` | `0.088 / 0.201 / 0.425 / 1.0` |
| `150 m` (3× extended) | `0 – 12.2 m` | `12.2 – 28.1 m` | `28.1 – 60.3 m` | `60.3 – 150.0 m` | `0.081 / 0.187 / 0.402 / 1.0` |

- **VRAM and GPU pass cost:**
  4 cascades add **2 extra shadow render passes per frame** and **2× shadow map VRAM** (plus `10 MiB` in the game's native GPU render-target pool). In smooth 45/60 FPS mode, `CEUS_PERF_SHADOW_SKIP` automatically targets only the farthest cascade (cascade 3) on interpolated frames so near and mid cascades always redraw. Soft shadows (`shadow_soft`, PR #72) automatically adapt cascade-edge feathering to all 4 layers.

| `shadow_resolution` | Map size | 2 cascades (default) | 4 cascades (opt-in) |
|---|---|---|---|
| `1` (Standard) | `1024×1024` | `10 MiB` | `20 MiB` |
| `2` (High) | `2048×2048` | `40 MiB` | `80 MiB` |
| `4` (Ultra) | `4096×4096` | `160 MiB` | `320 MiB` |

- **Limits:**
  - Changing `shadow_cascades` requires restarting the game because the shadow texture arrays, render views, and material techniques are allocated once at graphics startup.
  - At `shadow_resolution = 4` + `shadow_cascades = 4` (`320 MiB` shadow arrays + 4 full `4096×4096` passes), a mid/high-end discrete GPU (`>= 8 GB` VRAM) is recommended; handhelds and integrated GPUs should stay on `shadow_cascades = 2`.

## Verification

- `python tools/test_shadows.py` — GPU-tier defaults, depth-clamp receiver-Z/bias invariants, 2/4-cascade split & fade-curve math, receiver cascade selection, VRAM calculations, `ceus.ini` roundtrip, and env overrides.
- `python tools/test_shader_replace.py` — single-shader replacement, soft-shadow Vogel disk PCF, and 2/4-cascade SPIR-V compilation + `spirv-val` validation.
- `python tools/test_settings.py`, `python tools/test_settings_api.py`, `python tools/test_options_screen.py`, `python tools/test_video_settings.py` — settings parser, registry, options screen, and launcher parity.
- `tools/test_perf_hooks.c` — spin-yield backoff, 2/4-cascade far-shadow skip policy, and grass LOD tiers.
