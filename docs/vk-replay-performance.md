# Vulkan Replay CPU Performance Optimizations

`runtime/nvn/vulkan/exec_perf.h` and `runtime/nvn/vulkan/exec.c` implement four CPU-side optimizations on the Vulkan command-list replay thread. Each runtime-toggleable optimization supports `0` (off), `1` (on), and `check` (runtime oracle verification comparing the fast path against the uncached path).

## Overview

1. **Overflow-free 64-bit `ns_to_gpu_ticks`** (`vk_exec_ns_to_gpu_ticks`): Replaces 128-bit division `(unsigned __int128)ns * 384 / 625` (`__udivti3`) with `(ns / 625) * 384 + ((ns % 625) * 384) / 625`. Exact for all `uint64_t` values up to `UINT64_MAX` with no overflow.
2. **Selective range invalidation on `CMD_UPDATE_UNIFORM_BUFFER`** (`CEUS_VK_GCOPY_RANGE`): Tracks live `gcopy` slots for the current submission/generation in a bounded fixed-size index (`VK_PERF_GCOPY_TAB = 4096`) and invalidates only entries whose half-open range `[addr, addr + size)` overlaps the updated uniform range, instead of flushing the entire table.
3. **4-way LRU `SetCache` + Fragment Descriptor Fast-Skip (`CEUS_VK_FRAG_SKIP`) + Redundant Descriptor Set Bind Filter (`CEUS_VK_BIND_FILTER`)**:
   - Expands each program's per-set `SetCache` from 1 entry to a 4-way LRU cache (`VK_PERF_SCACHE_WAYS = 4`), eliminating thrashing when up to four materials alternate on the same shader.
   - Tracks per-stage binding generations (`st.bind_gen[6]`) bumped only when `memcmp` detects an actual binding change (plus pool/update/alpha-ref/program changes), allowing `draw_()` to skip redundant fragment `texture_info()` loops and `stage_set(1, ...)` calls when all fragment inputs match the previous draw.
   - Filters redundant `vkCmdBindDescriptorSets` calls in `draw_()` when layout, both descriptor sets, and all dynamic offsets match the command buffer's current shadow state (`ss_ds`), invalidated in `ss_forget()` and after any internal/remaster/recolour draw that binds its own sets.
4. **Dirty-tracked `draw_()` shader keys (`CEUS_VK_DRAWCUT`)**: Caches `attr_kind[16]`, `rt_kind[8]`, and per-stage `stencil_slots` / `sint_slots` across consecutive draws until the corresponding vertex attributes, render targets, texture bindings, texture pool, `exec_gen`, or `vk_view_gen` change.

## Environment Switches

All four switches accept `0` (off), `1` (on), or `check` (runtime oracle verification):

| Variable | Default | Behavior in `1` (on) | Behavior in `check` |
|---|---|---|---|
| `CEUS_VK_GCOPY_RANGE` | `0` | Opt-in: invalidates only overlapping live `gcopy` slots on `CMD_UPDATE_UNIFORM_BUFFER`. | Keeps range invalidation active and `memcmp`s every `gcopy` hit against guest memory; aborts via `FATAL` on first mismatch. |
| `CEUS_VK_FRAG_SKIP` | `1` | Skips fragment `texture_info()` and `stage_set(1, ...)` when all fragment inputs match the previous draw. | Still runs `texture_info()` and `stage_set(1, ...)` and asserts the cached image infos, descriptor set handle, and dynamic offsets match identically. |
| `CEUS_VK_BIND_FILTER` | `1` | Skips redundant `rec_CmdBindDescriptorSets` calls in `draw_()` when layout, sets, and dynamic offsets are unchanged. | Tracks hit/miss counters while still emitting `rec_CmdBindDescriptorSets`. |
| `CEUS_VK_DRAWCUT` | `1` | Reuses cached `attr_kind`, `rt_kind`, and per-stage `stencil_slots`/`sint_slots` in `draw_()`. | Computes both cached and uncached values and aborts via `FATAL` on any mismatch. |

## Working Example

Run Ceus with all four optimizations in runtime verification mode:

```powershell
$env:CEUS_VK_GCOPY_RANGE = "check"
$env:CEUS_VK_FRAG_SKIP   = "check"
$env:CEUS_VK_BIND_FILTER = "check"
$env:CEUS_VK_DRAWCUT     = "check"
.\build\Ceus.exe
```

Disable an individual optimization for A/B comparison:

```powershell
$env:CEUS_VK_FRAG_SKIP = "0"
.\build\Ceus.exe
```

## Standalone Unit Test & Microbenchmark

`tools/test_vk_exec_perf.c` verifies all four components without requiring a GPU or game files:

```powershell
$env:PATH = "$env:PATH;C:\msys64\ucrt64\bin"
clang -std=c11 -O2 -Wall -Wextra -Werror -Iruntime/nvn/vulkan tools/test_vk_exec_perf.c -o test_vk_exec_perf.exe
.\test_vk_exec_perf.exe
Remove-Item test_vk_exec_perf.exe
```

### Expected Output

```text
[PASS] mode parsing (0|1|check|default)
[PASS] ns_to_gpu_ticks: 19 edge + 100,000 random exact matches | 10M bench: fast=... ms, u128=... ms
[PASS] gcopy range invalidation: 0 stale hits across 500 updates, >=95% non-overlapping preserved
[PASS] 4-way SetCache LRU: 100% hit on 2/3/4 alternating materials, exact LRU eviction & wraparound
[PASS] bind filter & fragment fast-skip: all dependency fields verified
[PASS] drawcut dirty tracking: attr, rt, and per-stage slots verified
ALL TESTS PASSED
```

## Limits

- `CEUS_VK_FRAG_SKIP` only caches fragment descriptor sets when `pr->reuse` is enabled, `nfeedback == 0`, `naliases == 0`, no hint-sheet texture override fired, no fragment UBO slot is unbound (unbound slots allocate a fresh zero-filled transient copy per draw), and the program is not a remaster/grass/vegetation/ground/leaf variant. Its key tracks texture/sampler pool pointers (`tpool`, `spool`), the submission sequence captured immediately before `stage_set(1, ...)`, fragment shader `code_addr`, and `gcopy` writes/invalidations, and the cache is cleared on every submission flush and `ss_forget()`. When `CEUS_VK_NO_SET_REUSE=1` is active, fragment fast-skip automatically stays bypassed for descriptor sets.
- `CEUS_VK_GCOPY_RANGE` defaults to `0` (opt-in) because live RTX 3070 Ti verification with `CEUS_VK_GCOPY_RANGE=check` caught a real stale UBO hit: Pokémon Legends: Arceus writes directly to guest UBO memory outside `CMD_UPDATE_UNIFORM_BUFFER`, which the baseline global `gcopy_gen++` flush happened to invalidate. When opted in (`1` or `check`), it tracks up to `VK_PERF_GCOPY_TAB` (`4096`) live direct-mapped slots per submission/generation, and hash collisions overwrite the colliding slot just like the baseline table.
- `CEUS_VK_DRAWCUT` invalidates `stencil_slots`/`sint_slots` conservatively on `exec_gen` (every command list submission) and `vk_view_gen` (every view recreation/eviction), so pool registrations applied between submissions can never return stale masks.
- `CEUS_VK_BIND_FILTER` only filters the main graphics `draw_()` descriptor bind (`sets[0..1]`); compute dispatches, post/present passes, and remaster/recolour helper binds continue to bind directly and reset the filter state.
