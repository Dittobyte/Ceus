// Output resolution, shared by the Metal and Vulkan backends (each calls output_scale() once per presented frame).
// Render targets the game sizes for the Switch's 1920x1080 screen are allocated at (sx, sy) times their size; the
// image is then drawn into (vx, vy, vw, vh) of the window. Video tab "Internal resolution" (g_settings.res_mode):
//   Match display  render at the window's own pixel size (default)
//   720p           720 lines whatever the display (the Switch's handheld image): the Light profile's choice
//   1x .. 4x       N times the Switch's docked image: 1080 lines x N (wide windows keep their shape: 32:9 at 2x =
//                  7680 x 2160); capped to the GPU's 16384-pixel texture limit. 1x on an integrated GPU: 720 lines,
//                  what the game's own scaler picked there (UHD 770); its scaler is off now (see rt_game_dynres)
//   .75x / .50x / .25x  of Match display (scaled up to the window - with MetalFX on macOS when chosen)
//   Dynamic (Auto) Match display, lowered while frames miss the chosen frame rate and raised as load eases.
//                  The render targets stay allocated at the Match display size (ax, ay) and the frame is drawn into
//                  their top-left part at (sx, sy): no reallocation at a step, so no hitch (each step reallocated
//                  every screen-sized texture before: ~325 ms on an M3 Max, seconds at 4K on Vulkan, issue #100).
// Test overrides: CEUS_SCALE=<f> (render height = 1080 x f), CEUS_WIDE_TEST=<f> (forced shape),
// CEUS_DYN_TEST=<f> (Dynamic pinned at factor f of the allocation: shots at a fixed part), CEUS_DYN_START=<f>
// (Dynamic starts at factor f).
#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "../frame_rate.h"
#include "../hle.h"
#include "../settings.h"
#include "output_scale.h"
#include "pace.h"

extern bool g_za_frame_hook;  // (hle/framepace.c) the game is Pokémon Z-A
extern bool am_handheld(void);  // (services/am.c) the mode the game was told

#define MAX_TEX 16384.0

// The game's own dynamic resolution (tools/patches.py GAME_DYNRES_SITE) is off: the resolution is the one chosen here,
// and only our Dynamic changes it. CEUS_GAME_DYNRES=1 (test): the game lowers its main pass under GPU load again.
int rt_game_dynres(void) {
    static int on = -1;
    if (on < 0) on = getenv("CEUS_GAME_DYNRES") && atoi(getenv("CEUS_GAME_DYNRES"));
    return on;
}

// Auto resolution (ceus.ini: resolution = dynamic): a factor on the Match display scale, from a floor to 1 in 0.1 steps. It
// aims at the chosen frame rate (frame_rate_period_ns: 30, 45 or 60) and never changes that rate: at the floor it stays
// at the floor. What it goes by, in half seconds (docs/auto-resolution.md; tools/test_dynres.py simulates GPUs):
//   down  four half seconds in a row in which frames came late, with the GPU busy for more than DYN_FIT of a frame. So one hitch
//         does nothing, and neither does a long GPU time alone: a GPU that lowers its clock to its load always shows one.
//         Straight to where the GPU time is predicted to fit (it is a full-clock time then: frames came late).
//   up    one step after a while on time. The GPU time never forbids it (see above), it only makes the wait longer. Frames
//         late again within DYN_PROOF: one step back. Every step down doubles the wait and a step up that held halves it, so
//         it does not go up and down in a loop.
//   back  a way down that made the frames no faster is undone (the CPU or the display is the limit: a low clock makes the GPU
//         look busy then too), and the next one waits.
// CEUS_DYN_NO_GPU=1: ignore the GPU times. CEUS_LOG_DYNRES=1: a log line for every half second, not only the steps.
#define DYN_FLOOR_LINES 540.0      // the floor: at least this many render lines (half the Switch's 1080)...
#define DYN_FLOOR_SHARE (1.0 / 3)  // ... and at least this share of the Match display's
#define DYN_STEP 0.1        // the factor's grid (the floor below its first step)
#define DYN_WINDOW 0.5      // s: frames are judged together over this long
#define DYN_LASTING 4       // such windows in a row before anything changes
#define DYN_LATE 1.03       // late: the frames' average interval over this many periods (one of 30 left out)
#define DYN_FIT 0.75        // GPU time that fits, as a share of the frame period
#define DYN_SETTLE 1.0      // s after a change that are not judged (queued frames, the GPU's clock)
#define DYN_PROOF 30.0      // s a step up must hold
#define DYN_WAIT 4.0        // s from a change to a try one step up, at least and at most
#define DYN_WAIT_MAX 64.0
#define DYN_DOUBT 3.0       // times that wait when the GPU time says the step won't fit (1.5 at floor, 1.0 while climbing)
static double g_dyn = 1.0, g_dyn_floor = DYN_FLOOR_SHARE;  // the factor; its floor (set from the window: dyn_set_floor)
static _Atomic bool g_area_changed;
static struct {
    double last, settled_at;           // the last frame; when judging starts again
    double ms, game_ms, win_ms;        // this window's sums
    int n, gpu_n;
    int on_time, late;                 // windows in a row
    double late_ms;                    // the late ones' frames: their time and number
    int late_n;
    double late_gpu_wait, late_disp_wait;  // CPU waits during late windows (from DynSplit)
    int late_split_n;
    double wait, up_at;                // the wait for a step up, and when it is over
    int up_streak;                     // consecutive steps up that have held on time
    bool from_floor;                   // current climb started from the floor
    double proof_at, before_up;        // > 0: a step up is on trial until then; the factor before it
    double down_from, down_from_dt;    // > 0: on a way down since this factor; the frames' interval there
    double down_at, undone_dt;         // the last way down was undone: no other before this, unless frames get slower than then
} g_auto = {.wait = DYN_WAIT};

