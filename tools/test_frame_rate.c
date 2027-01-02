// The frame rate modes (runtime/frame_rate.c) on a small stand-in for the game with a simulated clock: no game files, no
// window, no waiting. The real hooks run, one picture after the other, with the remaster's clock behind them.
// Build + run: tools/test_pace.py. One mode per process: test_frame_rate 30|45|60 [trace].
// trace prints every value of an uneven run, so that two versions of the code can be compared with diff.
#include <stdlib.h>
#include "../runtime/frame_rate.c"
#include "../runtime/remaster/remaster.h"
#ifdef _WIN32
#include <windows.h>
#undef NEAR
#else
#include <sys/mman.h>
#endif

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%d fps, line %d, picture %llu: %s\n", fps, __LINE__, (unsigned long long)presents, #x); exit(1); } } while (0)
#define NEAR(a, b, e) CHECK(fabs((double)(a) - (double)(b)) <= (e))

static int fps;
static uint64_t now = 1000000000ull, presents;

// ---- what the runtime gives
Settings g_settings;
__thread uint64_t g_blocked_ns;
_Atomic uint64_t g_game_time_ns, g_game_frames, g_fg_presents;
uint64_t plat_now_ns(void) { return now; }
void plat_sleep_until_ns(uint64_t t) { if (t > now) now = t; }
void settings_load(void) {}
const char *settings_res_name(int mode) { (void)mode; return "test"; }
uint64_t renderer_present_count(void) { return presents; }
uint64_t renderer_exec_frame(void) { return presents; }
bool input_live_shot_pending(uint64_t frame) { (void)frame; return false; }
bool input_rstick_newer(float *x, float *y) { *x = *y = 0; return false; }
void *hle_alloc(uint64_t size) { return calloc(1, size); }
const GameLibTables *gamelib_tables(void) { static const GameLibTables g = {.id = "test-AEE8F150DDA1B5A8"}; return &g; }
bool remaster_on(const char *part) { return !strcmp(part, "water"); }
void remaster_tree_select(int id) { (void)id; }
void remaster_trees_set_weather(int weather) { (void)weather; }
static int area_changes;
void output_scale_on_area_change(void) { area_changes++; }

// ---- the game: each function is found by its address and can be hooked
static struct { uint64_t addr; GuestFn fn; } game[64];
static void nothing(Cpu *c) { (void)c; }
static GuestFn *game_fn(uint64_t addr) {
    int i = 0;
    while (game[i].addr && game[i].addr != addr) i++;
    if (!game[i].addr) game[i].addr = addr, game[i].fn = nothing;
    return &game[i].fn;
}
bool game_hook(uint64_t addr, GameHookFn fn, GuestFn *original, const char *name) {
    (void)name;
    GuestFn *f = game_fn(addr);
    *original = *f, *f = fn;
    return true;
}
static void run(uint64_t offset, uint64_t x0, uint64_t x1) {
    static Cpu c;
    c.x[0] = x0, c.x[1] = x1;
    (*game_fn(MAIN_BASE + offset))(&c);
}

#define AT(n)      (MAIN_BASE + 0x4300000 + (n) * 0x1000ull)  // room for the game's objects
#define VT_PARAM   AT(0)
#define PARAM      AT(1)
#define PARAM_GET  AT(2)
#define PARAM_SET  AT(3)
#define CLOCK      AT(4)
#define CTX        AT(5)
#define SKY        AT(6)
#define SKY_BUF    AT(7)
#define NOISE      AT(8)
#define RENDERER   AT(9)
#define VIEWS      AT(10)
#define VIEW       AT(11)
#define CAMERA     AT(12)
#define MESH       AT(13)
#define EMITTER    AT(14)
#define RETICLE    AT(15)  // the capture reticle's view, its two parts and their panes
#define STACK      AT(16)  // (of main+1e2c388)

static struct {
    float water, flash_up, flash_down, noise_delay, noise_return;
    double effects, layouts;
    uint32_t flash_hold;
    uint64_t gpu;
} seen;

