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
  the step will not fit. The GPU time never forbids a step.
- **No loop:** if frames are late again within 30 s of a step up, that step is taken back. Every step down doubles the wait, up to 64 s. A
  step up that held for 30 s halves it.
- **Undone:** if a way down made the frames no faster (less than 5 %), the GPU was not the limit but the CPU or the display. Auto goes back
  to the size it came from. The next way down waits at least 24 s and at most about three minutes, unless the frames get slower still.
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

- A GPU that lowers its clock looks busy even when the CPU is the limit. Auto finds out by trying, so the resolution can drop
  for about 6 s in such a scene, and again every three minutes at most while it lasts.
- On a GPU at its limit, Auto tries one step more about every three minutes. Such a try can cost a few late frames for about 3 s.
