# Controller sticks at rest

Few sticks rest exactly in the centre. Ceus ignores the small offset of the left one, so nothing moves while you hold nothing.

## Why it is there

SDL passes a resting stick's offset on, and the game's map has no dead zone of its own: 3% of full tilt already moves its cursor.
Walking takes about 10%, so the map is where it shows.

## What it does

| Left stick, % of full tilt | What the game gets |
| --- | --- |
| Below 10% | Nothing |
| 10% to 20% | A value that catches up with the stick, without a jump |
| 20% and up | The controller's own value, unchanged |

It goes by the stick's distance from the centre, so the direction is kept. The right stick is not touched: the game's camera
already ignores roughly its first 15%, and the map does not use it.

`CEUS_STICK_DEADZONE=<percent>` changes the 10 (0 to 50). `0` turns it off, for example to check whether a controller drifts:

```sh
CEUS_STICK_DEADZONE=0 ./Ceus
```

Limits: a worn stick that rests more than 10% off centre still drifts. Raise the value, or calibrate the controller (in Steam for a
controller that goes through Steam Input). Scripted input (`CEUS_INPUT`, `CEUS_INPUT_LIVE`, the console's `pad.stick`) is not filtered.

## With the window in the background

**Settings → Controls → Background input** (`background_input`, on by default except on macOS) keeps controllers working while another
window is in front. A drifting stick therefore went on moving the cursor there too. Turn it off if the game should ignore the
controller while you use something else.

## After a menu closes

The F1 menu, the name entry and a key capture take the controller while they are up. Ceus reads the sticks and buttons again when they
close, so one you let go in the menu is not still held in the game. A button that is still down then (the one that closed the menu)
reaches the game only when you press it again.

## Test

`tools/test_stick_rest.c` runs the real `runtime/hle/input.c` with a fake controller. From an MSYS2 UCRT64 or Linux shell:

```sh
clang -std=gnu11 -O1 -Iruntime $(pkg-config --cflags sdl3) tools/test_stick_rest.c runtime/hle/bindings.c \
  $(pkg-config --libs sdl3) -lm -o build/test-stick-rest
build/test-stick-rest
```

With `CEUS_STICK_DEADZONE=0` it checks that the values pass unchanged instead. It prints `PASS: sticks at rest`, or one `FAIL` line per check. In the real game, `CEUS_HOST_INPUT="0:lstick:0/1500:999999"` holds the
controller's left stick at that raw value (y up, 32767 is full tilt), like a stick that rests off centre.
