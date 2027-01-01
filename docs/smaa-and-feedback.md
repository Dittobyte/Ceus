# SMAA Before HUD, Feedback Snapshots, and FSR 2 / FSR 3 Cut Detection

Four Vulkan rendering fixes live in `runtime/nvn/vulkan/vk_post_fix.h` and `runtime/nvn/vulkan/exec.c`:

1. **Pre-HUD SMAA (`CEUS_SMAA_PRE_HUD`)** — runs SMAA 1x on the 3D scene composite before blended HUD and text draws, keeping field and menu text sharp.
2. **3-state feedback snapshot invalidation** — prevents stale depth snapshots from being reused across render passes or frames after depth clears or non-feedback opaque depth writes.
3. **FSR 2 / FSR 3 scene-pass and cutscene-cut fixes** — avoids jittering depth-test-off full-screen passes and resets temporal history on camera teleports and FOV cuts in addition to view rotations.
4. **Fragment texture skip safety with feedback snapshots** — ensures `CEUS_VK_FRAG_SKIP` never skips fragment texture rebinding while feedback snapshots are active.

---

## Pre-HUD SMAA (`CEUS_SMAA_PRE_HUD`)

### What it is for

Running SMAA 1x at presentation time (`post_process()`) blurs HUD elements and crisp text drawn over the 3D scene. With pre-HUD SMAA enabled (the default), SMAA 1x runs immediately after the first opaque 3D composite into the presented image, before blended HUD draws and before `hdr_snapshot()` captures the pre-HUD SDR base.

### Environment variable

| Variable | Values | Default | Behavior |
|---|---|---|---|
| `CEUS_SMAA_PRE_HUD` | `1` (or unset/empty) | `1` | Runs SMAA 1x before HUD draws on 3D frames (`R8G8B8A8_UNORM/SRGB` and `B8G8R8A8_UNORM/SRGB`). Skips post-HUD SMAA on pure 2D menu/title frames. Falls back to post-HUD SMAA if a 3D frame uses an unsupported format. |
| `CEUS_SMAA_PRE_HUD` | `0` | — | Restores legacy post-HUD SMAA inside `post_process()` at presentation time. |

### Example

```powershell
# Default (SMAA before HUD; crisp text):
.\build\Ceus.exe --play

# Legacy post-HUD SMAA for A/B comparison:
$env:CEUS_SMAA_PRE_HUD = "0"
.\build\Ceus.exe --play
```

### Log output

When pre-HUD SMAA runs for the first time in a session, Ceus logs once:

```text
[post] SMAA 1x before HUD (1920x1080; CEUS_SMAA_PRE_HUD=0: after HUD)
```

### Limits

- Only active when Settings > Anti-aliasing is **SMAA** and **TAA (FSR 2 / FSR 3)** is off.
- Requires single-level, single-layer, single-sample color targets in `R8G8B8A8_UNORM`, `R8G8B8A8_SRGB`, `B8G8R8A8_UNORM`, or `B8G8R8A8_SRGB`. Other formats automatically fall back to post-HUD SMAA.
- Dynamic resolution scales the active SMAA and copy region to the content size plus a 64-pixel border so edge search stays within valid pixels.

---

## 3-State Feedback Snapshot Invalidation

### What it is for

When a draw samples a bound render target (such as depth during translucent passes), `resolve_feedback()` copies the target into a snapshot image. Previously, a boolean flag combined with `self_write` allowed a depth snapshot to be reused indefinitely across passes and frames even after depth clears or opaque depth writes, and without checking whether the cached snapshot's dimensions or format still matched.

The 3-state machine (`VK_SNAP_INVALID`, `VK_SNAP_VALID`, `VK_SNAP_SELF_DIRTY`) enforces:

- **Fresh snapshot**: sets state to `VK_SNAP_VALID`.
- **Self-writing feedback draw** (`st.rt.depth` in active `feedback_tex[]`): downgrades `VK_SNAP_VALID` to `VK_SNAP_SELF_DIRTY` (never upgrades `VK_SNAP_INVALID`). Subsequent `self_write` draws in the same batch can still reuse the snapshot, while non-`self_write` readers take a fresh copy.
- **Hard invalidation** (clears, compute, copies, or non-feedback opaque depth writes): resets state to `VK_SNAP_INVALID`, blocking reuse even for `self_write` draws.
- **Size/format check**: `vk_snap_can_reuse()` requires exact width, height, and format equality between the cached snapshot copy and the source texture.

---

## FSR 2 / FSR 3 Scene-Pass & Cutscene-Cut Fixes

### Scene-pass jitter guard

`fsr2_scene_pass()` now requires depth testing to be enabled (`st.ds[0] != 0`). Full-screen stencil-tested deferred/lighting quads that keep the scene depth buffer bound with depth testing disabled are no longer viewport-jittered.

### Camera-cut detection (`vk_fsr2_cut_detected`)

`fsr2_copy()` resets FSR 2 / FSR 3 temporal history whenever `vk_fsr2_cut_detected()` detects any of:

- **Rotation cut**: view-axis dot product `< 0.95` (> ~18° rotation between consecutive frames).
- **Camera teleport**: world-space eye translation distance `> 3.0` units, extracted by inverting the column-major view-projection matrix (`inv(VP) * (0, 0, 1, 0)^T`).
- **FOV / zoom cut**: relative change in vertical projection scale (`p11`) `> 5%`.
- **Degenerate / non-finite matrices**: returns `true` safely without division by zero.

---

## `CEUS_VK_FRAG_SKIP` Safety with Feedback Snapshots

In `draw_()`, `frag_tex_hit` and `vk_perf_frag_store_tex()` are gated on `nfeedback == 0`. Draws with active feedback snapshots always rebind the exact current `feedback_view[]` handles instead of reusing cached fragment texture descriptors.

---

## Unit Tests

`tools/test_smaa_feedback.c` exercises the pure-C11 production helpers in `runtime/nvn/vulkan/vk_post_fix.h` without requiring Vulkan headers or a GPU.

### Build and run (Windows UCRT64)

```powershell
C:\msys64\ucrt64\bin\clang.exe -std=c11 -O2 -Wall -Wextra -Werror -Iruntime/nvn/vulkan tools/test_smaa_feedback.c -o test_smaa_feedback.exe -lm
.\test_smaa_feedback.exe
Remove-Item .\test_smaa_feedback.exe
```

### Expected output

```text
[PASS] pre-HUD SMAA decision logic
[PASS] 3-state feedback snapshot state machine
[PASS] FSR 2 / FSR 3 camera-cut detection
All smaa/feedback/fsr2 tests passed.
```
