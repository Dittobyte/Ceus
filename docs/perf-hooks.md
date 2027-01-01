# Runtime Performance Hooks

Ceus includes runtime game-engine performance hooks ([perf_hooks.c](../runtime/perf_hooks.c), policy helpers in [perf_hooks.h](../runtime/perf_hooks.h)) that attach automatically to Pokémon Legends: Arceus 1.1.1 without requiring any game-code rebuild.

All three hooks can be controlled independently through `CEUS_` environment variables, and all hooks are disabled together when `CEUS_GAME_HOOKS=0`.

## Options

| Environment variable | Values | Default | What it does |
|---|---|---|---|
| `CEUS_PERF_SPIN_YIELD` | `0`, `1` | `1` | Progressive backoff on boot shader-wait and background loading-job busy-spin loops so loader threads are not starved. |
| `CEUS_PERF_SHADOW_SKIP` | `0`, `1` | `1` | On interpolated frames in smooth 45/60 FPS mode, skips redrawing the far sun shadow cascade while preserving its previous shadow map and matching projection matrix. The near shadow cascade is always redrawn. |
| `CEUS_GRASS_DENSITY_LOD` | `0`, `1`, `2` | `0` | Opt-in distance-based density tiering for grass and small plant patches using the game's precomputed 4×4 dithered instance counts. Off by default so stock visuals are unchanged. |

### `CEUS_PERF_SPIN_YIELD`

- Consecutive busy polls `< 4`: no yield (zero added latency for immediate hits).
- Consecutive busy polls `4..63`: yields the thread (`sched_yield()`).
- Consecutive busy polls `>= 64`: brief bounded sleep (`100 µs`). In deterministic `--lab` runs, wall-clock sleep is skipped and falls back to yielding so headless tests remain fast and deterministic.
- Resets to `0` as soon as the poll reports ready (or after a `5 ms` idle gap between requeues).
- Zero visual or gameplay effect.

### `CEUS_PERF_SHADOW_SKIP`

- Active only during interpolated frames in smooth 45/60 FPS mode; completely inactive in standard 30 FPS mode.
- The near shadow cascade (cascade 0) is **always** redrawn every frame.
- The far shadow cascade (cascade 1) is skipped only when all safety checks pass:
  - Warm-up complete (at least 8 frames since startup or scene/pass reset).
  - Current frame is an interpolated frame and not during a map jump.
  - Previous frame was not skipped (never skips two frames in a row).
  - Far-cascade light-view-projection matrix changed by at most `0.05` per element (camera cuts and large sun shifts always force a full redraw).
- When skipped, cascade 1's render pass is disabled so its depth and object-ID texture layer is preserved intact, and cascade 1's constant-buffer matrix is restored to the exact matrix from the last rendered tick so shadow sampling stays aligned.

### `CEUS_GRASS_DENSITY_LOD`

Uses the game's built-in precomputed 4×4 dithered instance count tiers (`16/16`, `8/16`, `4/16`, `2/16`, `1/16`) per grass patch based on horizontal distance from the active 3D camera to the patch center, without mutating the patch's persistent state:

- `0` (default, off): always `16/16` (vanilla density).
- `1` (balanced):
  - `< 14 m`: `16/16`
  - `14–24 m`: `8/16`
  - `24–34 m`: `4/16`
  - `>= 34 m`: `2/16`
- `2` (aggressive):
  - `< 10 m`: `16/16`
  - `10–18 m`: `8/16`
  - `18–26 m`: `4/16`
  - `26–36 m`: `2/16`
  - `>= 36 m`: `1/16`

## Examples

Run with default performance hooks (spin backoff and interpolated-frame far-shadow skip enabled, vanilla grass):

```powershell
.\build\Ceus.exe --play
```

Enable balanced grass density LOD alongside smooth 60 FPS:

```powershell
$env:CEUS_SMOOTH60 = "1"
$env:CEUS_GRASS_DENSITY_LOD = "1"
.\build\Ceus.exe --play
```

Disable spin-yield backoff and shadow cascade skip (for bisecting):

```powershell
$env:CEUS_PERF_SPIN_YIELD = "0"
$env:CEUS_PERF_SHADOW_SKIP = "0"
.\build\Ceus.exe --play
```

## Unit Tests

The pure-C11 policy and environment-parsing helpers are tested by [test_perf_hooks.c](../tools/test_perf_hooks.c):

```powershell
$env:PATH = "$env:PATH;C:\msys64\ucrt64\bin"
C:\msys64\ucrt64\bin\clang.exe -std=c11 -O2 -Wall -Wextra -Werror -o test_perf_hooks.exe tools/test_perf_hooks.c -lm
.\test_perf_hooks.exe
Remove-Item test_perf_hooks.exe
```

Expected output:

```text
PASS: all perf_hooks unit tests passed
```

## Limits

- Runtime hooks install on x86-64 Windows and Linux builds targeting Pokémon Legends: Arceus 1.1.1; on platforms where `GAME_HOOK` is unsupported (such as macOS/AArch64), the file compiles cleanly and the hooks remain inert.
- `CEUS_PERF_SHADOW_SKIP` only saves GPU work in smooth 45/60 FPS mode; in 30 FPS mode every frame is a world tick so both cascades always render.
- `CEUS_GRASS_DENSITY_LOD` reduces distant grass/small plant density visibly in modes `1` and `2`, which is why it stays off (`0`) by default.
