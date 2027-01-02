#include "settings.h"
#include "remaster/remaster_mesh.h"
#include <SDL3/SDL.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <math.h>
#include <pthread.h>
#include <time.h>
#include <unistd.h>

#include "hle.h"
#include "input_bind.h"

#define SETTINGS_FILE settings_file()

// CEUS_SETTINGS=<path>: another settings file (test runs never touch the player's ceus.ini)
static const char *settings_file(void) {
    const char *e = getenv("CEUS_SETTINGS");
    return e && *e ? e : "ceus.ini";
}

const char *const g_enemy_colour_modes[N_ENEMY_COLOUR_MODES] = {"Off", "Random per seed", "Random every load"};
const char *const g_draw_distances[N_DRAW_DISTANCES] = {"Standard (1x)", "High (2.5x)", "Ultra (4x)"};
static const char *const k_draw_distance_keys[N_DRAW_DISTANCES] = {"standard", "high", "ultra"};
const char *const g_screen_filters[N_SCREEN_FILTERS] = {"Off", "Game Boy", "Game Boy Color", "Grayscale", "Hisui Vibrant", "Hisui Cinematic"};
static const char *const grass_colours[] = {"fresh", "meadow", "late_summer", "dry"};
static const char *const k_screen_filter_keys[N_SCREEN_FILTERS] = {"off", "gameboy", "gameboy_color", "grayscale", "hisui_vibrant", "hisui_cinematic"};

unsigned g_gpu_vendor;
bool gpu_feature_on(int feature, const char *env) {
    const char *e = env ? getenv(env) : NULL;
    if (e && *e) return atoi(e) != 0;
    int cs = feature >= 0 && feature < GPU_COMPAT_N ? g_settings.gpu_compat[feature] : GPU_AUTO;
    if (cs != GPU_AUTO) return cs == GPU_ON;
    // Auto: on, but robust access 2 on AMD GPUs - with it the RX 9070 XT on driver 26.10.1 lost the device entering the
    // world ("read invalid 0xbeefdeadc000", #39: restored alone of the four, it crashed; the other three didn't) - and
    // the shaders prepared at the start on AMD GPUs: every battle fault with an AMD log (GPU page fault in the driver's
    // own memory, Focus Blast on an RX 9060 XT every time: #63; #92) came from a run that prepared them, and the same
    // player's runs without them, a long one too, never faulted. (The pipelines are then built as the game first uses
    // them: a short hitch the first time an effect shows.)
    //
    // Robust access 2 stays off only with AMD's own Windows driver (that RX 9070 XT). On Linux the driver is Mesa's RADV,
    // which needs it: without it a draw with an empty buffer or descriptor makes RADV read address 0 - an RX 6900 XT on
    // Mesa 26.3 crashed in vkCmdDraw on the first frames (issue #37; the invisible game of #39 on a Steam Machine is
    // likely the same). Settings > Graphics or CEUS_VK_ROBUST2=0/1 still decides.
#ifdef _WIN32
    if (g_gpu_vendor == 0x1002 && feature == GPU_ROBUST2) return false;
#endif
    return !(g_gpu_vendor == 0x1002 && feature == GPU_SHADER_PREP);
}

Settings g_settings = {
    .aspect = ASPECT_UNLOCKED,
    .fullscreen = false,
    .volume = 3.0f,  // (300%: the game's mix comes out ~20-30 dB low, issue #17 - audio.c gain_limit_s16)
    .reverb = true,
    .movie_audio = true,
    .rumble = true,
    .rumble_strength = 100,
    .controller_light = true,
    .menu_confirm = MENU_CONFIRM_CONTROLLER,
    .show_fps = false,
    .discord = true,
    .vsync = 0,          // 0: Off (Mailbox, or Immediate if unavailable), 1: On (FIFO)
    .framegen = false,
    .frame_rate = 30,
    .remaster = false,
    .remaster_water = true,
    .remaster_water_vibrance = 70,
    .remaster_grass = true,
    .remaster_grass_universal = true,
    .remaster_trees = true,
    .remaster_ground = true,
    .remaster_tree_density = 100,
    .remaster_tree_sway = 100,
    .remaster_debris_amount = 100,
    .remaster_undergrowth_amount = 100,
    .remaster_undergrowth_distance = 12,
    .remaster_falling_leaves = true,
    .remaster_particles = 100,
    .painted_grass = {.wind = .3, .gust = 1750, .speed = 72, .distance = 32, .height = 225, .vibrance = 100, .colour = 1, .ground = true},
    .aniso16 = true,
    .hud_decoupling = false,
    .tex_hd = true,
    .screen_filter = 4,       // Hisui Vibrant (Recommended)
    .draw_distance = DRAW_DISTANCE_HIGH, // High (2.5x - Recommended)
    .fov = 60,                // 60° (Default)
    .shadow_res = 1,
    .shadow_res_auto = true,
    .shadow_sharp = 1,
    .shadow_sharp_auto = true,
    .shadow_tall_casters = true,
    .shadow_distance = 0.0f,
    .shadow_cascades = 2,
    .inv_keys = true,
    .tracker = true,
    .tracker_filters = -1,
    .chaos_letters = CHAOS_LETTERS_MAP,
    .diff_damage = 1.0f,
    .mouse_camera = MOUSE_CAM_CAPTURED,
    .mouse_sens = 1.0f,
    .walk_speed = 1.0f,
    .walk_speed_dungeons = false,
    .upscaler = UPSCALE_SHARP,  // (MetalFX on macOS, AMD FSR 1 on Windows)
    .upscaler_auto = true,
    .res_mode = RES_DYNAMIC,
    .res_auto = true,
    .hdr_peak = 600,
    .hdr_paper = 200,
    .livesplit_host = "localhost:16834",
#ifndef __APPLE__
    .bg_input = true,  // (as before the setting; on macOS it needs Input Monitoring permission, so Off there)
#endif
};

// The game's own text languages: its RomFS carries these per region (regionUS/USen|USes|USfr, regionEU/EUen|EUes|...,
// regionJP/JPja, regionKR/KRkr, regionTW/TWch, regionCN/CNch), and the game picks one from the system language it
// reads back (runtime/services/am.c), exactly as it does on the console. Codes as the Switch reports them, except for
// the Chinese ones: the game only recognizes zh-Hans / zh-Hant and falls back to Japanese when told zh-CN / zh-TW.
const char *const g_language_codes[N_LANGUAGES] = {"auto", "ja", "en-US", "es", "fr", "de", "it", "nl", "ru", "ko",
                                                   "zh-Hans", "zh-Hant"};
