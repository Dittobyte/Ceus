# Single-Shader Replacement & Soft Shadow Edges

Ceus includes a lightweight Vulkan shader replacement and post-translation GLSL rewrite system (`runtime/nvn/vulkan/shader_replace.h`, `runtime/nvn/vulkan/shader_replace.c`, integrated into `runtime/nvn/vulkan/shaders.c`). It allows individual translated game shaders to be replaced by hash or transformed across shader families—such as upgrading shadow sampling to a soft PCF filter—while guaranteeing safe fallback to the original translated shader on any compilation failure.

---

## Single-Shader Replacement System

### Overview

Translated Maxwell shaders enter the Vulkan backend through `vk_glsl_to_spirv` / `vk_glsl_to_spirv_hash` in `runtime/nvn/vulkan/shaders.c`. Built-in internal shaders (`present.frag`, `hdr.frag`, `smaa_*`, etc.) and remaster alternate shaders are never intercepted.

For translated game shaders (`vs`, `fs`, `cs`), the replacement pipeline runs in the following priority order:

1. **Kill switch (`CEUS_SHADER_REPLACE=0`)**: Bypasses all file overrides, built-in hash replacements, and structured GLSL rewrites (including soft shadows), reverting 100% to the original translated shaders.
2. **Optional dev dump (`CEUS_SHADER_DUMP=<dir>`)**: Writes the original translated GLSL to `<dir>/<stage>_<hash>.glsl` once per unique `(stage, hash)` before any replacement or rewrite runs (off by default).
3. **User file override (`<dir>/<stage>_<hash>.glsl`)**: Active when `CEUS_SHADER_REPLACE=1` or `CEUS_SHADER_REPLACE_DIR=<dir>` is set (default directory: `shaders/`). Stage names are `vs`, `fs`, `cs`, `gs`, `tcs`, `tes`; `<hash>` is 16 lowercase hex digits.
4. **Built-in exact-hash replacement**: Registered via `shader_replace_register(stage, program_hash, name, glsl_src)`.
5. **Structured GLSL post-translation rewrites**: Registered via `shader_replace_register_rewrite(stage_mask, program_hash, name, fn, userdata)` plus the built-in soft shadow rewrite pass.

When no overrides, rewrites, or dump flags are active, the hook exits immediately with zero heap allocations and zero string scanning.

### Safe Fallback & Cache Isolation

- **Compile-error fallback**: If a replacement or rewritten shader fails `shaderc` compilation or produces an invalid SPIR-V header, `shaders.c` logs a single `[shader_replace]` diagnostic line and automatically compiles the original translated GLSL instead.
- **SPIR-V disk cache isolation**: `vk_glsl_cache_hash(src, stage, cache_tag)` mixes a non-zero `cache_tag` for replaced and rewritten shaders while keeping `cache_tag == 0` byte-compatible with existing original shader cache keys under `cache/spirv/`. Toggling a replacement or soft-shadow setting never serves a stale SPIR-V binary.
- **Decoupled link hook**: `shader_replace.c` registers itself with `shaders.c` via `vk_shaders_set_replace_hook()` (automatically at startup and idempotently via `shader_replace_init()`), so standalone shader tools that link `shaders.c` alone remain unaffected.

### Environment Variables

| Variable | Values | Default | Effect |
| --- | --- | --- | --- |
| `CEUS_SHADER_REPLACE` | `0` / `1` | unset | `0` hard kill switch (reverts all replacements and rewrites); `1` enables `<dir>/<stage>_<hash>.glsl` file overrides |
| `CEUS_SHADER_REPLACE_DIR` | path | `shaders` | Directory scanned for `<stage>_<hash>.glsl` overrides (also enables file overrides unless `CEUS_SHADER_REPLACE=0`) |
| `CEUS_SHADER_DUMP` | path | unset | Dumps original translated GLSL files as `<dir>/<stage>_<hash>.glsl` for authoring overrides |

---

## Soft Shadow Edges & Cascade Range Blending

Built on top of the post-translation rewrite pipeline, the soft shadow pass upgrades blocky shadow-map lookups in translated fragment shaders without requiring per-material shader hashes.

