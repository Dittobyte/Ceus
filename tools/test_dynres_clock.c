// Auto resolution (runtime/nvn/output_scale.c) against a GPU whose clock follows its load, in the loop that shows the frames.
// Build + run: tools/test_dynres.py. Every case runs in its own process (the controller's state is static).
// The GPU: a frame is work (million cycles) = fixed + scaled f^2 at factor f, done at the clock of the moment. The clock
// aims at 70% busy, between a least and a most, and follows with a delay - as the handheld measured on 2027-01-01 (800 MHz: 17.6
// ms at full size; 60 held at 800-1000 MHz and 69% busy). Its most and its delay are not known, so the cases try several.
// The loop: 30 world ticks a second, and 0, 1 (60) or every second time 1 (45) in-between frame. One that would start within 8
// ms of the next tick is left out (as runtime/frame_rate.c does; copied here, its hook needs the game). Two frames are in flight.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../runtime/settings.h"
#include "../runtime/nvn/output_scale.h"

Settings g_settings = {.res_mode = RES_DYNAMIC};
bool g_gpu_integrated = true, g_za_frame_hook = true;
int g_game_is_la;
bool am_handheld(void) { return false; }
void pace_hitch(const char *why) { (void)why; }
void pace_settings_changed(const char *what) { (void)what; }
static int g_rate;
uint64_t frame_rate_period_ns(void) { return 1000000000ull / g_rate; }