void guest_call(Cpu *c, uint64_t addr) { (void)c; (void)addr; }
uint64_t game_call(Cpu *c, uint64_t addr, const uint64_t *args, int n) {
    (void)c, (void)n;
    if (addr == MAIN_BASE + FN_VIEW_FIND) return VIEW;
    float *value = (float *)(uintptr_t)args[2];
    if (addr == PARAM_GET) *value = seen.water;
    else if (addr == PARAM_SET) seen.water = *value;
    return 1;
}
static void main_scene(Cpu *c) { (void)c; seen.water += 1.0f / 30.0f; }
static void turn(uint32_t at, float step) {
    float v = ld_f32(SKY_BUF + at) + step;
    st_f32(SKY_BUF + at, v >= 1 ? v - 1 : v);
}
static void sky(Cpu *c) { (void)c; turn(0x5dc, 1 / 300.f), turn(0x64c, 1 / 900.f); }
static void light(Cpu *c) { (void)c; st_f32(SKY_BUF + 0x7c4, 0.05f); }
static void post(Cpu *c) {
    (void)c;
    seen.flash_up = ld_f32(MAIN_BASE + G_FLASH_UP), seen.flash_down = ld_f32(MAIN_BASE + G_FLASH_DOWN);
    seen.flash_hold = LD32(MAIN_BASE + G_FLASH_HOLD);
}
static void noise(Cpu *c) { (void)c; seen.noise_delay = ld_f32(NOISE + 0xf0), seen.noise_return = ld_f32(NOISE + 0xf8); }
static void dynres(Cpu *c) { (void)c; seen.gpu = LD64(RENDERER + 0x158); }
static double slot1(Cpu *c) { return (double)(int64_t)LD64(LD64(c->x[1]) + 0x20); }
static void layouts(Cpu *c) { seen.layouts += (float)(slot1(c) / 33333333.0); }
static void effects(Cpu *c) {  // (2b90024..2b9004c: cut to whole 60ths, then the effect's own speed, here 1.5)
    float step = 1.5f * (float)(int)(slot1(c) / 16666666.0);
    uint32_t bits;
    memcpy(&bits, &step, 4);
    c->v[0] = bits;
    (*game_fn(MAIN_BASE + 0x1837d0))(c);
}
static void effects_calc(Cpu *c) {
    uint32_t bits = (uint32_t)c->v[0];
    float step;
    memcpy(&step, &bits, 4);
    seen.effects += step;
}

// The capture reticle: each tick the game projects the target with the camera it has then (1732ce8) and gives the point
// to the two parts of the reticle (247e4dc, 247e530).
#define PANE(part) (RETICLE + 0x900 + (part) * 0x100)
static void world_to_screen(Cpu *c) {
    const float *w = (const float *)(uintptr_t)c->x[0];
    float x, y, at[2];
    CHECK(hud_smooth_project((const float *)(VIEW + 0x50), (const float *)(VIEW + 0x90), w, 0, 0, false, 0, 0, &x, &y));
    at[0] = x + 960, at[1] = 540 - y;
    uint64_t bits;
    memcpy(&bits, at, 8);
    c->v[0] = bits;
}
static void place(Cpu *c, uint32_t part) {
    const uint64_t pane = LD64(LD64(c->x[0] + part) + 0x18);
    st_f32(pane + 0x30, ld_f32(c->x[1]) - 960), st_f32(pane + 0x34, 540 - ld_f32(c->x[1] + 4));
}
static void reticle_pos(Cpu *c) { place(c, 0x5b0); }
static void reticle_lv_pos(Cpu *c) { place(c, 0x5d0); }
static void reticle_boot(void) {
    for (int i = 0; i < 2; i++) ST64(RETICLE + 0x5b0 + i * 0x20, RETICLE + 0x700 + i * 0x80), ST64(RETICLE + 0x718 + i * 0x80, PANE(i));
    const float P[16] = {1, 0, 0, 0, 0, 1.7f, 0, 0, 0, 0, -1, -1, 0, 0, -0.1f, 0};
    memcpy((void *)(VIEW + 0x90), P, sizeof P);
    *game_fn(MAIN_BASE + FN_WORLD_TO_SCREEN) = world_to_screen;
    *game_fn(MAIN_BASE + FN_RETICLE_POS) = reticle_pos, *game_fn(MAIN_BASE + FN_RETICLE_LV_POS) = reticle_lv_pos;
}
static void target(uint64_t id, const float pos[3]) {  // (in a tick)
    static Cpu c;
    ST64(STACK + 0x28, id), memcpy((void *)(STACK + 0x30), pos, 12);
    c.x[0] = STACK + 0x30;
    (*game_fn(MAIN_BASE + FN_WORLD_TO_SCREEN))(&c);
    ST64(STACK + 0x100, (uint64_t)c.v[0]);
    run(FN_RETICLE_POS, RETICLE, STACK + 0x100), run(FN_RETICLE_LV_POS, RETICLE, STACK + 0x100);
}

