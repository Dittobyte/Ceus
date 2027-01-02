// Is this draw a text of the game's layouts? (runtime/hle/widescreen.c widescreen_ui_boxed; test: tools/test_ui_text_box.c)
#pragma once
#include <math.h>
#include <stdbool.h>
#include <stdint.h>

// The font renderer's 128-byte vertex uniforms: their first 16 floats are the layout's projection and the text's place
// in one matrix (rows, y down: scale / 960, -scale / 540, the translation in the last column).
static inline bool ui_text_draw(const float *u, uint64_t size) {
    if (!u || size != 128) return false;
    if (u[12] != 0 || u[13] != 0 || u[14] != 0 || u[15] != 1) return false;  // (affine: no 3D view-projection)
    if (u[2] != 0 || u[6] != 0 || u[8] != 0 || u[9] != 0) return false;      // (flat)
    // Its x and y axes in the 1920x1080 layout's units: of a text's size (a picture's quad is 960 times larger), and not
    // on one line. Turned, squeezed and skewed are all fine - a label on a tilted tag is HUD like the tag, and so are
    // the labels of a page being turned. Only straight text with one scale was taken for it, so those were stretched
    // with the window, away from what they label: "Tasks with unreported data" half off the Pokedex's yellow tag in a
    // 16:10 window, all the way off at 21:9. Either sign: a mirrored icon - the ride selector's left arrow is its right
    // one flipped - is HUD too (it was left out of the box, a lone arrow at the window's right edge at 32:9, test of
    // 2026-11-12).
    float ax = u[0] * 960, bx = u[1] * 960, ay = u[4] * 540, by = u[5] * 540;
    float sx = hypotf(ax, bx), sy = hypotf(ay, by);
    return sx > 0.01f && sx < 20 && sy > 0.01f && sy < 20 && fabsf(ax * by - bx * ay) > 0.05f * sx * sy;
}
