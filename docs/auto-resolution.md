# Auto resolution (developer notes)

`resolution = dynamic` in `ceus.ini` (shown as **Auto**) draws the game at the display's own size and goes lower only while frames miss the
chosen frame rate. The code is `dyn_update` in [`runtime/nvn/output_scale.c`](../runtime/nvn/output_scale.c).

It never changes the frame rate. If the lowest resolution is still too slow, it stays there, as long as that makes the frames faster at all.

## How it decides

It looks at the frames of each half second. "Late" means they came on average more than 3 % slower than the chosen rate
(`frame_rate_period_ns()`), which is about one missing frame in 30.

- **Down:** after four late half seconds in a row, if the GPU was busy for more than 75 % of a frame. It goes straight to the size
  where the GPU time should fit. One hitch does nothing. A long GPU time does nothing either while the frames are on time: a
  handheld lowers its GPU clock until the GPU is busy anyway.
- **Up:** one step (10 % of the display's size) after a while on time. That wait is 4 s at first, and three times as long when the GPU time says
  the step will not fit (2x from the floor while backoff is small, so recovery after a heavy scene begins sooner). Once a climb from the floor
  or two consecutive steps up hold cleanly without late frames, the doubt multiplier is shed and the backoff wait halves on each step up —
  recovering from the floor to full size in ~30–40 s instead of ~2 min. The GPU time never forbids a step.
- **No loop:** if frames are late again within 30 s of a step up, that step is taken back and full backoff applies so edge loads never oscillate.
  Every step down doubles the wait, up to 64 s. A step up that held for 30 s halves it.
- **CPU- and display-bound detection (`DynSplit`) and undo:** when Vulkan per-frame wait splits (`DynSplit`: GPU waits `w_slot + w_other`,
  display waits `w_acquire + w_present`) are available, Auto detects when CPU work alone misses the frame period and exceeds GPU time (or when
  display wait holds frames back while the GPU already fits the period) and stays at full resolution immediately instead of probing a lower size.
  On backends without `DynSplit`, if a step down made the frames no faster (less than 5 %), Auto goes back to the size it came from and waits
  at least 24 s and at most about three minutes before trying again, unless the frames get slower still.
- **Back up while the CPU is the limit:** in a place where frames are late because of the CPU, Auto raises the resolution again as soon as the
  GPU time it measures says the next step fits (under 75% of a frame). Before, steps up needed frames on time, so a busy village could keep a
  lower, softer picture although the GPU was mostly idle.
- **Area-change reset:** `output_scale_on_area_change()` resets Auto resolution to `1.00` and clears backoff and streaks when a map jump finishes,
  so a heavy area never carries a lowered scale or long cooldown into a new area.
- The first second after a change is not judged. A frame of more than 250 ms (loading) starts the count over. A change of the window's size, the
  upscaler or the anti-aliasing resets the wait.

The lowest size is a third of the display's height, but at least 540 lines: 540 on a 1080p or 1200p display, 720 at 4K.
A step allocates nothing, so it causes no hitch.

## Switches

| Variable | What it does |
|---|---|
| `CEUS_LOG_DYNRES=1` | A `[dynres]` log line every half second. Without it, only when the size changes. |
| `CEUS_DYN_START=<f>` | Starts at this share of the display's size, for example `0.5`. |
| `CEUS_DYN_TEST=<f>` | Stays at this share. |
| `CEUS_DYN_NO_GPU=1` | Ignores the GPU times, as on a device without a GPU timer. |

A log line:

```text
[dynres] 1.00 -> 0.80: frames late (a frame every 19.9 ms of 16.7 wanted, gpu game 18.2 + window 1.1 ms, next try up in 8 s)
```

## Test

`python tools/test_dynres.py` (`-v` adds the log lines) runs the real controller against simulated GPUs, without the game:
`tools/test_dynres.c` has GPUs of a fixed speed and window changes, and `tools/test_dynres_clock.c` a GPU whose clock follows its load, at 30,
45 and 60. The second file copies the rule that leaves out late in-between frames from `runtime/frame_rate.c`; change both together.

## Limits

- On backends without `DynSplit`, a GPU that lowers its clock looks busy even when the CPU is the limit; Auto finds out by trying, so the
  resolution can drop for about 6 s in such a scene, and again every three minutes at most while it lasts. With `DynSplit` on Vulkan, CPU- and
  display-bound frames stay at full resolution immediately.
- On a GPU at its limit, Auto tries one step more about every three minutes. Such a try can cost a few late frames for about 3 s.