### How It Works

When enabled (`CEUS_SOFT_SHADOWS=1` or runtime `shader_replace_set_soft_shadows(true)`):

1. **Shadow sampler detection**: Scans translated fragment shaders for `uniform sampler2DShadow` and `uniform sampler2DArrayShadow` declarations (ignoring comments and non-shadow samplers). Shaders without shadow samplers and non-fragment stages are left completely untouched.
2. **Rotated Vogel Disk PCF + Screen-Space IGN**:
   - Rewrites `texture(<shadow>, ...)` and `textureLod(<shadow>, ...)` call sites on detected shadow samplers to `ceus_soft_shadow(...)` / `ceus_soft_shadow_lod(...)` helper overloads injected after the sampler declarations.
   - Uses a rotated **Vogel disk** spiral (`r = sqrt((i + 0.5) / N)`, golden angle `2.39996323` rad) with **12 taps** by default, combined with hardware 2x2 depth comparison filtering.
   - Rotates the kernel per pixel using **Interleaved Gradient Noise (IGN)** seeded from `gl_FragCoord.xy` (screen-space, time-invariant) to break up banding while remaining completely free of temporal shimmer under camera motion.
   - Clamps tap UVs to `[0.5 * texel, 1.0 - 0.5 * texel]` so filter taps never bleed across shadow-map borders.
3. **Cascade-Edge Filter-Radius Feathering**:
   - For multi-cascade `sampler2DArrayShadow` lookups on non-final cascades (`layer < layers - 1`), computes distance to the cascade UV boundary and smoothly widens the PCF filter radius across the outer margin (`smoothstep(0.0, margin, edge)`).
   - Matching the near cascade's edge softness to the coarser far cascade's texel footprint removes the harsh sharpness discontinuity at the cascade split boundary without needing knowledge of the other cascade's projection matrix.
4. **GLSL 450 & 460 compatibility**: Emits `textureLod` / bias overloads for `sampler2DArrayShadow` only when `GL_EXT_texture_shadow_lod` is present in the source, ensuring clean compilation for both translated GLSL 460 shaders and standalone GLSL 450 shaders.

### Soft Shadow Controls

| Variable | Values | Default | Effect |
| --- | --- | --- | --- |
| `CEUS_SOFT_SHADOWS` | `0` / `1` | unset (off) | `1` enables soft shadow PCF + cascade-edge feathering; `0` forces off even if enabled at runtime |
| `CEUS_SOFT_SHADOWS_RADIUS` | `0.5` – `4.0` | `1.75` | Base Vogel disk filter radius in shadow-map texels |
| `CEUS_SOFT_SHADOWS_TAPS` | `4` – `16` | `12` | Number of Vogel disk PCF samples per shadow lookup |
| `CEUS_SOFT_SHADOWS_CASCADE_BLEND` | `0.0` – `0.25` | `0.10` | Cascade UV border margin for sharpness feathering (`0.0` disables) |

When `CEUS_SOFT_SHADOWS=0` (or unset with the runtime flag off), the translator's original GLSL is compiled verbatim with zero changes.

---

## Testing

Run the automated C + Python test suite:

```sh
python3 tools/test_shader_replace.py
```

`tools/test_shader_replace.c` verifies:
- Disabled fast path (untouched output, zero cache salt)
- Built-in exact-hash replacement (hit, miss, stage isolation)
- File-based override (`CEUS_SHADER_REPLACE=1` + `CEUS_SHADER_REPLACE_DIR`) and `CEUS_SHADER_DUMP`
- Safe compile-error fallback to original translated SPIR-V
- Kill switch (`CEUS_SHADER_REPLACE=0`)
- SPIR-V cache key differentiation between original and replaced shaders
- Soft-shadow rewrite on GLSL 460 `sampler2DArrayShadow` (with `GL_EXT_texture_shadow_lod`), GLSL 450 `sampler2DShadow`, GLSL 450 `sampler2DArrayShadow`, non-shadow shaders, and vertex shaders—verified with `shaderc`, SPIR-V reflection binding parity, and `SPIRV-Tools` (`spvValidateBinary`).
