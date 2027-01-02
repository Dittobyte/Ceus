// Where the game's image goes in the window (runtime/nvn/output_scale.c). Build + run: tools/test_output_rect.py.
// At Match display every pixel of the image must land on one pixel of the window: the box starts and ends on whole
// pixels and is as large as the render targets, whose size textures.c rounds (lroundf). Anything else goes through the
// linear sampler between pixels and blurs the whole picture (Original 16:9 in a 2252x1360 window: 46.6 pixels down).
#include <math.h>
#include <stdint.h>
#include <stdio.h>

#include "../runtime/settings.h"
#include "../runtime/nvn/output_scale.h"

Settings g_settings = {.res_mode = RES_MATCH};
bool g_gpu_integrated, g_za_frame_hook;
int g_game_is_la = 1;
bool am_handheld(void) { return false; }
void pace_hitch(const char *why) { (void)why; }
void pace_settings_changed(const char *what) { (void)what; }
uint64_t frame_rate_period_ns(void) { return 16666667ull; }

static int whole(double v) { return v == floor(v); }

int main(void) {
    int bad = 0, n = 0;
    for (int w = 640; w <= 3840; w += 1)
        for (int h = 360; h <= 2160; h += 7)
            for (int reshape = 0; reshape < 2; reshape++) {
                OutScale o;
                output_scale(w, h, reshape, 0, -1, -1, &o);
                long tw = lroundf(1920 * (float)o.ax), th = lroundf(1080 * (float)o.ay);
                int ok = whole(o.vx) && whole(o.vy) && whole(o.vw) && whole(o.vh) && o.vx >= 0 && o.vy >= 0 &&
                         o.vx + o.vw <= w && o.vy + o.vh <= h && labs(tw - (long)o.vw) == 0 && labs(th - (long)o.vh) == 0;
                // centred to the pixel, and still the picture's shape
                ok = ok && fabs((w - o.vw) - 2 * o.vx) <= 1 && fabs((h - o.vh) - 2 * o.vy) <= 1;
                if (!reshape) ok = ok && fabs(o.vw - o.vh * 16 / 9) <= 1.5;
                n++;
                if (!ok && bad++ < 5)
                    printf("FAIL %dx%d %s: image %ldx%ld drawn at %.3f,%.3f %.3fx%.3f\n", w, h,
                           reshape ? "unlocked" : "16:9", tw, th, o.vx, o.vy, o.vw, o.vh);
            }
    printf("%d of %d window sizes: the image on whole pixels\n", n - bad, n);
    return bad != 0;
}