const char *const g_language_names[N_LANGUAGES] = {"Auto", "Japanese", "English", "Spanish", "French", "German",
                                                   "Italian", "Dutch", "Russian", "Korean", "Chinese (Simplified)",
                                                   "Chinese (Traditional)"};

// LANG_AUTO: the host's own language (LANG=es_ES.UTF-8 -> es), en-US when it is none of the game's. Linux only:
// macOS / Windows apps get no locale variables from the system, so Auto is English there (pick one in settings).
static const char *host_language(void) {
#ifndef __linux__
    return "en-US";
#endif
    const char *e = getenv("LC_ALL");
    if (!e || !*e) e = getenv("LC_MESSAGES");
    if (!e || !*e) e = getenv("LANG");
    if (!e || !*e || !strcmp(e, "C") || !strcmp(e, "POSIX")) return "en-US";
    if (!strncmp(e, "zh", 2) && (!e[2] || strchr("_-.@", e[2]))) {
        char locale[64];
        snprintf(locale, sizeof locale, "%s", e);
        locale[strcspn(locale, ".@")] = 0;
        for (char *p = locale; *p; ++p) *p = (char)tolower((unsigned char)*p);
        bool traditional = false;
        char *next;
        for (char *part = strtok_r(locale, "_-", &next); part; part = strtok_r(NULL, "_-", &next)) {
            // An explicit script takes precedence over the region, e.g. zh-Hans-HK.
            if (!strcmp(part, "hant")) return "zh-Hant";
            if (!strcmp(part, "hans")) return "zh-Hans";
            if (!strcmp(part, "tw") || !strcmp(part, "hk") || !strcmp(part, "mo")) traditional = true;
        }
        return traditional ? "zh-Hant" : "zh-Hans";
    }
    char l[8] = {0};
    size_t n = 0;
    for (const char *p = e; *p && *p != '.' && *p != '@' && *p != '_' && n < sizeof l - 1; p++) l[n++] = *p;
    static const struct { const char *loc, *code; } map[] = {{"ja", "ja"}, {"ko", "ko"}, {"ru", "ru"}, {"nl", "nl"},
                                                             {"de", "de"}, {"it", "it"}, {"fr", "fr"}, {"es", "es"}};
    for (size_t i = 0; i < sizeof map / sizeof *map; i++)
        if (!strcmp(l, map[i].loc)) return map[i].code;
    return "en-US";
}

const char *settings_language(void) {
    int i = g_settings.language;
    return i > LANG_AUTO && i < N_LANGUAGES ? g_language_codes[i] : host_language();
}

const char *settings_language_name(void) {
    const char *c = settings_language();
    for (int i = 0; i < N_LANGUAGES; i++)
        if (!strcmp(c, g_language_codes[i])) return g_language_names[i];
    return "English";
}

int g_default_upscaler = UPSCALE_SHARP;
static const char *const sharpen_names[SHARPEN_N] = {"auto", "off", "low", "medium", "high"};  // (the ini)
int g_default_res_mode = RES_DYNAMIC;
int g_default_shadow_res = 1;
bool g_gpu_integrated;

static const char *res_name(int m) {
    static char n[8];
    if (m >= 1 && m <= 8) { snprintf(n, sizeof n, "%dx", m); return n; }
    return m == RES_X15 ? "1.5x" : m == RES_720 ? "720p" : m == RES_DYNAMIC ? "dynamic" : m == RES_Q75 ? "75%" : m == RES_Q50 ? "50%" : m == RES_Q25 ? "25%" : "match";
}

const char *settings_res_name(int m) { return res_name(m); }  // ("1.5x", "75%", "match"...: the ini's words)

void settings_resolve_defaults(bool integrated) {
    const char *e = getenv("CEUS_INTEGRATED");
    if (e && *e) integrated = atoi(e) != 0;
    g_gpu_integrated = integrated;
    g_default_upscaler = integrated ? UPSCALE_BILINEAR : UPSCALE_SHARP;
    g_default_res_mode = RES_DYNAMIC;  // Auto: starts at display size and scales down only when frame rate needs it
    g_settings.upscaler = g_default_upscaler;
    g_settings.upscaler_auto = true;
    if (g_settings.res_auto) g_settings.res_mode = g_default_res_mode;
    LOG("[settings] %s GPU: upscaler %s (auto), resolution %s (%s), anti-aliasing %s\n", integrated ? "integrated" : "discrete / other",
        g_settings.upscaler == UPSCALE_BILINEAR ? "bilinear" : g_settings.upscaler == UPSCALE_FSR1 ? "fsr1" : "metalfx",
        res_name(g_settings.res_mode), g_settings.res_auto ? "default" : "chosen",
        g_settings.antialias == AA_SMAA ? "smaa" : "off");
}

// ---- recommended video settings (settings.h VideoRec)
// Choose resolution and texture filtering from the GPU, then lower the profile for limited CPU or RAM.
// CEUS_VIDEO_PROFILE=light/medium/high/ultra: that profile (tests).
VideoRec g_video_rec;

const char *video_profile_name(int profile, bool pt) {
    static const char *const en[VPROF_N] = {"Light", "Medium", "High", "Ultra"}, *const ptn[VPROF_N] = {"Leve", "Médio", "Alto", "Ultra"};
    return profile >= 0 && profile < VPROF_N ? (pt ? ptn : en)[profile] : "?";
}

// The model number after a family name in the GPU's name ("GeForce RTX 3060 Ti" + "RTX " -> 3060), 0 if none
static int model_after(const char *name, const char *family) {
    const char *p = strstr(name, family);
    if (!p) return 0;
    p += strlen(family);
    while (*p == ' ') p++;
    return isdigit((unsigned char)*p) ? atoi(p) : 0;
}