// ---- one picture
typedef struct {
    uint64_t time;  // when it is handed over for the screen
    bool tick, dropped;
    int step;
    float blend, mesh, camera, yaw, emitter, water, clock, exposure, stars, clouds;
    double effects, layouts;
} Shot;

static float jump, jump_next;  // (an area change moves everything, in a tick)
static double shown_stars, shown_clouds;
static float unwrapped(double *sum, uint32_t at, float *last) {
    float v = ld_f32(SKY_BUF + at), d = v - *last;
    *last = v, *sum += d < -0.5f ? d + 1 : d;
    return (float)*sum;
}

static void world(uint64_t tick) {  // everything moves evenly, tick by tick
    jump = jump_next;
    const float pos[3] = {0.1f * tick + jump, 1, 2}, yaw = 0.01f * tick;
    const float quat[4] = {0, sinf(yaw / 2), 0, cosf(yaw / 2)}, one[4] = {1, 1, 1, 1};
    memcpy((void *)(MESH + 0xf0), one, 16), memcpy((void *)(MESH + 0x100), quat, 16), memcpy((void *)(MESH + 0x110), pos, 12);
    float V[16];
    quat_pos_to_view(quat, pos, V);
    memcpy((void *)(VIEW + 0x40), pos, 12), memcpy((void *)(VIEW + 0x50), V, 64);
}

static Shot picture(uint64_t work) {
    static float last_stars, last_clouds;
    const uint64_t ticks = atomic_load(&g_ticks);
    ST64(CLOCK, MAIN_BASE + VT_CLOCK);
    for (int i = 0; i < 4; i++) ST64(CLOCK + 0x10 + 16 * i, TICK_NS);
    ST64(CTX, CLOCK);
    run(FN_JOB_GRAPH, 0, CTX);
    Shot s = {.tick = !frame_rate_is_inter_frame(), .dropped = atomic_load(&g_last_dropped_i),
              .step = frame_rate_step_units(), .blend = frame_rate_blend()};
    if (fps == 30) atomic_fetch_add(&g_ticks, 1);  // (no hook counts them)
    CHECK(atomic_load(&g_ticks) == ticks + s.tick);
    CHECK((LD64(CLOCK + 0x20) == 0) == !s.tick && (LD64(CLOCK + 0x40) == 0) == !s.tick && LD64(CLOCK + 0x10) == TICK_NS);

    if (s.tick) world(atomic_load(&g_ticks));
    else {  // the mesh is given its matrix again; the camera is what the last tick left
        const float x = 0.1f * ticks + jump;
        memcpy((void *)(MESH + 0x110), &x, 4);
    }
    const float raw = 0.1f * atomic_load(&g_ticks) + jump;
    if (fps != 30) obj_on_set_mat(MESH), cam_on_gfx_push(CAMERA);
    memcpy(&s.mesh, (void *)(MESH + 0x110), 4), memcpy(&s.camera, (void *)(VIEW + 0x40), 4);
    s.yaw = atan2f(ld_f32(VIEW + 0x50 + 32), ld_f32(VIEW + 0x50));
    float m[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, raw, 1, 2, 1}, out[16];
    s.emitter = emit_on_set_mat(EMITTER, m, out) ? out[12] : m[12];

    run(FN_MAIN_SCENE, 0, PARAM);
    run(FN_SKY_CONSTS, SKY, 0), run(FN_LIGHT_CONSTS, SKY, 0), run(FN_POST_UPDATE, 0, 0), run(FN_NOISE_UPDATE, NOISE, 0);
    run(FN_DYNRES_STEP, 0, 0), run(FN_UI2D_STEP, 0, CTX), run(FN_VFX_STEP, 0, CTX);
    RemasterFrame f;
    remaster_scene_fill(&f);
    s.clock = f.time[0], s.water = seen.water, s.exposure = ld_f32(SKY_BUF + 0x7c4);
    NEAR(f.time[1], LD8(MAIN_BASE + G_MAP_JUMP_FLAG) ? 0 : s.step / 180.0, 1e-6);
    s.stars = unwrapped(&shown_stars, 0x5dc, &last_stars), s.clouds = unwrapped(&shown_clouds, 0x64c, &last_clouds);
    s.effects = seen.effects, s.layouts = seen.layouts;
    now += work;
    pace_present();
    presents++;
    s.time = now;
    return s;
}