void output_scale_on_area_change(void) {
    atomic_store_explicit(&g_area_changed, true, memory_order_release);
}

static bool at_floor(void) { return g_dyn <= g_dyn_floor + 1e-6; }
// the grid, the floor below its first step (and no step closer than half a step above the floor)
static double dyn_grid(double f) {
    if (f <= g_dyn_floor + DYN_STEP / 2 - 1e-6) return g_dyn_floor;
    return fmin(1.0, fmax(g_dyn_floor, round(f / DYN_STEP) * DYN_STEP));
}
// the floor for a Match display of `lines` render lines (1 when that is 540 or less)
static void dyn_set_floor(double lines) {
    double f = fmin(1.0, fmax(DYN_FLOOR_SHARE, DYN_FLOOR_LINES / fmax(lines, 1)));
    if (fabs(f - g_dyn_floor) < 1e-9) return;
    g_dyn_floor = f;
    if (g_dyn < f) g_dyn = f;
    else g_dyn = dyn_grid(g_dyn);
}

static void dyn_new_window(void) {
    g_auto.ms = g_auto.game_ms = g_auto.win_ms = 0;
    g_auto.n = g_auto.gpu_n = 0;
}
static void dyn_forget_streaks(void) {
    dyn_new_window();
    g_auto.on_time = g_auto.late = g_auto.late_n = g_auto.late_split_n = 0;
    g_auto.late_ms = g_auto.late_gpu_wait = g_auto.late_disp_wait = 0;
}
// The GPU's load is another one now (the window's size, a setting, a new area): what was learned belongs to the old one.
static void dyn_start_over(double now) {
    dyn_forget_streaks();
    g_auto.wait = DYN_WAIT, g_auto.up_streak = 0, g_auto.from_floor = false;
    g_auto.settled_at = now + DYN_SETTLE, g_auto.up_at = g_auto.settled_at + DYN_WAIT;
    g_auto.proof_at = g_auto.down_from = g_auto.down_at = 0;
}
// The window's size changed (fullscreen <-> windowed, a resize): the factor keeps the render height (to the nearest step),
// so the game's part of the GPU time stays about the same and the picture doesn't change sharpness for a while (issue #205).
static void dyn_window_changed(double now, double from, double to) {
    double prev = g_dyn;
    dyn_set_floor(to);
    g_dyn = dyn_grid(prev * from / to);
    dyn_start_over(now);
    LOG("[dynres] window %.0f -> %.0f lines: %.2f -> %.2f (render height %.0f -> %.0f)\n", from, to, prev, g_dyn, prev * from,
        g_dyn * to);
}