static int gpu_profile(unsigned vendor, bool integrated, uint64_t vram, const char *name) {
    uint64_t gb = (vram + (512ull << 20)) >> 30;
    if (integrated || gb < 4) return VPROF_LIGHT;
    int m;
    if (vendor == 0x10DE) {  // NVIDIA
        if ((m = model_after(name, "RTX "))) {
            int gen = m / 100, tier = m % 100;  // 2060 -> 20, 60; 3060 -> 30, 60
            if (gen >= 30 && tier >= 70 && gb >= 10) return VPROF_ULTRA;  // (RTX 3080 / 4070 / 5070 and up)
            if (gen >= 20 && tier >= 60 && gb >= 6) return VPROF_HIGH;
            return VPROF_MEDIUM;  // (RTX 3050, xx50, 4 GB cards)
        }
        if (model_after(name, "GTX ")) return VPROF_MEDIUM;  // (GTX 10 / 16)
    } else if (vendor == 0x1002) {  // AMD
        if ((m = model_after(name, "RX "))) {
            int tier = m >= 9000 ? (m % 1000) * 10 : m % 1000;  // (RX 9060 -> 600, RX 9070 -> 700)
            if (m >= 6000 && tier >= 700 && gb >= 10) return VPROF_ULTRA;  // (RX 6700+, 7700+, 9070+)
            if (m >= 6000 && tier >= 600 && gb >= 8) return VPROF_HIGH;    // (RX 6600, 7600, 9060)
            return VPROF_MEDIUM;  // (RX 400 / 500 / Vega / 5000, 6500...)
        }
    } else if (vendor == 0x8086) {  // Intel Arc
        if (strstr(name, "Arc") && gb >= 10) return VPROF_ULTRA;  // (Intel Arc B580 / A770 12-16 GB)
        if (strstr(name, "Arc") && gb >= 8) return VPROF_HIGH;
    }
    return gb >= 8 ? VPROF_HIGH : VPROF_MEDIUM;  // (other dedicated GPUs: unknown names)
}

int settings_shadow_default_for_gpu(unsigned vendor, bool integrated, uint64_t vram, const char *gpu_name) {
    const char *e = getenv("CEUS_INTEGRATED");
    if (e && *e) integrated = atoi(e) != 0;
    uint64_t gb = (vram + (512ull << 20)) >> 30;
    int p = gpu_profile(vendor, integrated, vram, gpu_name ? gpu_name : "");
    if (integrated || p == VPROF_LIGHT || gb < 4) return 1;
    if (p >= VPROF_HIGH && gb >= 8) return 4;
    return 2;
}

float settings_shadow_distance_effective(void) {
    const char *e = getenv("CEUS_SHADOW_DISTANCE");
    if (e && *e) {
        if (strcasecmp(e, "auto") != 0) {
            char *end = NULL;
            float v = strtof(e, &end);
            if (end != e && isfinite(v)) return v < 1.0f ? 1.0f : v > 3.0f ? 3.0f : v;
        }
    }
    if (g_settings.shadow_distance >= 1.0f && isfinite(g_settings.shadow_distance)) {
        float v = g_settings.shadow_distance;
        return v > 3.0f ? 3.0f : v;
    }
    int k = g_settings.shadow_res;
    const char *se = getenv("CEUS_SHADOW_SCALE");
    if (se && *se) {
        int sk = atoi(se);
        if (sk >= 1 && sk <= 4) k = sk;
    }
    return k >= 2 ? 2.0f : 1.0f;
}

bool settings_shadow_tall_casters_effective(void) {
    const char *e = getenv("CEUS_SHADOW_TALL_CASTERS");
    if (e && *e) return atoi(e) != 0;
    return g_settings.shadow_tall_casters;
}

int settings_shadow_cascades_effective(void) {
    const char *e = getenv("CEUS_SHADOW_CASCADES");
    if (e && *e) return atoi(e) == 4 ? 4 : 2;
    return g_settings.shadow_cascades == 4 ? 4 : 2;
}

void settings_video_recommend(unsigned vendor, bool integrated, uint64_t vram, const char *gpu_name) {
    // (the settings file read first: on Linux a game started with --play makes its window before the boot reads it,
    // and the defaults' "auto" would have been applied and saved over the player's own file)
    settings_load();
    int threads = SDL_GetNumLogicalCPUCores(), ram_gb = (SDL_GetSystemRAM() + 512) / 1024;
    int p = gpu_profile(vendor, integrated, vram, gpu_name ? gpu_name : "");
    if (threads < 8 && p > VPROF_MEDIUM) p = VPROF_MEDIUM;
    if (threads < 6 || ram_gb < 12) p = VPROF_LIGHT;
    else if (ram_gb < 16 && p > VPROF_HIGH) p = VPROF_HIGH;
    const char *e = getenv("CEUS_VIDEO_PROFILE");
    if (e && *e)
        for (int i = 0; i < VPROF_N; i++)
            if (!strcasecmp(e, video_profile_name(i, false))) p = i;
    VideoRec *r = &g_video_rec;
    r->profile = p;
    r->res_mode = RES_DYNAMIC;
    r->aniso16 = true;
    r->shadow_res = settings_shadow_default_for_gpu(vendor, integrated, vram, gpu_name);
    g_default_shadow_res = r->shadow_res;
    if (g_settings.shadow_res_auto) {
        g_settings.shadow_res = g_default_shadow_res;
        if (g_settings.shadow_sharp_auto) g_settings.shadow_sharp = g_default_shadow_res;
    }
    snprintf(r->gpu, sizeof r->gpu, "%s", gpu_name ? gpu_name : "");
    r->known = true;
    LOG("[settings] recommended video: %s (%s, %llu GB video memory, %d threads, %d GB RAM): resolution %s, shadows %dx (%s), 30 fps\n",
        video_profile_name(p, false), r->gpu, (unsigned long long)((vram + (512ull << 20)) >> 30), threads, ram_gb,
        res_name(r->res_mode), g_settings.shadow_res, g_settings.shadow_res_auto ? "auto" : "chosen");
}

void settings_video_apply_recommended(void) {
    const VideoRec *r = &g_video_rec;
    if (!r->known) return;
    g_settings.res_mode = r->res_mode, g_settings.res_auto = false;
    g_settings.aniso16 = r->aniso16;
}

bool settings_video_matches_recommended(void) {
    const VideoRec *r = &g_video_rec;
    return r->known && g_settings.res_mode == r->res_mode && g_settings.aniso16 == r->aniso16;
}

// Use the same bounds and steps as the Graphics sliders.
static double slider_value(const char *text, double fallback, double lo, double hi, double step) {
    char *end;
    double x = strtod(text, &end);
    if (end == text || !isfinite(x)) return fallback;
    while (isspace((unsigned char)*end)) end++;
    if (*end) return fallback;
    x = fmax(lo, fmin(hi, x));
    return lo + step * round((x - lo) / step);
}

