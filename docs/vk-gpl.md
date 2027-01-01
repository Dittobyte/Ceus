# Vulkan Graphics Pipeline Library Fast-Link (`VK_EXT_graphics_pipeline_library`)

Active `VK_EXT_graphics_pipeline_library` (GPL) fast-linking eliminates runtime graphics pipeline compilation hitches (especially in Quick Play) by caching the four reusable pipeline library parts and fast-linking them on runtime misses in under 0.5 ms, then upgrading to a link-time-optimized (LTO) pipeline asynchronously in the background.

## What it does

When a draw encounters a graphics pipeline miss in `PipeTab`:

1. **Render-thread part cache lookup (zero shader compilation on the render thread)**: Four bounded LRU caches (protected by `gpl_lock`) store the Vulkan library parts:
   - **Vertex input interface** (`cap = 256`; single entry per topology class when `VK_EXT_vertex_input_dynamic_state` is active)
   - **Pre-rasterization shaders** (`cap = 2048`, keyed by VS module, pipeline layout, polygon mode, depth clamp, and non-EDS1 rasterizer state)
   - **Fragment shader** (`cap = 2048`, keyed by FS module, pipeline layout, depth/stencil formats, sample count, alpha-to-coverage, alpha test specialization, and non-EDS1 depth/stencil state)
   - **Fragment output interface** (`cap = 512`, keyed by color/depth/stencil attachment formats, write masks, blend states, sample count, and alpha-to-coverage)
2. **Synchronous fast-link on full cache hit / async worker build on any part miss**:
   - **All 4 parts cached**: Links the 4 libraries synchronously on the render thread without `VK_PIPELINE_CREATE_LINK_TIME_OPTIMIZATION_BIT_EXT` (sub-millisecond with `graphicsPipelineLibraryFastLinking`), publishing a usable `VkPipeline` immediately so the draw neither stalls nor skips.
   - **Any part missing**: Missing library parts are never compiled on the render thread. Instead, Ceus enqueues an async worker job (`gpl_build_worker`) on the worker pool to compile the missing parts, populate the 4 caches for future permutations, and fast-link the pipeline off the render thread (falling back to the monolithic `build_pipeline` on the worker if any library build or fast-link fails).
3. **Background LTO upgrade**: When `CEUS_VK_GPL_LTO` is enabled (default), enqueues an async worker job that links the 4 libraries with `VK_PIPELINE_CREATE_LINK_TIME_OPTIMIZATION_BIT_EXT`, atomically swaps the `Pipe`'s active `VkPipeline` handle, and defer-destroys the superseded fast-linked pipeline after `VK_DEAD_MARGIN` submissions.
4. **Safe eviction & reset**: Evicted library handles and superseded fast-linked pipelines are retired through deferred destruction once no in-flight GPL build or LTO worker job and no GPU submission can reference them. In-place reboots (`vk_exec_reset`) wait for all in-flight GPL build and LTO worker jobs to finish and destroy all cached libraries cleanly.

## Environment variables

| Variable | Values | Default | Effect |
|---|---|---|---|
| `CEUS_VK_GPL` | `auto`, `0`, `1` | `auto` | `auto`: enabled automatically when the driver supports `VK_EXT_graphics_pipeline_library`, `VK_KHR_pipeline_library`, `graphicsPipelineLibrary`, and `graphicsPipelineLibraryFastLinking`. `0`: disables active GPL and restores the pre-existing monolithic pipeline path. `1`: forces GPL on whenever `graphicsPipelineLibrary` is supported (even if `graphicsPipelineLibraryFastLinking` is false). |
| `CEUS_VK_GPL_LTO` | `1`, `0` | `1` | `1`: retains LTO info on cached library parts and upgrades fast-linked pipelines to LTO-optimized pipelines in the background. `0`: keeps fast-linked pipelines without background LTO jobs. |
| `CEUS_VK_GPL_PROBE` | `0`, `1`, `N` | `0` | Existing cold-build benchmark probe (unchanged); can be used alongside or independently of `CEUS_VK_GPL`. |

## Working examples

Run with default auto-detection (recommended):

```powershell
.\ceus.exe
```

Disable active GPL to compare against the monolithic pipeline path:

```powershell
$env:CEUS_VK_GPL = "0"
.\ceus.exe
```

Keep fast-linked pipelines without background LTO upgrades:

```powershell
$env:CEUS_VK_GPL = "1"
$env:CEUS_VK_GPL_LTO = "0"
.\ceus.exe
```

## Unit test

The pure-C11 helper header (`runtime/nvn/vulkan/vk_gpl.h`) is verified by `tools/test_vk_gpl.c` without requiring a GPU:

```powershell
$env:PATH = "$env:PATH;C:\msys64\ucrt64\bin"
clang -std=c11 -O2 -Wall -Wextra -Werror tools/test_vk_gpl.c -lpthread -o test_vk_gpl.exe
.\test_vk_gpl.exe
Remove-Item test_vk_gpl.exe
```

Expected output:

```text
Running test_vk_gpl...
  [PASS] env parsing and auto-enablement policy
  [PASS] 4 GPL part caches, key isolation, LRU eviction, and clear/drain
  [PASS] fast-link -> LTO state machine and deferred retirement
  [PASS] multi-threaded stress (8 threads x 4000 ops: created=..., drained=64, evictions=..., zero leaks/dups)
All test_vk_gpl tests passed!
```

## Startup log output

At Vulkan device initialization, Ceus logs whether active GPL fast-linking is enabled, for example:

```text
[vk] graphics pipeline library fast-link: on (fast linking yes, background LTO on; CEUS_VK_GPL=0: off)
```

## Limits

- Requires Vulkan dynamic rendering (`!g_vkc.render_pass`); Vulkan 1.2 compatibility render-pass mode (`CEUS_VK_COMPAT=1`) automatically falls back to monolithic pipelines.
- When `g_vk_no_opt` (driver optimizer workaround) is active, or if any library creation or fast-link fails, Ceus seamlessly falls back to the monolithic `build_pipeline` path.
- Builds against older Vulkan SDK headers without `VK_EXT_graphics_pipeline_library` compile cleanly with GPL compiled out.
