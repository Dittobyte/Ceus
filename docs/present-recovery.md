# Present recovery

## What it is for

On some GPU drivers and compositors, a Vulkan window can stop updating on screen
even while `vkQueuePresentKHR` keeps returning `VK_SUCCESS`. Ceus watches for a
frozen window through two independent checks in `runtime/nvn/vulkan/device.c`:

- **Present watch (`vk_present_watch`)**: uses `VK_KHR_present_id` +
  `VK_KHR_present_wait` on the recorder thread to verify that presented frames
  reach the display within 3 seconds while the window has focus.
- **Screen watch (`screen_watch`)**: on Windows, hashes the foreground window's
  desktop region once a second and triggers recovery if the game's image is
  changing while the displayed window stays identical for 3 seconds.

Recovery is driven by a pure C11 state machine in
`runtime/nvn/vulkan/present_recover.h` (`PresentRecoverState` /
`present_recover_step`). It recreates the swapchain to unstick the presentation
engine, falls back to FIFO when eligible, and enforces a retry cap so a driver
whose `vkWaitForPresentKHR` repeatedly errors (for example, Mesa ANV returning
`VK_ERROR_DEVICE_LOST` / `-4`) cannot cause an infinite swapchain-recreation
loop.

## Working example

Disable `VK_KHR_present_wait` watching for a run (PowerShell):

```powershell
$env:CEUS_NO_PRESENT_WATCH = "1"
.\build\Ceus.exe --play
```

Test recovery even on an unfocused or hidden window (MSYS2 / Linux):

```sh
CEUS_PRESENT_WATCH_ANY=1 ./build/ceus --play
```

Build and run the standalone unit test (MSYS2 UCRT64 / clang):

```sh
clang -std=c11 -O2 -Wall -Wextra -Werror -Iruntime/nvn/vulkan tools/test_present_recover.c -o test_present_recover.exe
./test_present_recover.exe
rm -f test_present_recover.exe
```

## Options

| Environment variable | Default | Behavior |
|---|---|---|
| `CEUS_NO_PRESENT_WATCH` | unset (enabled) | Set to any non-empty value to skip enabling `VK_KHR_present_id` / `VK_KHR_present_wait` at Vulkan device creation. |
| `CEUS_PRESENT_WATCH_ANY` | unset (focused only) | Set to any non-empty value to run `vk_present_watch` even when the window is unfocused, occluded, or hidden (useful for testing recovery). |
| `CEUS_NO_SCREEN_WATCH` | unset (enabled on Windows) | Set to any non-empty value to disable the desktop screen-hash watchdog thread (`screen_watch`). |
| `CEUS_TEST_SCREEN_STALE` | unset (off) | Set to any non-empty value to simulate a frozen desktop image in `screen_watch` (even for hidden/unfocused windows) to test recovery. |

### Recovery state machine (`runtime/nvn/vulkan/present_recover.h`)

- `PRESENT_RECOVER_WINDOW_NS`: 60 seconds (`60000000000ull`). Consecutive
  recoveries within this window increment `tries`; a quiet interval of 60 s or
  more resets `tries` to `0` so an isolated stall hours later still recovers.
- `PRESENT_RECOVER_MAX_TRIES`: `3`. In both unlocked/low-latency mode
  (`vsync != 1 && !present_fifo && !framegen`) and FIFO-eligible mode, at most 3
  consecutive swapchain recreations are attempted within 60 s.
- **FIFO fallback**: in FIFO-eligible mode (`keep_low_latency == false`), the
  2nd recovery within 60 s returns `PRESENT_RECOVER_RECREATE_FIFO` and latches
  `force_fifo = true` (`g_present_fifo`) for the rest of the session.
- **Give-up and `present_wait` fallback**: on the 4th trigger within 60 s,
  `present_recover_step` latches `gave_up = true` and returns
  `PRESENT_RECOVER_GIVE_UP_ONCE` (all later calls return
  `PRESENT_RECOVER_IGNORE`). If the trigger was a `vkWaitForPresentKHR` driver
  error (`is_wait_error == true`), it also sets `*disable_present_wait = true`,
  which sets `_Atomic bool g_present_wait_disabled` so `vk_frame_end` stops
  attaching present IDs and `vk_present_watch` stops calling
  `vkWaitForPresentKHR` for the rest of the session.
- **Swapchain generation sync**: `recreate_swapchain()` increments
  `_Atomic uint32_t g_present_watch_gen`, and `vk_present_watch()` resets its
  tracked `probe` ID whenever the generation changes so an old swapchain's
  present ID is never queried against a new swapchain.

## What comes out

- Log lines under `[vk]`:
  - `[vk] present watch: yes` (or `no (no VK_KHR_present_wait)`) at startup.
  - `[vk] the window showed nothing new for 3 s (<reason>): new swapchain` (or
    `new swapchain (keeping low latency/unlocked)` / `FIFO presents from now on`)
    on each recovery attempt, up to 3 within 60 s.
  - `[vk] the window still shows nothing new (<reason>): disabling present watch for this session`
    when giving up due to repeated `vkWaitForPresentKHR` errors, or `left as is`
    for other stale-screen triggers.
- `tools/test_present_recover.c` prints `test_present_recover: all checks passed`
  and exits `0`.

## Limits

- Once `present_recover` gives up (`gave_up == true`), automatic swapchain
  recovery stays disabled for the remainder of the session to guarantee no
  periodic recovery loops; resizing the window or changing VSync/HDR still
  recreates the swapchain normally.
- `screen_watch` relies on `plat_window_screen_hash` (Windows foreground window
  only); on Linux and macOS only `vk_present_watch` is active (when the Vulkan
  driver exposes `VK_KHR_present_wait`).
- `vk_present_watch` does not run when the window is minimized or hidden unless
  `CEUS_PRESENT_WATCH_ANY` is set.