// path's values over those in s. false: no such file
static bool read_settings(const char *path, Settings *s) {
    FILE *f = fopen(path, "r");
    if (!f) return false;
    char line[1200];
    bool vol_v2_key = false;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char key[64];
        char val[1024] = {0};  // (1024: mods_order / mods_off list several folder names)
        int fields = sscanf(line, " %63[^= ] = %1023[^\n]", key, val);
        if (fields < 1) continue;
        // Legacy keys from older ceus.ini files: read once for one-time import into mods/mods.toml, no longer written back.
        if (!strcmp(key, "mods_order")) { strlcpy(s->mods_order, val, sizeof s->mods_order); continue; }
        if (!strcmp(key, "mods_off")) { strlcpy(s->mods_off, val, sizeof s->mods_off); continue; }
        if (!strcmp(key, "launcher_language")) {
            s->ui_lang = !strcmp(val, "pt") ? UI_LANG_PT : !strcmp(val, "en") ? UI_LANG_EN : UI_LANG_AUTO;
            continue;
        }
        if (fields != 2) continue;
        if (!strcmp(key, "volume_v2")) { vol_v2_key = true; continue; }
        if (!strcmp(key, "aspect")) s->aspect = !strcmp(val, "original") ? ASPECT_ORIGINAL : ASPECT_UNLOCKED;
        else if (!strcmp(key, "fullscreen")) s->fullscreen = atoi(val) != 0;
        else if (!strcmp(key, "volume")) s->volume = (float)atof(val);
        else if (!strcmp(key, "reverb")) s->reverb = atoi(val) != 0;
        else if (!strcmp(key, "movie_audio")) s->movie_audio = atoi(val) != 0;
        else if (!strcmp(key, "show_fps")) s->show_fps = atoi(val) != 0;
        else if (!strcmp(key, "discord_presence")) s->discord = atoi(val) != 0;
        else if (!strcmp(key, "frame_rate")) s->frame_rate = !strcmp(val, "60") ? 60 : !strcmp(val, "45") ? 45 : 30;
        else if (!strcmp(key, "hdr")) s->hdr = atoi(val) != 0;
        else if (!strcmp(key, "hdr_peak_nits")) { int n = atoi(val); s->hdr_peak = n < 200 ? 200 : n > 10000 ? 10000 : n; }
        else if (!strcmp(key, "hdr_paper_white_nits")) { int n = atoi(val); s->hdr_paper = n < 80 ? 80 : n > 500 ? 500 : n; }
        else if (!strcmp(key, "vsync")) {
            s->vsync = atoi(val) == 1 ? 1 : 0;  // Old Immediate (2) becomes Off (0)
            s->present_fifo = (s->vsync == 1);
        }
        else if (!strcmp(key, "present_mode")) {
            if (!strcmp(val, "fifo")) { s->present_fifo = true; s->vsync = 1; }
            else { s->present_fifo = false; s->vsync = 0; }  // mailbox or old immediate -> Off
        }
        else if (!strncmp(key, "gpu_", 4)) {  // Compatibility: gpu_dynamic_vertex / gpu_overlap / ... = auto|on|off
            static const char *const names[GPU_COMPAT_N] = {"gpu_dynamic_vertex", "gpu_overlap", "gpu_straight_shaders", "gpu_xfb_mirror",
            "gpu_robust_access", "gpu_texture_prefetch", "gpu_prepare_shaders", "gpu_pages_outside"};
            for (int i = 0; i < GPU_COMPAT_N; i++)
                if (!strcmp(key, names[i])) {
                    bool shader = i == GPU_SHADER_PREP;
                    s->gpu_compat[i] = !strcmp(val, "on") || (shader && !strcmp(val, "1")) ? GPU_ON :
                                               !strcmp(val, "off") || (shader && !strcmp(val, "0")) ? GPU_OFF : GPU_AUTO;
                }
        }
        else if (!strcmp(key, "remaster")) s->remaster = atoi(val) != 0;
        else if (!strcmp(key, "remaster_water")) s->remaster_water = atoi(val) != 0;
        else if (!strcmp(key, "remaster_water_vibrance")) s->remaster_water_vibrance = slider_value(val, s->remaster_water_vibrance, 0, 200, 5);
        else if (!strcmp(key, "remaster_grass")) s->remaster_grass = atoi(val) != 0;
        else if (!strcmp(key, "remaster_grass_universal")) s->remaster_grass_universal = atoi(val) != 0;
        else if (!strcmp(key, "remaster_trees")) s->remaster_trees = atoi(val) != 0;
        else if (!strcmp(key, "remaster_flowers")) s->remaster_flowers = atoi(val) != 0;
        else if (!strcmp(key, "remaster_ground")) s->remaster_ground = atoi(val) != 0;
        else if (!strcmp(key, "remaster_debris_amount")) s->remaster_debris_amount = slider_value(val, 100, 0, 200, 5);
        else if (!strcmp(key, "remaster_undergrowth_amount")) s->remaster_undergrowth_amount = slider_value(val, 100, 0, 200, 5);
        else if (!strcmp(key, "remaster_undergrowth_distance")) s->remaster_undergrowth_distance = slider_value(val, 12, 2, 20, 1);
        else if (!strcmp(key, "remaster_tree_density")) s->remaster_tree_density = slider_value(val, 100, 100, REMASTER_TREE_DENSITY_MAX, 1);
        else if (!strcmp(key, "remaster_tree_sway")) s->remaster_tree_sway = slider_value(val, 100, 0, 300, 10);
        else if (!strcmp(key, "remaster_falling_leaves")) s->remaster_falling_leaves = atoi(val) != 0;
        else if (!strcmp(key, "remaster_particles")) s->remaster_particles = slider_value(val, 100, 0, 200, 5);
        else if (!strcmp(key, "remaster_light")) s->remaster_light = atoi(val) != 0;
        else if (!strcmp(key, "remaster_sun_shafts")) s->remaster_sun_shafts = atoi(val) != 0;
        else if (!strcmp(key, "remaster_grass_wind")) s->painted_grass.wind = slider_value(val, s->painted_grass.wind, 0, 2, .05);
        else if (!strcmp(key, "remaster_grass_gust")) s->painted_grass.gust = slider_value(val, s->painted_grass.gust, 300, 2000, 50);
        else if (!strcmp(key, "remaster_grass_speed")) s->painted_grass.speed = slider_value(val, s->painted_grass.speed, 0, 300, 2);
        else if (!strcmp(key, "remaster_grass_distance")) s->painted_grass.distance = slider_value(val, s->painted_grass.distance, 8, 36, 1);
        else if (!strcmp(key, "remaster_grass_height")) s->painted_grass.height = slider_value(val, s->painted_grass.height, 50, 500, 5);
        else if (!strcmp(key, "remaster_grass_vibrance")) s->painted_grass.vibrance = slider_value(val, s->painted_grass.vibrance, 0, 200, 5);
        else if (!strcmp(key, "remaster_grass_colour")) {
            s->painted_grass.colour = 1;
            for (int i = 0; i < 4; i++) if (!strcmp(val, grass_colours[i])) s->painted_grass.colour = i;
        }
        else if (!strcmp(key, "remaster_grass_ground")) s->painted_grass.ground = slider_value(val, s->painted_grass.ground, 0, 1, 1) != 0;
        else if (!strcmp(key, "aniso16")) s->aniso16 = atoi(val) != 0;
        else if (!strcmp(key, "tex_hd")) s->tex_hd = atoi(val) != 0;
        else if (!strcmp(key, "shadow_soft")) s->shadow_soft = atoi(val) != 0;
        else if (!strcmp(key, "shadow_resolution")) {
            if (!strcmp(val, "auto")) {
                s->shadow_res_auto = true;
                s->shadow_res = g_default_shadow_res;
                if (s->shadow_sharp_auto) s->shadow_sharp = g_default_shadow_res;
            } else {
                int v = atoi(val);
                s->shadow_res = v < 1 ? 1 : v > 4 ? 4 : v;
                s->shadow_res_auto = false;
                if (s->shadow_sharp_auto) s->shadow_sharp = s->shadow_res;
            }
        }
        else if (!strcmp(key, "shadow_sharpness")) {
            if (!strcmp(val, "auto")) {
                s->shadow_sharp_auto = true;
                s->shadow_sharp = s->shadow_res;
            } else {
                int v = atoi(val);
                s->shadow_sharp = v < 1 ? 1 : v > 4 ? 4 : v;
                s->shadow_sharp_auto = false;
            }
        }
        else if (!strcmp(key, "shadow_tall_casters")) s->shadow_tall_casters = atoi(val) != 0;
        else if (!strcmp(key, "shadow_distance")) {
            if (!strcmp(val, "auto")) s->shadow_distance = 0.0f;
            else {
                char *end = NULL;
                float v = strtof(val, &end);
                s->shadow_distance = (end != val && isfinite(v) && v >= 1.0f) ? (v > 3.0f ? 3.0f : v) : 0.0f;
            }
        }
        else if (!strcmp(key, "shadow_cascades")) s->shadow_cascades = atoi(val) == 4 ? 4 : 2;
        else if (!strcmp(key, "instant_text")) s->instant_text = atoi(val) != 0;
        else if (!strcmp(key, "game_ao")) s->game_ao = atoi(val) != 0;
        else if (!strcmp(key, "tex_dump")) s->tex_dump = atoi(val) != 0;
        else if (!strcmp(key, "resolution")) {  // (auto: never chosen, resolves to RES_DYNAMIC)
            int n = atoi(val);
            s->res_auto = !strcmp(val, "auto");
            if (s->res_auto) { s->res_mode = g_default_res_mode; continue; }
            s->res_mode = !strcmp(val, "1.5x") ? RES_X15 : !strcmp(val, "720p") ? RES_720 :
                                  !strcmp(val, "dynamic") ? RES_DYNAMIC : (!strcmp(val, "75%") || !strcmp(val, "67%")) ? RES_Q75 :
                                  !strcmp(val, "50%") ? RES_Q50 : !strcmp(val, "25%") ? RES_Q25 :
                                  (n >= 1 && n <= 4) ? n : n > 4 ? 4 : RES_MATCH;  // (5x-8x were removed)
        }
        else if (!strcmp(key, "antialias")) s->antialias = !strcmp(val, "off") ? AA_OFF : AA_SMAA;  // ("fxaa": SMAA now)
        else if (!strcmp(key, "sharpening")) {
            for (int i = 0; i < SHARPEN_N; i++) if (!strcmp(val, sharpen_names[i])) s->sharpen = i;
        }
        else if (!strcmp(key, "temporal_aa")) s->taa = !strcmp(val, "fsr3") ? 2 : !strcmp(val, "fsr2") ? 1 : 0;
        else if (!strcmp(key, "rumble")) s->rumble = atoi(val) != 0;
        else if (!strcmp(key, "rumble_strength")) s->rumble_strength = atoi(val);
        else if (!strcmp(key, "background_input")) s->bg_input = atoi(val) != 0;
        else if (!strcmp(key, "battle_abxy_position")) s->battle_abxy_position = atoi(val) != 0;
        else if (!strcmp(key, "xbox_attack_layout")) s->xbox_attack_layout = atoi(val) != 0;
        else if (!strcmp(key, "mouse_camera")) s->mouse_camera = !strcmp(val, "off") ? MOUSE_CAM_OFF : !strcmp(val, "hold") ? MOUSE_CAM_HOLD : MOUSE_CAM_CAPTURED;
        else if (!strcmp(key, "mouse_sens")) s->mouse_sens = (float)atof(val);
        else if (!strcmp(key, "rstick_snap")) { int d = atoi(val); s->rstick_snap = d < 0 ? 0 : d > 30 ? 30 : d; }
        else if (!strcmp(key, "prompts")) s->prompts = !strcmp(val, "nintendo") ? PROMPTS_NINTENDO : !strcmp(val, "xbox") ?
                                                              PROMPTS_XBOX : !strcmp(val, "playstation") ? PROMPTS_PLAYSTATION : !strcmp(val, "keyboard") ? PROMPTS_KEYBOARD : !strcmp(val, "steamdeck") ? PROMPTS_STEAMDECK : PROMPTS_AUTO;
        else if (!strcmp(key, "menu_confirm")) s->menu_confirm = !strcmp(val, "game") ? MENU_CONFIRM_GAME
                                                                                                  : MENU_CONFIRM_CONTROLLER;
        else if (!strcmp(key, "language")) {  // ("auto" or one of the game's codes; anything else: auto)
            // (zh-CN / zh-TW: what a settings file from before this wrote; the game reads zh-Hans / zh-Hant)
            const char *v = !strcmp(val, "zh-CN") ? "zh-Hans" : !strcmp(val, "zh-TW") ? "zh-Hant" : val;
            s->language = LANG_AUTO;
            for (int i = 1; i < N_LANGUAGES; i++)
                if (!strcmp(v, g_language_codes[i])) s->language = i;
        }
        else if (!strcmp(key, "screen_filter")) {
            for (int i = 0; i < N_SCREEN_FILTERS; i++) if (!strcmp(val, k_screen_filter_keys[i])) s->screen_filter = i;
        }
        else if (!strcmp(key, "draw_distance")) {
            for (int i = 0; i < N_DRAW_DISTANCES; i++) if (!strcmp(val, k_draw_distance_keys[i])) s->draw_distance = i;
        }
        else if (!strcmp(key, "fov")) {
            int v = atoi(val);
            if (v >= FOV_MIN && v <= FOV_MAX) s->fov = v;
        }
        else if (s == &g_settings) bind_settings_load(key, val);  // bind_pad_* / bind_key_*: runtime/hle/bindings.c
    }
    fclose(f);
    s->menu_tip_seen = true;
    s->aspect_asked = true;
    s->video_rec = VREC_DONE;
    // A settings file from before the 300% default (no volume_v2 key) still at 100%: the old default, never touched -
    // it gets the new one. Any other value was the player's choice and stays.
    if (!vol_v2_key && s->volume > 0.995f && s->volume < 1.005f) s->volume = 3.0f;
    if (s->volume < 0) s->volume = 0;
    if (s->volume > 8) s->volume = 8;  // (800%: audio.c gain_limit_s16, issue #17)
    if (!(s->mouse_sens >= 0.1f && s->mouse_sens <= 5)) s->mouse_sens = 1.0f;
    if (s->rumble_strength < 25 || s->rumble_strength > 100) s->rumble_strength = 100;
    return true;
}