static DynSplit g_split;  // sums since the last decision
static int g_split_n;
void output_scale_note_split(const DynSplit *d) {
    if (g_split_n >= 600) { memset(&g_split, 0, sizeof g_split); g_split_n = 0; }  // (not deciding: Dynamic is off)
    g_split.game += d->game; g_split.win += d->win; g_split.span += d->span; g_split.frames += d->frames;
    g_split.w_slot += d->w_slot; g_split.w_acquire += d->w_acquire; g_split.w_present += d->w_present; g_split.w_other += d->w_other;
    g_split.win_counted = d->win_counted;
    g_split_n++;
}

static double g_sum_ms;  // (Metal) spans summed since the last decision
static int g_sum_n;
void output_scale_note_sum(double ms) {
    if (g_sum_n >= 600) g_sum_ms = 0, g_sum_n = 0;
    g_sum_ms += ms, g_sum_n++;
}

// One window's line: why the factor changed (NULL: it didn't), what was measured, and where the time went.
static void dyn_log(double now, double prev, const char *why, double period, double dt, double G, double W) {
    static int every = -1;
    if (every < 0) every = getenv("CEUS_LOG_DYNRES") != NULL;
    if (why || every) {
        char split[320] = "";
        if (g_split_n) {  // (Vulkan) per frame: GPU by part, and where the CPU waited
            double n = g_split_n, nf = g_split.frames > 0 ? g_split.frames : n;
            snprintf(split, sizeof split, "; per frame: gpu game %.1f + window %.1f%s, span %.1f, gap %.1f ms; cpu waits slot %.1f acquire %.1f "
                     "present %.1f other %.1f ms", g_split.game / n, g_split.win / n, g_split.win_counted ? "" : " (not counted)",
                     g_split.span / nf, g_split.span / nf - (g_split.game + g_split.win) / n, g_split.w_slot / n, g_split.w_acquire / n,
                     g_split.w_present / n, g_split.w_other / n);
        } else if (g_sum_n) snprintf(split, sizeof split, "; spans summed %.1f ms", g_sum_ms / g_sum_n);
        LOG("[dynres] %.2f -> %.2f%s%s (a frame every %.1f ms of %.1f wanted, gpu game %.1f + window %.1f ms, next try up in %.0f s%s)\n",
            prev, g_dyn, why ? ": " : "", why ? why : "", dt, period, G, W, fmax(0, g_auto.up_at - now), split);
    }
    memset(&g_split, 0, sizeof g_split);
    g_split_n = 0, g_sum_ms = 0, g_sum_n = 0;
}

// Four windows in a row late: what to do about it (NULL: nothing). G, W: the last one's GPU times (G < 0: unknown).
static const char *dyn_late(double now, double period, double G, double W) {
    const double dt = g_auto.late_ms / g_auto.late_n;
    bool cpu_or_disp_bound = false;
    if (G >= 0 && g_auto.late_split_n * 2 >= g_auto.late_n) {
        const double gpu_wait = g_auto.late_gpu_wait / g_auto.late_split_n;
        const double disp_wait = g_auto.late_disp_wait / g_auto.late_split_n;
        const double cpu_work = fmax(0.0, dt - gpu_wait - disp_wait);
        // CPU-bound: CPU work alone misses the frame period and exceeds the GPU's time (lowering resolution cannot help).
        // Display-bound: no GPU wait, display wait holds the frame back, and the GPU already fits the target period.
        if (cpu_work > DYN_LATE * period && G + W <= 0.90 * cpu_work && gpu_wait < 1.0)
            cpu_or_disp_bound = true;
        else if (gpu_wait < 1.0 && disp_wait > 0.25 * period && G + W < period)
            cpu_or_disp_bound = true;
    }
    if (at_floor() || cpu_or_disp_bound || (G >= 0 && G + W <= DYN_FIT * period)) {  // nothing lower, CPU/display limited, or GPU has room
        const double from = g_auto.down_from;
        g_auto.down_from = 0;
        if (!from || dt < 0.95 * g_auto.down_from_dt) {
            // Late for another reason than the GPU, and the GPU would fit the next size up as well: go up. Steps up used to
            // need frames on time, so a place the CPU holds at 30-50 FPS kept the lower resolution (and its blur) for as
            // long as the player stayed there, with the GPU idle most of the frame.
            const double r = dyn_grid(g_dyn + DYN_STEP) / g_dyn;
            if (G < 0 || g_dyn >= 1.0 - 1e-6 || G * r * r + W > DYN_FIT * period) return NULL;
            g_dyn = dyn_grid(g_dyn + DYN_STEP);
            return "not the GPU's fault, room for more";
        }
        g_dyn = from;
        g_auto.up_streak = 0, g_auto.from_floor = false;
        g_auto.wait = fmin(g_auto.wait * 2, DYN_WAIT_MAX);
        g_auto.down_at = now + 3.0 * g_auto.wait, g_auto.undone_dt = dt;
        return "a lower resolution was no faster";
    }
    if (g_auto.proof_at > 0) {
        g_auto.proof_at = 0;
        g_auto.up_streak = 0, g_auto.from_floor = false;
        g_dyn = g_auto.before_up;
        g_auto.wait = fmin(g_auto.wait * 2, DYN_WAIT_MAX);
        return "the last step up did not hold";
    }
    if (now < g_auto.down_at && dt < 1.05 * g_auto.undone_dt) return NULL;
    if (!g_auto.down_from) g_auto.down_from = g_dyn, g_auto.down_from_dt = dt;
    g_auto.up_streak = 0, g_auto.from_floor = false;
    g_auto.wait = fmin(g_auto.wait * 2, DYN_WAIT_MAX);
    double fit = g_dyn - DYN_STEP;
    if (G > 0) fit = fmin(fit, floor(g_dyn * sqrt(fmax(0, DYN_FIT * period - W) / G) / DYN_STEP + 1e-6) * DYN_STEP);
    g_dyn = fit;  // (G goes with the area; dyn_update puts it on the grid)
    return "frames late";
}

