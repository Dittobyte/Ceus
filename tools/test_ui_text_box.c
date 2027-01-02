// Which draws count as layout text and stay in the 16:9 box (runtime/hle/widescreen_ui.h).
//   clang -std=gnu11 -Wall -Wextra -Werror -Iruntime/hle tools/test_ui_text_box.c -lm -o build/test_ui_text_box && build/test_ui_text_box
#include <stdio.h>
#include <string.h>
#include "widescreen_ui.h"

static int bad;
static void check(const char *what, const float *m, uint64_t size, bool want) {
    if (ui_text_draw(m, size) != want) printf("FAIL: %s is %staken for text\n", what, want ? "not " : ""), bad++;
}
// a text at x, y of the layout (centre origin), turned and scaled, as the font renderer's matrix
static const float *text(float x, float y, float deg, float scale_x, float scale_y) {
    static float m[32];
    float a = deg * 3.14159265f / 180, c = cosf(a), s = sinf(a);
    memset(m, 0, sizeof m);
    m[0] = c * scale_x / 960, m[1] = -s * scale_y / 960, m[3] = x / 960;
    m[4] = -s * scale_x / 540, m[5] = -c * scale_y / 540, m[7] = y / 540;
    m[10] = 1, m[15] = 1;
    return m;
}
int main(void) {
    check("a straight label", text(237, -311, 0, 1, 1), 128, true);
    check("the label on the Pokedex's tilted tag", text(494, -259, 1.2f, 1, 1), 128, true);
    for (int d = -180; d <= 180; d += 5)
        for (int k = 1; k <= 30; k++) check("a tilted label", text(100, 50, d, k / 10.0f, k / 10.0f), 128, true);
    check("a mirrored icon", text(-300, 0, 0, -1, 1), 128, true);
    check("a mirrored tilted icon", text(-300, 0, 20, -1, 1), 128, true);
    check("a picture over the whole target", text(0, 0, 0, 960, 540), 128, false);
    check("another kind of draw", text(0, 0, 0, 1, 1), 560, false);
    float m[32];
    memcpy(m, text(0, 0, 10, 1, 1), sizeof m), m[14] = 1, m[15] = 0;
    check("a 3D perspective", m, 128, false);
    memcpy(m, text(0, 0, 0, 1, 1), sizeof m), m[2] = 0.001f, m[9] = 0.3f;
    check("something turned in depth", m, 128, false);
    memcpy(m, text(0, 0, 0, 1, 1), sizeof m), m[1] = m[0], m[4] = m[5];
    check("a plane seen edge-on", m, 128, false);
    // as the game drew them while the Pokedex's pages turned
    check("a label of a turning page", (const float[32]){0.0009124f, 1.025e-05f, 0, -0.2951f, 1.597e-05f, -0.001852f, 0, 0.1935f,
                                                         0, 0, -0.00125f, 0.001125f, 0, 0, 0, 1}, 128, true);
    check("a label of a turned page", (const float[32]){0.0007985f, 5.367e-05f, 0, -0.3255f, 8.917e-05f, -0.001849f, 0, -0.4455f,
                                                        0, 0, -0.00125f, 0.001125f, 0, 0, 0, 1}, 128, true);
    puts(bad ? "FAILED" : "layout text: ok");
    return bad != 0;
}