static Settings g_builtin;  // g_settings before the file

static _Atomic bool instant_text_enabled;  // (read by the game's threads)
static _Atomic bool game_ao_enabled, light_enabled, sun_shafts_enabled;  // (read by the game and render threads)
// Render and shader compilation threads must see the two switches together.
static _Atomic bool water_enabled;
static _Atomic int water_vibrance = 70;
static _Atomic bool grass_enabled, grass_universal_enabled;
static _Atomic bool trees_enabled, flowers_enabled, ground_enabled;
static _Atomic int tree_density = 100;
static _Atomic int tree_sway = 100;
static _Atomic int debris_amount;
static _Atomic int undergrowth_amount, undergrowth_distance = 12;
static _Atomic int leaf_amount, particles_amount;
static pthread_mutex_t grass_lock = PTHREAD_MUTEX_INITIALIZER;
static GrassSettings grass_snapshot;

GrassSettings settings_grass(void) {
    pthread_mutex_lock(&grass_lock);
    GrassSettings snapshot = grass_snapshot;
    pthread_mutex_unlock(&grass_lock);
    return snapshot;
}

void settings_remaster_publish(void) {
    instant_text_enabled = g_settings.instant_text;
    game_ao_enabled = g_settings.game_ao;
    water_vibrance = g_settings.remaster_water_vibrance;
    water_enabled = g_settings.remaster && g_settings.remaster_water;
    pthread_mutex_lock(&grass_lock);
    grass_snapshot = g_settings.painted_grass;
    pthread_mutex_unlock(&grass_lock);
    grass_enabled = g_settings.remaster && g_settings.remaster_grass;
    grass_universal_enabled = grass_enabled && g_settings.remaster_grass_universal;
    trees_enabled = g_settings.remaster && g_settings.remaster_trees;
    flowers_enabled = g_settings.remaster && g_settings.remaster_flowers;
    ground_enabled = g_settings.remaster && g_settings.remaster_ground;
    tree_density = trees_enabled ? g_settings.remaster_tree_density : 100;
    tree_sway = g_settings.remaster_tree_sway;
    undergrowth_distance = g_settings.remaster_undergrowth_distance;
    debris_amount = trees_enabled ? g_settings.remaster_debris_amount : 0;
    undergrowth_amount = trees_enabled && grass_enabled ? g_settings.remaster_undergrowth_amount : 0;
    particles_amount = g_settings.remaster ? g_settings.remaster_particles : 0;
    leaf_amount = trees_enabled && g_settings.remaster_falling_leaves ? particles_amount : 0;
    light_enabled = g_settings.remaster && g_settings.remaster_light;
    sun_shafts_enabled = g_settings.remaster && g_settings.remaster_sun_shafts;
}