typedef struct {
    const char *name;
    int rate;
    double fixed, scaled;              // million cycles
    double least, most, delay;         // MHz, MHz, s
    double heavy, heavy_at, heavy_to;  // the work x heavy between those times (s)
    double hitch_at, hitch_ms;         // one CPU stall
    double cpu_ms;                     // the CPU's work per frame (0: 6)
    double cap;                        // > 0: the display shows at most this many frames a second
    double secs;
    double f_min, f_max, fps_min;      // expected in the last 60 s
    double full;                       // > 0: the share of the whole run that must be at full size
    int changes;                       // ... and at most this many changes in the whole run
    double area_at;                    // > 0: simulate an area change (output_scale_on_area_change) at this time (s)
    bool no_split;                     // true: omit DynSplit (Metal / no CPU wait metrics fallback)
} Case;
#define HANDHELD 4.0, 10.1
static const Case cases[] = {
    {"handheld, 60: native size and 60", 60, HANDHELD, 800, 1600, .1, .secs = 180, .f_min = 1, .f_max = 1, .fps_min = 59.5, .changes = 0},
    {"handheld, 60, a slow clock (1 s)", 60, HANDHELD, 800, 1600, 1, .secs = 180, .f_min = 1, .f_max = 1, .fps_min = 59.5, .changes = 0},
    {"handheld, 60, a clock of 1000 MHz at most", 60, HANDHELD, 800, 1000, .1, .secs = 180, .f_min = 1, .f_max = 1, .fps_min = 59.5, .changes = 0},
    {"handheld, 60, stuck at 800 MHz: the highest size that holds 60", 60, HANDHELD, 800, 800, .1, .secs = 300, .f_min = .8, .f_max = 1, .fps_min = 59, .changes = 14},
    {"handheld, 45", 45, HANDHELD, 800, 1600, .1, .secs = 180, .f_min = 1, .f_max = 1, .fps_min = 44.5, .changes = 0},
    {"handheld, 30", 30, HANDHELD, 800, 1600, .1, .secs = 180, .f_min = 1, .f_max = 1, .fps_min = 29.8, .changes = 0},
    {"one hitch of 200 ms, 60", 60, HANDHELD, 800, 1600, .1, .hitch_at = 60, .hitch_ms = 200, .secs = 120, .f_min = 1, .f_max = 1, .fps_min = 59, .changes = 0},
    {"one stall of 900 ms, 60", 60, HANDHELD, 800, 1600, .1, .hitch_at = 60, .hitch_ms = 900, .secs = 180, .f_min = 1, .f_max = 1, .fps_min = 59, .changes = 0},
    {"one hitch of 200 ms, 45", 45, HANDHELD, 800, 1600, .1, .hitch_at = 60, .hitch_ms = 200, .secs = 120, .f_min = 1, .f_max = 1, .fps_min = 44, .changes = 0},
    {"heavy for 60 s, then light again, 60", 60, HANDHELD, 800, 1200, .1, 2, 30, 90, .secs = 260, .f_min = 1, .f_max = 1, .fps_min = 59.5, .changes = 16},
    {"so heavy for 60 s that it is at the floor, then light again, 60", 60, HANDHELD, 800, 1200, .1, 4, 30, 90, .secs = 400, .f_min = 1, .f_max = 1, .fps_min = 59.5, .full = .72, .changes = 16},
    {"heavy for 60 s, then light again, 60, a slow clock", 60, HANDHELD, 800, 1200, 1, 2, 30, 90, .secs = 260, .f_min = 1, .f_max = 1, .fps_min = 59.5, .changes = 16},
    {"heavy for 60 s, then light again, 45", 45, HANDHELD, 800, 1000, .1, 2, 30, 90, .secs = 260, .f_min = 1, .f_max = 1, .fps_min = 44.5, .changes = 16},
    {"heavy for 60 s, then light again, 30", 30, HANDHELD, 800, 1000, .1, 3, 30, 90, .secs = 260, .f_min = 1, .f_max = 1, .fps_min = 29.8, .changes = 16},
    {"much too heavy, 60: stays at the floor, the rate is never lowered", 60, 20, 30, 800, 1200, .1, .secs = 180, .f_min = .45, .f_max = .451, .fps_min = 42, .changes = 4},
    {"much too heavy, 45: stays at the floor", 45, 22, 30, 800, 1000, .1, .secs = 180, .f_min = .45, .f_max = .451, .fps_min = 33, .changes = 4},
    {"fixed clock, 20 ms at full size, 60", 60, 2, 18, 1000, 1000, .1, .secs = 400, .f_min = .7, .f_max = .9, .fps_min = 58.5, .changes = 16},
    {"fixed clock, 17.2 ms at full size, 60", 60, 2, 15.2, 1000, 1000, .1, .secs = 400, .f_min = .8, .f_max = 1, .fps_min = 58.5, .changes = 16},
    {"a slow CPU (21 ms a frame), a fast GPU, 60: full size", 60, 2, 4, 800, 1600, .1, .cpu_ms = 21, .secs = 180, .f_min = 1, .f_max = 1, .fps_min = 40, .changes = 0},
    {"handheld with a slow CPU (21 ms a frame), 60: full size without probing", 60, HANDHELD, 800, 1600, .1, .cpu_ms = 21, .secs = 400, .f_min = 1, .f_max = 1, .fps_min = 40, .changes = 0, .full = .999},
    {"handheld with a slow CPU (28 ms a frame), 60: full size without probing", 60, HANDHELD, 800, 1600, .1, .cpu_ms = 28, .secs = 400, .f_min = 1, .f_max = 1, .fps_min = 29, .changes = 0, .full = .999},
    {"handheld with a slow CPU (25 ms a frame), 45: full size without probing", 45, HANDHELD, 800, 1600, .1, .cpu_ms = 25, .secs = 400, .f_min = 1, .f_max = 1, .fps_min = 35, .changes = 0, .full = .999},
    {"handheld with a slow CPU, then four times the GPU work from 30 s: lower at once", 60, HANDHELD, 800, 1200, .1, 4, 30, 90, .cpu_ms = 21, .secs = 91, .f_min = .45, .f_max = 1, .fps_min = 38, .changes = 2},
    {"handheld on a display of 45 Hz, 60: full size without probing", 60, HANDHELD, 800, 1600, .1, .cap = 45, .secs = 400, .f_min = 1, .f_max = 1, .fps_min = 40, .changes = 0, .full = .999},
    {"handheld with a slow CPU (21 ms), no DynSplit fallback, 60: full size", 60, HANDHELD, 800, 1600, .1, .cpu_ms = 21, .secs = 400, .f_min = .45, .f_max = 1, .fps_min = 40, .changes = 12, .full = .85, .no_split = true},
    {"area change after floor drop into light area, 60: instant reset to 1.00", 60, HANDHELD, 800, 1200, .1, 4, 10, 50, .secs = 120, .f_min = 1, .f_max = 1, .fps_min = 59.5, .full = .65, .changes = 2, .area_at = 50},
    {"area change after floor drop into another heavy area, 60: resets and re-adapts", 60, HANDHELD, 800, 1200, .1, 4, 10, 120, .secs = 120, .f_min = .45, .f_max = .451, .fps_min = 48, .changes = 4, .area_at = 50},
    {"Legolas-like 45 FPS burst to floor then recovery", 45, 5.0, 16.0, 900, 1400, .15, 4.0, 20, 60, .secs = 180, .f_min = 1, .f_max = 1, .fps_min = 44.5, .full = .55, .changes = 10},
};