// The picture moved on by exactly the game time its clocks were given. (In 60 mode not after a dropped extra picture:
// that tick is drawn unblended, and the extra picture after it shows the same again.)
static void check_motion(const Shot *a, const Shot *b) {
    const double ticks = b->step / 6.0;
    NEAR(b->clock - a->clock, ticks / 30, 2e-4);
    NEAR(b->water - a->water, ticks / 30, 2e-4);
    NEAR(b->effects - a->effects, ticks * 3, 1e-5);  // (2 60ths a tick, at a speed of 1.5)
    NEAR(b->layouts - a->layouts, ticks, 1e-5);
    NEAR(b->stars - a->stars, ticks / 300, 1e-4);
    NEAR(b->clouds - a->clouds, ticks / 900, 1e-4);
    NEAR(b->exposure, 1 - pow(1 - 0.05, ticks), 1e-6);
    if (fps == 60 && (b->dropped || a->dropped)) return;
    NEAR(b->mesh - a->mesh, 0.1 * ticks, 2e-3);
    NEAR(b->camera - a->camera, 0.1 * ticks, 2e-3);
    NEAR(b->emitter - a->emitter, 0.1 * ticks, 2e-3);
    double turn = b->yaw - a->yaw;
    NEAR(fabs(turn) > 3 ? 0.01 * ticks : fabs(turn), 0.01 * ticks, 1e-4);
}