bool settings_instant_text(void) { return instant_text_enabled; }
bool settings_game_ao(void) { return game_ao_enabled; }
int settings_water_vibrance(void) { return water_vibrance; }
bool settings_remaster_water(void) { return water_enabled; }
bool settings_remaster_grass(void) { return grass_enabled; }
bool settings_remaster_grass_universal(void) { return grass_universal_enabled; }
bool settings_remaster_trees(void) { return trees_enabled; }
bool settings_remaster_flowers(void) { return flowers_enabled; }
bool settings_remaster_ground(void) { return ground_enabled; }
int remaster_tree_density(void) { return tree_density; }
int settings_remaster_tree_sway(void) { return tree_sway; }
int remaster_debris_amount(void) { return debris_amount; }
int remaster_undergrowth_amount(void) { return undergrowth_amount; }
int remaster_undergrowth_distance(void) { return undergrowth_distance; }
int remaster_falling_leaves(void) { return leaf_amount; }
int settings_remaster_particles(void) { return particles_amount; }
int remaster_particles_amount(void) { return particles_amount; }
bool settings_remaster_light(void) { return light_enabled; }
bool settings_remaster_sun_shafts(void) { return sun_shafts_enabled; }

void settings_load(void) {
    static bool loaded;
    if (loaded) return;
    loaded = true;
    g_builtin = g_settings;
    if (read_settings(SETTINGS_FILE, &g_settings)) LOG("[settings] loaded %s\n", SETTINGS_FILE);
    settings_remaster_publish();
}

bool settings_defaults(const char *path, Settings *out) {
    settings_load();
    *out = g_builtin;
    bool there = path && read_settings(path, out);
    LOG("[settings] Restore Defaults: %s\n", there ? path : "the built-in values (no ceus-default.ini)");
    return there;
}

// ---- the picture settings, held while a menu's still picture is on the screen (settings.h)
static pthread_mutex_t g_picture_lock = PTHREAD_MUTEX_INITIALIZER;
static SettingsPicture g_picture;
static bool g_picture_held;
static double g_still_until;

static double clock_s(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}

static void picture_put(void) {  // (with the lock)
    g_settings.aspect = g_picture.aspect;
    g_settings.res_mode = g_picture.res_mode, g_settings.res_auto = g_picture.res_auto;
    g_picture_held = false;
}