// On time for a while, below full size: try one step more (NULL: not yet).
static const char *dyn_on_time(double now, double period, double G, double W) {
    double up = dyn_grid(g_dyn + DYN_STEP), r = up / g_dyn;
    bool fits = G >= 0 && G * r * r + W <= DYN_FIT * period;
    // Fast recovery from the floor or after two consecutive clean steps up: shed doubt wait and backoff.
    // When stuck at the floor (wait > 16 after failed probes), keep full DYN_DOUBT so probes stay rare.
    bool climbing = g_auto.up_streak >= 2 || (g_auto.from_floor && g_auto.up_streak >= 1);
    double doubt = (fits || climbing) ? 1.0 : (at_floor() && g_auto.wait <= 16.0) ? 2.0 : DYN_DOUBT;
    if (now < g_auto.up_at + (doubt - 1.0) * g_auto.wait) return NULL;
    if (climbing) g_auto.wait = fmax(DYN_WAIT, g_auto.wait / 2);
    if (g_auto.up_streak == 0) g_auto.from_floor = at_floor();
    g_auto.before_up = g_dyn;
    g_auto.proof_at = now + DYN_PROOF;
    g_auto.up_streak++;
    g_dyn = up;
    return fits ? "room for more" : "trying more";
}

// game_ms: the game's GPU time of the last frame (< 0: unknown); win_ms: the window step's (< 0: unknown / not counted)
static void dyn_update(double now, double game_ms, double win_ms, double lines) {
    static int no_gpu = -1;
    if (no_gpu < 0) no_gpu = getenv("CEUS_DYN_NO_GPU") && atoi(getenv("CEUS_DYN_NO_GPU"));
    static double prev_lines;
    if (prev_lines > 0 && fabs(lines - prev_lines) > 0.5) dyn_window_changed(now, prev_lines, lines);
    prev_lines = lines;
    dyn_set_floor(lines);
    static int start = -1;  // CEUS_DYN_START=<f>: Dynamic starts at factor f (tests: climbing back from the floor)
    if (start < 0) {
        start = 0;
        if (getenv("CEUS_DYN_START")) g_dyn = dyn_grid(fmin(1.0, atof(getenv("CEUS_DYN_START"))));
    }
    if (atomic_exchange_explicit(&g_area_changed, false, memory_order_acq_rel)) {
        double prev = g_dyn;
        g_dyn = 1.0;
        dyn_start_over(now);
        if (prev < 1.0 - 1e-6)
            LOG("[dynres] area changed: %.2f -> 1.00 (starting fresh)\n", prev);
    }
    double dt = g_auto.last > 0 ? (now - g_auto.last) * 1000.0 : 0;
    g_auto.last = now;
    if (dt <= 0 || dt > 250) { dyn_forget_streaks(); return; }  // (loading, a stall: says nothing about the frames to come)
    if (now < g_auto.settled_at) return;
    g_auto.ms += dt, g_auto.n++;
    if (game_ms >= 0 && !no_gpu) g_auto.game_ms += game_ms, g_auto.win_ms += fmax(0, win_ms), g_auto.gpu_n++;
    if (g_auto.ms < DYN_WINDOW * 1000) return;

    const double period = frame_rate_period_ns() / 1e6, avg = g_auto.ms / g_auto.n;
    const bool gpu = g_auto.gpu_n * 2 >= g_auto.n;
    const double G = gpu ? g_auto.game_ms / g_auto.gpu_n : -1, W = gpu ? g_auto.win_ms / g_auto.gpu_n : 0;
    if (avg > DYN_LATE * period) {
        g_auto.on_time = 0, g_auto.late++, g_auto.late_ms += g_auto.ms, g_auto.late_n += g_auto.n;
        if (g_split_n > 0) {
            g_auto.late_gpu_wait += g_split.w_slot + g_split.w_other;
            g_auto.late_disp_wait += g_split.w_acquire + g_split.w_present;
            g_auto.late_split_n += g_split_n;
        }
    } else {
        g_auto.late = g_auto.late_n = g_auto.late_split_n = 0;
        g_auto.late_ms = g_auto.late_gpu_wait = g_auto.late_disp_wait = 0;
        g_auto.on_time++;
    }
    dyn_new_window();

    if (g_auto.proof_at > 0 && now >= g_auto.proof_at) {  // the step up held: the next one sooner
        g_auto.proof_at = 0, g_auto.wait = fmax(DYN_WAIT, g_auto.wait / 2);
        g_auto.up_at = fmin(g_auto.up_at, now);
    }
    const double prev = g_dyn;
    const char *why = NULL;
    if (g_auto.late >= DYN_LASTING) {
        why = dyn_late(now, period, G, W);
        g_auto.up_at = now + g_auto.wait;
        g_auto.late = g_auto.late_n = g_auto.late_split_n = 0;
        g_auto.late_ms = g_auto.late_gpu_wait = g_auto.late_disp_wait = 0;
    } else if (g_auto.on_time >= DYN_LASTING) {
        g_auto.down_from = 0;  // (the way down helped)
        if (g_dyn < 1.0) why = dyn_on_time(now, period, G, W);
    }
    g_dyn = dyn_grid(g_dyn);
    if (why) {
        dyn_forget_streaks();
        g_auto.settled_at = now + DYN_SETTLE, g_auto.up_at = now + g_auto.wait;
    }
    dyn_log(now, prev, why, period, avg, G, W);
}