// The reticle around a Pokemon that walks past a moving, turning camera. In every picture both parts have to be where that
// picture's camera sees the Pokemon at that picture's time: where the scene shows it.
static void check_reticle(void) {
    static uint64_t tick0;
    static float from[3];  // 20 m ahead of the first camera
    float V[16], was = 0;
    int pictures = 0;
    for (int i = 0; i < 120; i++) {
        uint64_t id = i < 60 ? 0x500000001ull : 0x700000002ull;  // (another one 2 m further on, at picture 60)
        const float gap = i < 60 ? 0 : 2;
        ST64(CLOCK, MAIN_BASE + VT_CLOCK), ST64(CTX, CLOCK);
        run(FN_JOB_GRAPH, 0, CTX);
        const uint64_t tk = atomic_load(&g_ticks);
        static uint64_t switched;
        if (!i) tick0 = tk;
        if (i == 60) switched = frame_rate_is_inter_frame() ? tk + 1 : tk;
        if (i >= 60 && tk < switched) id = 0x500000001ull;
        if (!frame_rate_is_inter_frame()) world(tk), ST64(VIEW + 0x10, 0);
        memcpy(V, (const void *)(VIEW + 0x50), sizeof V);
        for (int k = 0; !i && k < 3; k++) from[k] = ld_f32(VIEW + 0x40 + 4 * k) - 20 * V[4 * k + 2];
        const float there = from[0] + 0.15f * (tk - tick0) + (id >> 32 == 7 ? gap : 0);
        const float raw[3] = {there, from[1], from[2]};
        if (!frame_rate_is_inter_frame()) target(id, raw);
        cam_on_gfx_push(CAMERA);
        memcpy(V, (const void *)(VIEW + 0x50), sizeof V);
        run(FN_RENDER_JOB, 0, 0);

        // (the first picture with a target shows it where it is: nothing to blend from)
        const bool first = tk == tick0 || tk == switched;
        const float back = frame_rate_is_inter_frame() || first ? 0 : 0.15f * (1 - frame_rate_blend());
        const float seen_at[3] = {there - back, from[1], from[2]};
        float x, y;
        CHECK(hud_smooth_project(V, (const float *)(VIEW + 0x90), seen_at, 0, 0, false, 0, 0, &x, &y));
        for (int part = 0; part < 2; part++) {
            NEAR(ld_f32(PANE(part) + 0x30), x, 0.05);
            NEAR(ld_f32(PANE(part) + 0x34), y, 0.05);
        }
        if (!first && pictures && fabsf(x - was) > 1e-3f) pictures++;
        else if (!pictures) pictures = 1;
        was = x;
        now += 6000000, pace_present(), presents++;
    }
    CHECK(pictures > 100);

    // No target: the game leaves the panes alone, and so do the hooks
    for (int i = 0; i < 8; i++) {
        run(FN_JOB_GRAPH, 0, CTX);
        if (!frame_rate_is_inter_frame()) world(atomic_load(&g_ticks)), st_f32(PANE(0) + 0x30, 123);
        const bool gone = ld_f32(PANE(0) + 0x30) == 123;
        run(FN_RENDER_JOB, 0, 0);
        CHECK(!gone || ld_f32(PANE(0) + 0x30) == 123);
        now += 6000000, pace_present(), presents++;
    }
}

static uint32_t dice(void) { static uint32_t r = 1; return r = r * 1664525u + 1013904223u, r >> 8; }