SettingsPicture settings_picture(void) {
    pthread_mutex_lock(&g_picture_lock);
    SettingsPicture p = g_picture_held ? g_picture :
        (SettingsPicture){.aspect = g_settings.aspect, .res_mode = g_settings.res_mode, .res_auto = g_settings.res_auto};
    pthread_mutex_unlock(&g_picture_lock);
    return p;
}

void settings_picture_choose(SettingsPicture p) {
    pthread_mutex_lock(&g_picture_lock);
    g_picture = p, g_picture_held = true;
    if (clock_s() >= g_still_until) picture_put();
    pthread_mutex_unlock(&g_picture_lock);
}

void settings_picture_still(double seconds) {
    pthread_mutex_lock(&g_picture_lock);
    g_still_until = clock_s() + seconds;
    pthread_mutex_unlock(&g_picture_lock);
}

bool settings_picture_apply(bool now) {
    pthread_mutex_lock(&g_picture_lock);
    if (g_picture_held && (now || clock_s() >= g_still_until)) {
        picture_put();
        LOG("[settings] the menu is closed: resolution %s, aspect ratio %s\n", res_name(g_settings.res_mode),
            g_settings.aspect == ASPECT_ORIGINAL ? "16:9" : "unlocked");
    }
    bool held = g_picture_held;
    pthread_mutex_unlock(&g_picture_lock);
    return held;
}


static void write_settings(FILE *f) {
    fprintf(f, "# Ceus settings (change them in the game's settings screen or in Dittobyte Launcher)\n");
    SettingsPicture picture = settings_picture();  // (as chosen: it may not be in g_settings yet)
    fprintf(f, "aspect = %s\n", picture.aspect == ASPECT_ORIGINAL ? "original" : "unlocked");
    fprintf(f, "fullscreen = %d\n", g_settings.fullscreen);
    fprintf(f, "volume = %.2f\n", g_settings.volume);
    fprintf(f, "volume_v2 = 1\n");  // (the 300% default is in place: settings_load leaves 100% alone from now on)
    fprintf(f, "reverb = %d\n", g_settings.reverb);
    fprintf(f, "movie_audio = %d\n", g_settings.movie_audio);
    fprintf(f, "show_fps = %d\n", g_settings.show_fps);
    fprintf(f, "discord_presence = %d\n", g_settings.discord);
    fprintf(f, "frame_rate = %d\n", g_settings.frame_rate == 60 ? 60 : g_settings.frame_rate == 45 ? 45 : 30);
    fprintf(f, "remaster = %d\n", g_settings.remaster);
    fprintf(f, "remaster_water = %d\n", g_settings.remaster_water);
    fprintf(f, "remaster_water_vibrance = %d\n", g_settings.remaster_water_vibrance);
    fprintf(f, "remaster_grass = %d\n", g_settings.remaster_grass);
    fprintf(f, "remaster_grass_universal = %d\n", g_settings.remaster_grass_universal);
    fprintf(f, "remaster_trees = %d\n", g_settings.remaster_trees);
    fprintf(f, "remaster_flowers = %d\n", g_settings.remaster_flowers);
    fprintf(f, "remaster_ground = %d\n", g_settings.remaster_ground);
    fprintf(f, "remaster_tree_density = %d\n", g_settings.remaster_tree_density);
    fprintf(f, "remaster_tree_sway = %d\n", g_settings.remaster_tree_sway);
    fprintf(f, "remaster_debris_amount = %d\n", g_settings.remaster_debris_amount);
    fprintf(f, "remaster_undergrowth_amount = %d\n", g_settings.remaster_undergrowth_amount);
    fprintf(f, "remaster_undergrowth_distance = %d\n", g_settings.remaster_undergrowth_distance);
    fprintf(f, "remaster_falling_leaves = %d\n", g_settings.remaster_falling_leaves);
    fprintf(f, "remaster_particles = %d\n", g_settings.remaster_particles);
    fprintf(f, "remaster_light = %d\n", g_settings.remaster_light);
    fprintf(f, "remaster_sun_shafts = %d\n", g_settings.remaster_sun_shafts);
    fprintf(f, "remaster_grass_wind = %g\n", g_settings.painted_grass.wind);
    fprintf(f, "remaster_grass_gust = %d\n", g_settings.painted_grass.gust);
    fprintf(f, "remaster_grass_speed = %d\n", g_settings.painted_grass.speed);
    fprintf(f, "remaster_grass_distance = %d\n", g_settings.painted_grass.distance);
    fprintf(f, "remaster_grass_height = %d\n", g_settings.painted_grass.height);
    fprintf(f, "remaster_grass_vibrance = %d\n", g_settings.painted_grass.vibrance);
    fprintf(f, "remaster_grass_colour = %s\n", grass_colours[g_settings.painted_grass.colour]);
    fprintf(f, "remaster_grass_ground = %d\n", g_settings.painted_grass.ground);
    fprintf(f, "aniso16 = %d\n", g_settings.aniso16);
    fprintf(f, "hdr = %d\n", g_settings.hdr);
    fprintf(f, "hdr_peak_nits = %d\n", g_settings.hdr_peak);
    fprintf(f, "hdr_paper_white_nits = %d\n", g_settings.hdr_paper);
    fprintf(f, "vsync = %d\n", g_settings.vsync == 1 ? 1 : 0);
    fprintf(f, "present_mode = %s\n", g_settings.vsync == 1 ? "fifo" : "mailbox");
    {
        static const char *const names[GPU_COMPAT_N] = {"gpu_dynamic_vertex", "gpu_overlap", "gpu_straight_shaders", "gpu_xfb_mirror",
            "gpu_robust_access", "gpu_texture_prefetch", "gpu_prepare_shaders", "gpu_pages_outside"};
        for (int i = 0; i < GPU_COMPAT_N; i++)
            fprintf(f, "%s = %s\n", names[i], g_settings.gpu_compat[i] == GPU_ON ? "on" : g_settings.gpu_compat[i] == GPU_OFF ? "off" : "auto");
    }
    fprintf(f, "tex_hd = %d\n", g_settings.tex_hd);
    fprintf(f, "shadow_resolution = %d\n", g_settings.shadow_res);
    fprintf(f, "shadow_soft = %d\n", g_settings.shadow_soft);
    fprintf(f, "shadow_sharpness = %d\n", g_settings.shadow_sharp);
    fprintf(f, "shadow_tall_casters = %d\n", g_settings.shadow_tall_casters);
    if (g_settings.shadow_distance >= 1.0f) fprintf(f, "shadow_distance = %.2f\n", g_settings.shadow_distance);
    else fprintf(f, "shadow_distance = auto\n");
    fprintf(f, "shadow_cascades = %d\n", g_settings.shadow_cascades == 4 ? 4 : 2);
    fprintf(f, "instant_text = %d\n", g_settings.instant_text);
    fprintf(f, "game_ao = %d\n", g_settings.game_ao);
    fprintf(f, "tex_dump = %d\n", g_settings.tex_dump);
    fprintf(f, "antialias = %s\n", g_settings.antialias == AA_SMAA ? "smaa" : "off");
    fprintf(f, "sharpening = %s\n", sharpen_names[g_settings.sharpen >= 0 && g_settings.sharpen < SHARPEN_N ? g_settings.sharpen : 0]);
    fprintf(f, "temporal_aa = %s\n", g_settings.taa == 2 ? "fsr3" : g_settings.taa == 1 ? "fsr2" : "game");
    fprintf(f, "resolution = %s\n", res_name(picture.res_mode));
    fprintf(f, "battle_abxy_position = %d\n", g_settings.battle_abxy_position);
    fprintf(f, "xbox_attack_layout = %d\n", g_settings.xbox_attack_layout);
    static const char *const mouse_cam[] = {"off", "hold", "captured"};
    fprintf(f, "mouse_camera = %s\nmouse_sens = %.2f\n", mouse_cam[g_settings.mouse_camera <= 2 ? g_settings.mouse_camera : 2],
            g_settings.mouse_sens);
    fprintf(f, "rumble = %d\n", g_settings.rumble);
    fprintf(f, "rumble_strength = %d\n", g_settings.rumble_strength);
    fprintf(f, "background_input = %d\n", g_settings.bg_input);
    fprintf(f, "rstick_snap = %d\n", g_settings.rstick_snap);
    static const char *const prompts[] = {"auto", "nintendo", "xbox", "playstation", "keyboard", "steamdeck"};
    fprintf(f, "prompts = %s\n", prompts[g_settings.prompts <= 5 ? g_settings.prompts : 0]);
    fprintf(f, "menu_confirm = %s\n", g_settings.menu_confirm == MENU_CONFIRM_CONTROLLER ? "controller" : "game");
    fprintf(f, "language = %s\n", g_language_codes[g_settings.language > LANG_AUTO && g_settings.language < N_LANGUAGES
                                                     ? g_settings.language : LANG_AUTO]);
    fprintf(f, "screen_filter = %s\n", k_screen_filter_keys[g_settings.screen_filter]);
    fprintf(f, "draw_distance = %s\n", k_draw_distance_keys[g_settings.draw_distance]);
    fprintf(f, "fov = %d\n", g_settings.fov >= FOV_MIN && g_settings.fov <= FOV_MAX ? g_settings.fov : FOV_DEFAULT);
    bind_settings_save(f);
    static const char *const ui_lang[] = {"auto", "en", "pt"};
    fprintf(f, "launcher_language = %s\n", ui_lang[g_settings.ui_lang <= UI_LANG_PT ? g_settings.ui_lang : 0]);
}

