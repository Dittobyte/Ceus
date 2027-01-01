# On-screen keyboard

With a controller, Ceus brings up its own keyboard wherever text is asked for: the game's name entry, and every text field in the F1 menu. It is laid out like a real keyboard, and each special key shows the controller button that presses it, in the words of the pad in use (Xbox, PlayStation or Nintendo).

![The keyboard with an Xbox pad, choosing an accented E](screenshots/keyboard.jpg)

## Buttons

| Button (Xbox) | What it does |
| --- | --- |
| D-pad / left stick | Move. Past an edge, the cursor comes back in on the other side |
| A | Type the key. **Held on a letter:** choose one of its accented forms with left / right, and let go |
| X | Backspace (held: keeps deleting) |
| Y | Space |
| LT | Shift while held. A short tap makes one capital |
| Left stick click | Caps lock. Letters only, as on a real keyboard |
| LB / RB | Move the text cursor |
| RT or Menu | Enter |
| B | Cancel. While choosing an accented form: back to the plain letter |

These are the positions on an Xbox pad. A and B follow **Confirm button** in the F1 menu's Controls tab.

- In the name entry, each word starts with a capital by itself.
- **Clear** empties the text and **Undo** takes back the last changes, Clear included.
- The mouse works on the keys. In the name entry, pressing a key on a real keyboard switches to typing directly.
- Accented forms are the Latin-1 ones, which the keyboard's font and the game's both have. Other scripts need a real keyboard.
- The counter turns gold when the text is full, and red for a moment when a character no longer fits. The limit is the game's own, counted in UTF-16 units as on the console.

## For developers

`runtime/ui/osk.mm` holds the keys (`osk_keys`), shared by the name entry (`menu.mm`, called from `runtime/hle/swkbd.c`) and the menu's text fields (`ui_input_text`).

`python tools/test_osk.py` presses the buttons through ImGui and checks the text, without a window or game files. It needs clang++ (or `CXX`) and SDL3's headers: a Linux build's are found by themselves, otherwise pass `CXXFLAGS=-I<include folder>`.

`CEUS_KBD_INPUT` drives the name entry in the real game. The game's frames stand still while it is up, so `CEUS_HOST_INPUT` does not reach it. Entries are `tick:device:name:length`, separated by commas, and ticks (about 60 a second) count from when the keyboard opened:

```bash
CEUS_INPUT=@script.txt CEUS_KBD_INPUT="30:sdlpad:dpad_up:4,60:sdlpad:east:4,90:sdlpad:west:4,120:type:Rei,180:sdlkey:Return:4" ceus --play
```

- Devices: `sdlpad` (button names as in `ceus.ini`, with `ltrigger` and `rtrigger`), `sdlkey` (an SDL key name), `type` (text) and `mouse` (`<dx>/<dy>` or `click`). The length is 4 ticks when left out.
- The first controller press only switches from typing to the keys.
- Which of `south` and `east` is A depends on the **Confirm button** and **Button prompts** settings.
- The log shows each entry as it runs, and the result as `[swkbd] name entry (...): entered "..."`.

`CEUS_KBD_AUTO=<text>` still answers the name entry at once.
