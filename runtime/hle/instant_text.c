// Instant text (Game tab, instant_text): a message's whole page is there at once. The game has the speed for it but no
// way to choose it: its speed tables (main 0x3789380 letters per step, 0x37894b0 steps between) are Slow 1/1, Normal
// 1/0, Fast 3/0 (or 2, 2 and 4 letters from the table at 0x378a3d0) and a fourth entry, 255/0. We give a message that fourth entry at every step instead of saving it as
// the game's Text Speed: nothing of ours gets into the save, and switching off works in the middle of a message,
// because the step itself ends by putting the message's own speed back (from 0xa5 / 0xa6, which we leave alone).
//
// One hook is enough: every message with a speed is this one class (its constructor has the base class's only call), and
// this is its step, once per game tick. Pages still wait for A, and pauses written into a text stay (0x188).
//
// CEUS_INSTANT_TEXT=1 / 0: on or off whatever the setting says (tests).
#include <stdlib.h>
#include "../hook.h"
#include "../settings.h"

#define TEXT_STEP (MAIN_BASE + 0xfbfbd0ull)  // (message)
enum { TEXT_WAIT = 0x9d, TEXT_LETTERS = 0xa4, TEXT_SIZE = 0x1f8 };
// Not a rounder number: with A or B held the game doubles it in one byte, so 128 would become 0 and the text stand still
enum { ALL_LETTERS = 255 };

static bool wanted(void) {
    static int forced = -2;  // (-1: the setting decides)
    if (forced == -2) { const char *e = getenv("CEUS_INSTANT_TEXT"); forced = e && *e ? atoi(e) != 0 : -1; }
    return forced >= 0 ? forced : settings_instant_text();
}

GAME_HOOK(instant_text_step, TEXT_STEP) {
    uint64_t text = c->x[0];
    if (wanted() && text >= GUEST_LO && text <= GUEST_HI - TEXT_SIZE) ST8(text + TEXT_WAIT, 0), ST8(text + TEXT_LETTERS, ALL_LETTERS);
    __attribute__((musttail)) return instant_text_step_original(c);
}

bool instant_text_available(void) { return instant_text_step_original != NULL; }