#ifdef _WIN32
__declspec(dllimport) int __stdcall MoveFileExA(const char *from, const char *to, unsigned long flags);
#endif
// Any thread. Written beside the file, then moved over it: a crash leaves the old file or the new one, never half of one
void settings_save(void) {
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&lock);
    char tmp[4096];
    int n = snprintf(tmp, sizeof tmp, "%s.tmp", SETTINGS_FILE);
    FILE *f = n < (int)sizeof tmp ? fopen(tmp, "w") : NULL;
    bool ok = f != NULL;
    if (f) {
        write_settings(f);
        ok = !ferror(f) && fflush(f) == 0 && fsync(fileno(f)) == 0;
        ok &= fclose(f) == 0;
#ifdef _WIN32
        ok = ok && MoveFileExA(tmp, SETTINGS_FILE, 1 | 8);  // MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH
#else
        ok = ok && rename(tmp, SETTINGS_FILE) == 0;
#endif
        if (!ok) remove(tmp);
    }
    if (!ok) LOG("[settings] cannot write %s\n", SETTINGS_FILE);
    pthread_mutex_unlock(&lock);
}

#ifdef _WIN32
__declspec(dllimport) unsigned short __stdcall GetUserDefaultUILanguage(void);
#elif defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#endif
// the system's display language is Portuguese (asked once)
static bool system_is_portuguese(void) {
    static int pt = -1;
    if (pt >= 0) return pt;
#ifdef _WIN32
    pt = (GetUserDefaultUILanguage() & 0x3ff) == 0x16;  // (LANG_PORTUGUESE, any region)
#elif defined(__APPLE__)
    pt = 0;
    CFArrayRef langs = CFLocaleCopyPreferredLanguages();
    if (langs && CFArrayGetCount(langs) > 0) {
        char b[16] = "";
        CFStringGetCString((CFStringRef)CFArrayGetValueAtIndex(langs, 0), b, sizeof b, kCFStringEncodingUTF8);
        pt = !strncmp(b, "pt", 2);
    }
    if (langs) CFRelease(langs);
#else
    pt = 0;
    const char *const vars[] = {"LANGUAGE", "LC_ALL", "LC_MESSAGES", "LANG"};
    for (int i = 0; i < 4; i++) {
        const char *e = getenv(vars[i]);
        if (e && *e) { pt = !strncmp(e, "pt", 2); break; }
    }
#endif
    return pt;
}

bool settings_ui_portuguese(void) {
    return g_settings.ui_lang == UI_LANG_PT || (g_settings.ui_lang == UI_LANG_AUTO && system_is_portuguese());
}

bool settings_list_has(const char *list, const char *name) {
    size_t n = strlen(name);
    for (const char *p = list; p && *p;) {
        const char *bar = strchr(p, '|');
        size_t k = bar ? (size_t)(bar - p) : strlen(p);
        if (k == n && !strncmp(p, name, n)) return true;
        p = bar ? bar + 1 : NULL;
    }
    return false;
}

/// True on a Steam Deck (DMI vendor "Valve"): "Auto" button icons then use the Deck's own names (L1 R1 L2 R2 L3 R3).
int settings_on_steam_deck(void) {
    static int deck = -1;
    if (deck < 0) {
        char v[32] = "";
        FILE *f = fopen("/sys/class/dmi/id/sys_vendor", "r");
        if (f) { if (!fgets(v, sizeof v, f)) v[0] = 0; fclose(f); }
        deck = !strncmp(v, "Valve", 5);
    }
    return deck;
}