double output_scale_dynamic_factor(void) { return g_dyn; }

void output_scale_log(unsigned long long frame, double dw, double dh, const OutScale *o) {
    static double psx, psy, pdw, pdh;
    static int nlog;
    extern void pace_hitch(const char *why);  // pace.c: new targets at the new size, a stall
    if (psx && (o->sx != psx || o->sy != psy || dw != pdw || dh != pdh)) pace_hitch("a render scale change");
    if ((o->sx != psx || o->sy != psy || dw != pdw || dh != pdh) && nlog++ < 200)
        LOG("[scale] frame %llu drawable %.0fx%.0f -> render scale %.3fx%.3f (reshape %d)\n", frame, dw, dh, o->sx, o->sy,
            o->shape != 1.0);
    psx = o->sx, psy = o->sy, pdw = dw, pdh = dh;
}

void output_scale(double dw, double dh, bool reshape_allowed, double now, double game_ms, double win_ms, OutScale *o) {
    double fit = fmin(dw / 1920.0, dh / 1080.0);
    static double forced = -1, wide_test = -1;
    if (forced < 0) forced = getenv("CEUS_SCALE") ? atof(getenv("CEUS_SCALE")) : 0;
    if (wide_test < 0) wide_test = getenv("CEUS_WIDE_TEST") ? atof(getenv("CEUS_WIDE_TEST")) : 0;
    double shape = wide_test > 0 ? wide_test : (dw / dh) / (16.0 / 9.0);
    bool reshape = reshape_allowed && fabs(shape - 1.0) > 0.005;
    if (!reshape) shape = 1.0;
    // render height in units of the Switch's 1080 lines
    double h, dyn = 1.0;
    bool hh = g_za_frame_hook && am_handheld();  // (Pokémon Z-A told it runs handheld: its image is 720 lines)
    int mode = g_settings.res_mode;
    // The user changed a setting that changes the GPU's load (the menu, the start screen; Dynamic's own steps are g_dyn,
    // not a setting): what Dynamic and the legacy frame pacer (pace.c) learned belongs to the old load.
    static int p_mode = -1, p_ups, p_aa;
    if (p_mode >= 0) {
        extern void pace_settings_changed(const char *what);
        if (mode != p_mode) pace_settings_changed("resolution");
        else if (g_settings.upscaler != p_ups) pace_settings_changed("upscaler");
        else if (g_settings.antialias != p_aa) pace_settings_changed("anti-aliasing");
        if (mode != p_mode || g_settings.upscaler != p_ups || g_settings.antialias != p_aa) dyn_start_over(now);
    }
    p_mode = mode, p_ups = g_settings.upscaler, p_aa = g_settings.antialias;
    if (forced > 0) h = forced;
    else if (mode >= 1 && mode <= 8) h = mode == 1 && g_gpu_integrated ? 720 / 1080.0 : mode;
    else if (mode == RES_X15) h = 1.5;  // (between 1x and 2x: most of 2x's smoothing for about half its cost)
    else if (mode == RES_720) h = 720 / 1080.0;  // (the Switch's handheld image: Steam Deck, integrated / older GPUs)
    else {
        h = reshape ? dh / 1080.0 : fit;  // Match display
        if (hh) h *= 1080.0 / 720.0;
        if (mode == RES_DYNAMIC) {
            static double pinned = -1;
            if (pinned < 0) pinned = getenv("CEUS_DYN_TEST") ? atof(getenv("CEUS_DYN_TEST")) : 0;
            if (pinned > 0) dyn = pinned;
            else { dyn_update(now, game_ms, win_ms, h * (hh ? 720 : 1080)); dyn = g_dyn; }
        }
        else if (mode == RES_Q75) h *= 0.75;
        else if (mode == RES_Q25) h *= 0.25;
        else if (mode == RES_Q50) h *= 0.5;
    }
    h = fmax(h, 0.1);  // (.25x of a small window)
    // The game sizes its render targets for the screen of the mode it was told (handheld: 1280x720, else 1920x1080), and
    // sx/sy are relative to that size. A fixed N x means N times the game's own image; only "match the display" and dynamic
    // resolution come from the window in units of the docked 1080 lines and need 1080/720 for a handheld game.
    double base_w = hh ? 1280.0 : 1920.0, base_h = hh ? 720.0 : 1080.0;
    double ax = h * shape, ay = h;
    double cap = fmin(MAX_TEX / (base_w * ax), MAX_TEX / (base_h * ay));
    if (cap < 1.0) { ax *= cap; ay *= cap; }
    o->ax = ax; o->ay = ay;
    o->sx = ax * dyn; o->sy = ay * dyn; o->shape = shape;
    // where the image goes in the window: fills it when reshaped, else a fitted 16:9 box
    if (reshape) { o->vw = dw; o->vh = dh; }
    else { o->vw = 1920.0 * fit; o->vh = 1080.0 * fit; }
    if (wide_test > 0) {
        double f2 = fmin(dw / (1920.0 * wide_test), dh / 1080.0);
        o->vw = 1920.0 * wide_test * f2; o->vh = 1080.0 * f2;
    }
    // On whole pixels: the image is as many pixels large as its render targets (textures.c rounds their size too), so at
    // Match display each of its pixels lands on one of the window's. A box at 46.6 pixels, 1266.75 high (Original 16:9 in
    // a 2252x1360 window) put each between two lines instead, and the linear sampler blurred the whole picture.
    o->vw = fmax(1, round(o->vw)); o->vh = fmax(1, round(o->vh));
    o->vx = floor((dw - o->vw) / 2); o->vy = floor((dh - o->vh) / 2);
    o->lines = o->vh > 0 ? base_h * o->sy / o->vh : 1;
}