int main(int argc, char **argv) {
    fps = argc > 1 ? atoi(argv[1]) : 0;
    if (fps != 30 && fps != 45 && fps != 60) return 2;
#ifdef _WIN32
    _putenv_s("CEUS_SMOOTH60", fps == 60 ? "1" : fps == 45 ? "45" : "0"), _putenv_s("CEUS_SPEED_LOG", "0");
    CHECK(VirtualAlloc((void *)MAIN_BASE, 0x4400000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE) == (void *)MAIN_BASE);
#else
    setenv("CEUS_SMOOTH60", fps == 60 ? "1" : fps == 45 ? "45" : "0", 1), setenv("CEUS_SPEED_LOG", "0", 1);
    CHECK(mmap((void *)MAIN_BASE, 0x4400000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == (void *)MAIN_BASE);
#endif
    *game_fn(MAIN_BASE + FN_MAIN_SCENE) = main_scene, *game_fn(MAIN_BASE + FN_SKY_CONSTS) = sky;
    *game_fn(MAIN_BASE + FN_LIGHT_CONSTS) = light, *game_fn(MAIN_BASE + FN_POST_UPDATE) = post;
    *game_fn(MAIN_BASE + FN_NOISE_UPDATE) = noise, *game_fn(MAIN_BASE + FN_DYNRES_STEP) = dynres;
    *game_fn(MAIN_BASE + FN_UI2D_STEP) = layouts, *game_fn(MAIN_BASE + FN_VFX_STEP) = effects;
    *game_fn(MAIN_BASE + 0x1837d0) = effects_calc;
    ST64(PARAM, VT_PARAM), ST64(VT_PARAM + 0x38, PARAM_GET), ST64(VT_PARAM + 0x10, PARAM_SET);
    ST64(SKY + 0x58, SKY_BUF);
    st_f32(NOISE + 0xf0, 60), st_f32(NOISE + 0xf8, 0.5f);
    st_f32(MAIN_BASE + G_FLASH_UP, 0.2f), st_f32(MAIN_BASE + G_FLASH_DOWN, 1 / 15.f), ST32(MAIN_BASE + G_FLASH_HOLD, 3);
    ST64(MAIN_BASE + G_RENDERER, RENDERER), ST64(RENDERER + 0x158, 9000000);
    ST64(MAIN_BASE + G_VIEW_MANAGER, VIEWS);
    ST64(VIEWS + 0x60, VIEWS + 0x200), ST64(VIEWS + 0x68, VIEWS + 0x220), ST64(VIEWS + 0x200, VIEW);
    ST64(VIEWS + 0x100, VIEWS + 0x300), ST64(VIEWS + 0x108, VIEWS + 0x304);
    reticle_boot();
    frame_rate_boot();
    remaster_scene_boot();
    if (argc > 2) {
        for (int i = 0; i < 20000; i++) {
            uint64_t work = 3000000 + dice() % 12000000;
            if (dice() % 9 == 0) work += dice() % 30000000;
            if (dice() % 400 == 0) work += 250000000;
            ST8(MAIN_BASE + G_MAP_JUMP_FLAG, i % 1000 > 980);
            Shot s = picture(work);
            printf("%llu %d %d %a %a %a %a %a %a %a %a %a %a %a %a %a %a %a %u %llu\n", (unsigned long long)s.time, s.tick, s.dropped,
                   s.mesh, s.camera, s.yaw, s.emitter, s.water, s.clock, s.exposure, s.stars, s.clouds, s.effects, s.layouts,
                   seen.flash_up, seen.flash_down, seen.noise_delay, seen.noise_return, seen.flash_hold, (unsigned long long)seen.gpu);
        }
        return 0;
    }

    const uint64_t period = fps == 60 ? 16666667 : fps == 45 ? 22222223 : 33333334;
    const int per_cycle = fps == 60 ? 2 : fps == 45 ? 3 : 1;
    CHECK(frame_rate_wanted() == fps && frame_rate_period_ns() == period);
    CHECK(frame_rate_vsyncs() == (fps == 30 ? 2 : 1) && frame_rate_is_smooth() == (fps != 30));

    // Steady: the pattern, even pictures, and ten seconds of game time in ten seconds
    static const float blends[3][3] = {{1}, {2 / 3.f, 1 / 3.f, 1}, {0.5f, 1}};
    Shot last = picture(5000000);
    const Shot first = last;
    CHECK(last.tick && last.blend == blends[fps / 15 - 2][0]);
    for (int i = 1; i <= 10 * fps; i++) {
        Shot s = picture(5000000 + dice() % 9000000);
        const float blend = blends[fps / 15 - 2][i % per_cycle];
        CHECK(s.blend == blend && s.tick == (fps == 30 || blend != 1) && !s.dropped && s.step == 180 / fps);
        CHECK(s.time - last.time == period);
        if (i > 1) check_motion(&last, &s);
        last = s;
    }
    NEAR(last.time - first.time, 10e9, 1000);
    NEAR(last.water - first.water, 10, 1e-3);
    NEAR(last.clock - first.clock, 10, 1e-4);
    NEAR(last.effects - first.effects, 900, 1e-3);
    NEAR(last.layouts - first.layouts, 300, 1e-3);
    NEAR(last.stars - first.stars, 1, 1e-3);
    NEAR(last.clouds - first.clouds, 1 / 3., 1e-3);
    CHECK(seen.gpu == (fps == 60 ? 18000000 : fps == 45 ? 13500000 : 9000000));
    CHECK(seen.flash_hold == (fps == 60 ? 6 : fps == 45 ? 5 : 3));
    NEAR(seen.noise_delay, 2.0 * fps, 1e-4);
    NEAR(seen.noise_return, 15.0 / fps, 1e-6);
    if (fps == 30) { printf("30 fps: steady run passed\n"); return 0; }

    // One late picture, at each place in the pattern. Only extra pictures are left out, and the speed stays right.
    for (int i = 0; i < 300; i++) {
        const uint64_t t0 = last.time, ticks0 = atomic_load(&g_ticks);
        const float clock0 = last.clock;
        for (int j = 0; j < 30; j++) {
            Shot s = picture(j == 2 ? period + 1000000 + dice() % 12000000 : 6000000);
            CHECK(!s.dropped || s.tick);
            check_motion(&last, &s);
            last = s;
        }
        for (int j = i % per_cycle; j >= 0; j--) last = picture(6000000);  // (the next one at another place)
        NEAR((atomic_load(&g_ticks) - ticks0) / 30.0, (last.time - t0) / 1e9, 0.05);
        NEAR(last.clock - clock0, (last.time - t0) / 1e9, 0.05);
    }

    // A stall: the world goes on from there. It doesn't hurry after the lost time.
    for (int i = 0; i < 30; i++) {
        last = picture(250000000);
        const uint64_t t0 = last.time, ticks0 = atomic_load(&g_ticks);
        for (int j = 0; j < 3 * per_cycle + i % per_cycle; j++) {
            Shot s = picture(6000000);
            check_motion(&last, &s);
            last = s;
        }
        CHECK(atomic_load(&g_ticks) - ticks0 <= (last.time - t0) / TICK_NS + 2);
    }

    // An area change: nothing is drawn between the two places, and the pictures stay even.
    int area_before = area_changes;
    for (int i = 0; i < 12; i++) {
        for (int j = 0; j < 20 + i; j++) last = picture(6000000);
        ST8(MAIN_BASE + G_MAP_JUMP_FLAG, 1);
        for (int j = 0; j < 40; j++) {
            if (j == 10) jump_next += 500;
            if (j == 20) ST8(MAIN_BASE + G_MAP_JUMP_FLAG, 0);
            Shot s = picture(6000000);
            CHECK(s.time - last.time <= period && s.time - last.time >= period - 325000 && !s.dropped);
            const float here = 0.1f * atomic_load(&g_ticks) + jump;
            CHECK(s.mesh <= here + 1e-3f && s.mesh >= here - 0.11f && s.camera <= here + 1e-3f && s.camera >= here - 0.11f);
            last = s;
        }
    }
    CHECK(area_changes == area_before + 12);

    // Direct FN_VFX_CALC call outside FN_VFX_STEP must not be rescaled in 45 FPS mode.
    if (fps == 45) {
        double before_fx = seen.effects;
        Cpu c = {0};
        float direct = 1.0f;
        uint32_t bits;
        memcpy(&bits, &direct, 4);
        c.v[0] = bits;
        (*game_fn(MAIN_BASE + FN_VFX_CALC))(&c);
        NEAR(seen.effects - before_fx, 1.0, 1e-6);
    }

    // Too slow all the time: only extra pictures go, the game keeps its speed.
    for (uint64_t work = period; work <= 33000000; work += 250000) {
        for (int j = 0; j < 60; j++) last = picture(work);
        const uint64_t t0 = last.time, ticks0 = atomic_load(&g_ticks);
        const float clock0 = last.clock;
        for (int j = 0; j < 20 * fps; j++) {
            Shot s = picture(work);
            check_motion(&last, &s);
            last = s;
        }
        const double speed = (atomic_load(&g_ticks) - ticks0) / 30.0 / ((last.time - t0) / 1e9);
        NEAR((last.clock - clock0) / ((last.time - t0) / 1e9), speed, 0.01);
        NEAR(speed, 1, 0.005);
    }
    check_reticle();
    printf("%d fps: steady, reticle, late, stalled, area change and overload passed\n", fps);
    return 0;
}