int main(int argc, char **argv) {
    int count = sizeof cases / sizeof *cases;
    if (argc < 2) { printf("%d\n", count); return 0; }
    const Case *c = &cases[atoi(argv[1])];
    g_rate = c->rate;
    const double tick = 1000 / 30.0, period = 1000.0 / c->rate, cpu_ms = c->cpu_ms ? c->cpu_ms : 6;
    double now = 1000, due = 0, pace = 0, clock = c->least, busy = 0, clock_at = now, gpu_free = 0;
    double done[2] = {0}, gpu_ms = -1, f = 1, f_lo = 1, f_hi = 0;
    bool want_inter = false;
    int ticks = 0, frames = 0, changes = 0;
    double shown = 0, full_ms = 0, before = now;
    bool hitched = false, area_done = false;
    double end = 1000 + c->secs * 1000, last_from = end - 60000;
    printf("%s\n  0s 1.00", c->name);
    for (int n = 0; now < end; n++) {
        // which frame: a tick, or an in-between one unless the next tick is too near
        bool inter = false;
        if (want_inter) {
            if (now + 8 >= due) now = fmax(now, due);
            else inter = true;
        }
        if (inter) want_inter = false;
        else {
            want_inter = c->rate == 60 || (c->rate == 45 && ++ticks % 2);
            due = !due || now > due + 10 || now + 2 < due ? now + tick : due + tick;
        }
        // the CPU's part, then the frame slot: the GPU must be done with the frame before the last
        now += cpu_ms;
        if (c->hitch_at && !hitched && now > 1000 + c->hitch_at * 1000) hitched = true, now += c->hitch_ms;
        double t_before_gpu = now;
        now = fmax(now, done[n & 1]);
        double w_slot = now - t_before_gpu;
        double t_before_disp = now;
        if (c->cap) now = fmax(now, shown + 1000 / c->cap), shown = now;
        double w_disp = now - t_before_disp;
        // the presentation clock. 45: the two frames of a pair are 22.2 ms apart, as three in two ticks
        if (pace > now && pace - now <= period) now = pace;
        else pace = now;
        pace += period;
        if (f > .999) full_ms += now - before;
        before = now;
        if (c->area_at && !area_done && now >= 1000 + c->area_at * 1000) {
            area_done = true;
            output_scale_on_area_change();
        }
        if (!c->no_split && gpu_ms >= 0) {
            DynSplit ds = {.game = gpu_ms, .win = 0, .span = gpu_ms, .frames = 1,
                           .w_slot = w_slot, .w_acquire = w_disp, .w_present = 0, .w_other = 0, .win_counted = true};
            output_scale_note_split(&ds);
        }
        // the GPU
        OutScale o;
        output_scale(1920, 1200 * .9999, true, now / 1000, gpu_ms, gpu_ms < 0 ? -1 : 0, &o);
        double nf = output_scale_dynamic_factor();
        if (nf != f) printf(" | %.0fs %.2f", now / 1000 - 1, nf), changes++, f = nf;
        double s = now / 1000 - 1, load = c->heavy && s > c->heavy_at && s < c->heavy_to ? c->heavy : 1;
        gpu_ms = (c->fixed + c->scaled * f * f) * load * (1 + .03 * sin(s / 3)) / clock * 1000;
        double start = fmax(now, gpu_free);
        gpu_free = done[n & 1] = start + gpu_ms;
        busy += gpu_ms;
        if (now - clock_at >= 50) {  // the clock follows the load
            double span = now - clock_at, want = clock * fmin(1, busy / span) / .7;
            want = fmin(c->most, fmax(c->least, want));
            clock += (want - clock) * (1 - exp(-span / 1000 / c->delay));
            busy = 0, clock_at = now;
        }
        if (now > last_from) frames++, f_lo = fmin(f_lo, f), f_hi = fmax(f_hi, f);
    }
    double fps = frames / 60.0;
    bool ok = f_lo >= c->f_min - 1e-6 && f_hi <= c->f_max + 1e-6 && fps >= c->fps_min && changes <= c->changes &&
              full_ms >= c->full * c->secs * 1000;
    printf("\n  %s: last 60 s %.1f fps at %.2f-%.2f, %d changes, full size %.0f%% of the run, GPU at %.0f MHz\n\n",
           ok ? "ok" : "FAILED", fps, f_lo, f_hi, changes, full_ms / c->secs / 10, clock);
    return !ok;
}
