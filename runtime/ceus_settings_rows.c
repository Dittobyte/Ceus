// Ceus's own settings in the game's settings screen, through the same API mods use (runtime/settings_api.h). The values
// stay in g_settings / ceus.ini (runtime/settings.c): get and set below read and write them there, on_change applies
// what doesn't follow by itself. Descriptions: two lines of 48 characters, with what the screen adds to them ("Not
// available right now.", "Restart the game to use this."): tools/test_settings_api.py checks every one in both languages.
// "Restore Defaults" gives what a new player starts with: the values of the release's ceus-default.ini
// (runtime/paths.c copies it for them), and .default_value for all of them only when that file isn't there.
// Switch button and stick bindings live on the Controls tab (CEUS_SETTING_KEY) and stay in ceus.ini.
#include <SDL3/SDL.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "input_bind.h"
#include "paths.h"
#include "settings.h"
#include "settings_api.h"
#include "remaster/remaster_mesh.h"
#include "hle/light_values.h"

#define TR(en, pt) UI_TR(en, pt)
#define LEN(a) ((int)(sizeof(a) / sizeof *(a)))
#define CHOICES(a) .type = CEUS_SETTING_CHOICE, .choices = (a), .choice_count = LEN(a)
#define TOGGLE .type = CEUS_SETTING_TOGGLE
// a field of g_settings as the entry's value
#define BOOL(field) .get = get_bool, .set = set_bool, .user = &g_settings.field
#define INT(field) .get = get_int, .set = set_int, .user = &g_settings.field
#define VIA(name) .get = get_##name, .set = set_##name
#define ADD(...) add((CeusSetting){.size = sizeof(CeusSetting), __VA_ARGS__})
#define ADD_ELSEWHERE(...) ceus_settings_add(&(CeusSetting){.size = sizeof(CeusSetting), __VA_ARGS__})  // (its value isn't in g_settings)

void menu_apply_fullscreen(void);         // runtime/ui/menu.mm
void input_apply_background(void);        // runtime/hle/input.c
bool instant_text_available(void);        // runtime/hle/instant_text.c
bool discord_presence_available(void);    // runtime/discord_presence.c
void discord_presence_start(void);        // runtime/discord_presence.c
#ifndef __APPLE__
int vk_hdr_state(void);                   // runtime/nvn/vulkan/device.c: 0 the display isn't in HDR mode
#endif
// runtime/ceus_cheats.c
void ceus_cheats_load(void);
int ceus_cheats_count(void);
const char *ceus_cheats_name(int i);
bool ceus_cheats_is_code(int i), ceus_cheats_is_master(int i), ceus_cheats_is_bad(int i), ceus_cheats_is_incompatible(int i);
bool ceus_cheats_on(int i);
void ceus_cheats_set(int i, bool on);

static Settings g_defaults;
static bool g_have_defaults;
static _Thread_local const Settings *g_from = &g_settings;  // what the get_* below read: g_defaults for a moment in add

static void add(CeusSetting s) {
    if (g_have_defaults && s.get) {
        g_from = &g_defaults;
        s.default_value = s.get(s.user);
        g_from = &g_settings;
    }
    ceus_settings_add(&s);
}

// (ceus.ini, written by settings_api.c's worker when the changes pause: never on the game's thread)
static void save_later(void) { settings_later(SETTINGS_LATER_INI); }

static const void *field(void *u) { return (const char *)g_from + ((char *)u - (char *)&g_settings); }
static double get_bool(void *u) { return *(const bool *)field(u); }
static void set_bool(double v, void *u) { *(bool *)u = v != 0; save_later(); }
static double get_int(void *u) { return *(const int *)field(u); }
static void set_int(double v, void *u) { *(int *)u = (int)v; save_later(); }

static int nearest(const int *list, int n, int v) {
    int best = 0;
    for (int i = 1; i < n; i++) if (abs(list[i] - v) < abs(list[best] - v)) best = i;
    return best;
}
// A number that only takes the values of a list: the entry is the place in it
#define LISTED(name, field, ...)                                                                       \
    static const int k_##name[] = {__VA_ARGS__};                                                       \
    static double get_##name(void *u) { return nearest(k_##name, LEN(k_##name), g_from->field); }     \
    static void set_##name(double v, void *u) { g_settings.field = k_##name[(int)v]; save_later(); }

// ------------------------------------------------------------------ video
static void on_fullscreen(const char *id, double v, void *u) { menu_apply_fullscreen(); }

static const int k_res[] = {RES_DYNAMIC, RES_MATCH, RES_720, 1, RES_X15, 2};
static int g_res_custom = -1;  // old value with no choice in the new menu (e.g. 75%, 3x), kept until changed
static char g_res_custom_text[40];

static void res_labels(const char *out[7]) {
    out[0] = TR("Auto (recommended)", "Auto (recomendado)");
    out[1] = TR("Display", "Tela");
    out[2] = "720p";
    out[3] = "1080p";
    out[4] = "1440p";
    out[5] = "4K";
    out[6] = g_res_custom_text;
}

static double get_res(void *u) {
    int mode = g_from == &g_settings ? settings_picture().res_mode : g_from->res_mode;
    for (int i = 0; i < LEN(k_res); i++) if (k_res[i] == mode) return i;
    if (g_from == &g_settings && g_res_custom >= 0 && mode == g_res_custom) return LEN(k_res);
    return 0;  // (Auto)
}
// (these two change the size of the picture: not before the menu is closed, settings.h)
static void set_res(double v, void *u) {
    int idx = (int)v;
    SettingsPicture p = settings_picture();
    if (idx >= 0 && idx < LEN(k_res)) {
        p.res_mode = k_res[idx], p.res_auto = false;
        if (g_res_custom >= 0) {
            g_res_custom = -1;
            const char *labels[7];
            res_labels(labels);
            ceus_settings_set_choices("ceus.resolution", labels, NULL, LEN(k_res));
        }
    } else if (g_res_custom >= 0) {
        p.res_mode = g_res_custom, p.res_auto = false;
    }
    settings_picture_choose(p), save_later();
}
static double get_aspect(void *u) { return g_from == &g_settings ? settings_picture().aspect : g_from->aspect; }
static void set_aspect(double v, void *u) {
    SettingsPicture p = settings_picture();
    p.aspect = (int)v;
    settings_picture_choose(p), save_later();
}

#ifndef __APPLE__
static double get_vsync(void *u) { return g_from->vsync == 1 ? 1 : 0; }
static void set_vsync(double v, void *u) { g_settings.vsync = v != 0 ? 1 : 0, g_settings.present_fifo = g_settings.vsync == 1; save_later(); }
static bool hdr_can(void *u) { return vk_hdr_state() > 0 || g_settings.hdr; }  // (on: it can always be turned off)
static bool hdr_on(void *u) { return g_settings.hdr; }

static const int k_hdr_peak[] = {400, 600, 800, 1000, 1500};
static int g_hdr_peak_custom = -1;
static char g_hdr_peak_custom_text[40];
static const char *const k_hdr_peak_labels[] = {"400 nits", "600 nits", "800 nits", "1000 nits", "1500 nits"};
static double get_hdr_peak(void *u) {
    int v = g_from->hdr_peak;
    for (int i = 0; i < LEN(k_hdr_peak); i++) if (k_hdr_peak[i] == v) return i;
    if (g_from == &g_settings && g_hdr_peak_custom >= 0 && v == g_hdr_peak_custom) return LEN(k_hdr_peak);
    return nearest(k_hdr_peak, LEN(k_hdr_peak), v);
}
static void set_hdr_peak(double v, void *u) {
    int idx = (int)v;
    if (idx >= 0 && idx < LEN(k_hdr_peak)) {
        g_settings.hdr_peak = k_hdr_peak[idx];
        if (g_hdr_peak_custom >= 0) {
            g_hdr_peak_custom = -1;
            ceus_settings_set_choices("ceus.hdr_peak", k_hdr_peak_labels, NULL, LEN(k_hdr_peak));
        }
    } else if (g_hdr_peak_custom >= 0) {
        g_settings.hdr_peak = g_hdr_peak_custom;
    }
    save_later();
}

static const int k_hdr_paper[] = {100, 150, 200, 250, 300};
static int g_hdr_paper_custom = -1;
static char g_hdr_paper_custom_text[40];
static const char *const k_hdr_paper_labels[] = {"100 nits", "150 nits", "200 nits", "250 nits", "300 nits"};
static double get_hdr_paper(void *u) {
    int v = g_from->hdr_paper;
    for (int i = 0; i < LEN(k_hdr_paper); i++) if (k_hdr_paper[i] == v) return i;
    if (g_from == &g_settings && g_hdr_paper_custom >= 0 && v == g_hdr_paper_custom) return LEN(k_hdr_paper);
    return nearest(k_hdr_paper, LEN(k_hdr_paper), v);
}
static void set_hdr_paper(double v, void *u) {
    int idx = (int)v;
    if (idx >= 0 && idx < LEN(k_hdr_paper)) {
        g_settings.hdr_paper = k_hdr_paper[idx];
        if (g_hdr_paper_custom >= 0) {
            g_hdr_paper_custom = -1;
            ceus_settings_set_choices("ceus.hdr_paper", k_hdr_paper_labels, NULL, LEN(k_hdr_paper));
        }
    } else if (g_hdr_paper_custom >= 0) {
        g_settings.hdr_paper = g_hdr_paper_custom;
    }
    save_later();
}

#define CEUS_ENABLE_45FPS 1  // 0 leaves the choice out of the menu
#if defined(__x86_64__) || defined(_M_X64)
#if CEUS_ENABLE_45FPS
LISTED(frame_rate, frame_rate, 30, 45, 60)
#else
LISTED(frame_rate, frame_rate, 30, 60)
#endif
#endif
#endif

static void video(void) {
    ADD(.id = "ceus.fullscreen", .tab = "video", .label = TR("Fullscreen", "Tela cheia"), TOGGLE, BOOL(fullscreen),
        .description = TR("Fills the screen. F11 and Alt+Enter do the same.", "Ocupa a tela toda. F11 e Alt+Enter fazem o mesmo."),
        .on_change = on_fullscreen);
    const char *aspects[] = {TR("Unlocked (ultrawide)", "Livre (ultrawide)"), TR("Original 16:9", "16:9 original")};
    ADD(.id = "ceus.aspect", .tab = "video", .label = TR("Aspect ratio", "Proporção"), CHOICES(aspects), VIA(aspect),
        .description = TR("Unlocked fills the window. Original adds bars. Applies when the menu closes.",
                          "Livre ocupa a janela. Original usa barras. Vale ao fechar o menu."),
        .default_value = ASPECT_UNLOCKED);
#ifndef __APPLE__
#if defined(__x86_64__) || defined(_M_X64)
#if CEUS_ENABLE_45FPS
    const char *fps[] = {"30", "45", "60"};
    ADD(.id = "ceus.frame_rate", .tab = "video", .label = TR("Frame rate", "Taxa de quadros"), CHOICES(fps), VIA(frame_rate),
        .flags = CEUS_SETTING_RESTART, .default_value = 0,
        .description = TR("60 is smoothest. 45 suits handhelds with VRR.",
                          "60 é mais fluido. 45 é para portáteis com VRR."));
#else
    const char *fps[] = {"30", "60"};
    ADD(.id = "ceus.frame_rate", .tab = "video", .label = TR("Frame rate", "Taxa de quadros"), CHOICES(fps), VIA(frame_rate),
        .flags = CEUS_SETTING_RESTART, .default_value = 0,
        .description = TR("60 is smoother and needs a faster PC.",
                          "60 é mais fluido e exige um PC mais rápido."));
#endif
#endif
#endif
    int cur_res = settings_picture().res_mode;
    bool res_std = false;
    for (int i = 0; i < LEN(k_res); i++) if (k_res[i] == cur_res) res_std = true;
    g_res_custom = res_std ? -1 : cur_res;
    if (g_res_custom >= 0) snprintf(g_res_custom_text, sizeof g_res_custom_text, TR("Custom (%s)", "Personalizado (%s)"), settings_res_name(g_res_custom));
    const char *res[7];
    res_labels(res);
    ADD(.id = "ceus.resolution", .tab = "video", .label = TR("Resolution", "Resolução"),
        .type = CEUS_SETTING_CHOICE, .choices = res, .choice_count = g_res_custom >= 0 ? LEN(k_res) + 1 : LEN(k_res), VIA(res),
        .description = TR("Auto starts at display size and lowers only when needed. Applies when menu closes.",
                          "Auto começa na tela e baixa só quando precisa. Vale ao fechar o menu."),
        .default_value = 0);
#ifndef __APPLE__
    const char *vs[] = {TR("Off", "Desligado"), TR("On", "Ligado")};
    ADD(.id = "ceus.vsync", .tab = "video", .label = "VSync", CHOICES(vs), VIA(vsync),
        .description = TR("Off lowers latency. On locks frames to the display refresh.",
                          "Desligado reduz latência. Ligado trava na taxa da tela."));
    ADD(.id = "ceus.hdr", .tab = "video", .label = "HDR", TOGGLE, BOOL(hdr), .enabled = hdr_can,
        .description = TR("Brighter highlights. Needs HDR turned on in the system.",
                          "Pontos claros mais brilhantes. Precisa do HDR ligado no sistema."));
    bool pk_std = false, pw_std = false;
    for (int i = 0; i < LEN(k_hdr_peak); i++) if (k_hdr_peak[i] == g_settings.hdr_peak) pk_std = true;
    for (int i = 0; i < LEN(k_hdr_paper); i++) if (k_hdr_paper[i] == g_settings.hdr_paper) pw_std = true;
    g_hdr_peak_custom = pk_std ? -1 : g_settings.hdr_peak;
    g_hdr_paper_custom = pw_std ? -1 : g_settings.hdr_paper;
    const char *peaks[6], *papers[6];
    for (int i = 0; i < 5; i++) peaks[i] = k_hdr_peak_labels[i], papers[i] = k_hdr_paper_labels[i];
    if (g_hdr_peak_custom >= 0) {
        snprintf(g_hdr_peak_custom_text, sizeof g_hdr_peak_custom_text, TR("Custom (%d nits)", "Personalizado (%d nits)"), g_hdr_peak_custom);
        peaks[5] = g_hdr_peak_custom_text;
    }
    if (g_hdr_paper_custom >= 0) {
        snprintf(g_hdr_paper_custom_text, sizeof g_hdr_paper_custom_text, TR("Custom (%d nits)", "Personalizado (%d nits)"), g_hdr_paper_custom);
        papers[5] = g_hdr_paper_custom_text;
    }
    ADD(.id = "ceus.hdr_peak", .tab = "video", .label = TR("HDR peak brightness", "Brilho máximo do HDR"),
        .type = CEUS_SETTING_CHOICE, .choices = peaks, .choice_count = g_hdr_peak_custom >= 0 ? 6 : 5,
        VIA(hdr_peak), .visible = hdr_on, .default_value = 1,
        .description = TR("The brightest highlights. Use your display's peak brightness or a little less.",
                          "Os pontos mais claros. Use o brilho máximo da sua tela ou um pouco menos."));
    ADD(.id = "ceus.hdr_paper", .tab = "video", .label = TR("HDR menu brightness", "Brilho dos menus no HDR"),
        .type = CEUS_SETTING_CHOICE, .choices = papers, .choice_count = g_hdr_paper_custom >= 0 ? 6 : 5,
        VIA(hdr_paper), .visible = hdr_on, .default_value = 2,
        .description = TR("The brightness of white in menus and in the normal parts of the picture.",
                          "O brilho do branco nos menus e nas partes normais da imagem."));
#endif
    ADD(.id = "ceus.show_fps", .tab = "video", .label = TR("Show FPS", "Mostrar FPS"), TOGGLE, BOOL(show_fps),
        .description = TR("Shows the frame rate in the top right corner.", "Mostra a taxa de quadros no canto superior direito."));
}

// ------------------------------------------------------------------ graphics
static void on_draw_distance(const char *id, double v, void *u) { settings_later(SETTINGS_LATER_DRAW); }
static void on_remaster(const char *id, double v, void *u) { settings_remaster_publish(); }
static bool game_ao_visible(void *u) { (void)u; return light_ao_available(); }

static const int k_shadows[] = {1, 2, 4};
static int g_shadow_custom = -1;
static char g_shadow_custom_text[32];
static void shadow_labels(const char *out[4]) {
    out[0] = TR("Standard", "Padrão");
    out[1] = TR("High", "Alta");
    out[2] = "Ultra";
    out[3] = g_shadow_custom_text;
}
static double get_shadows(void *u) {
    int v = g_from->shadow_res;
    for (int i = 0; i < LEN(k_shadows); i++) if (k_shadows[i] == v) return i;
    if (g_from == &g_settings && g_shadow_custom >= 0 && v == g_shadow_custom) return LEN(k_shadows);
    return nearest(k_shadows, LEN(k_shadows), v);
}
static void set_shadows(double v, void *u) {
    int idx = (int)v;
    if (idx >= 0 && idx < LEN(k_shadows)) {
        g_settings.shadow_res = g_settings.shadow_sharp = k_shadows[idx];
        g_settings.shadow_res_auto = g_settings.shadow_sharp_auto = false;
        if (g_shadow_custom >= 0) {
            g_shadow_custom = -1;
            const char *labels[4];
            shadow_labels(labels);
            ceus_settings_set_choices("ceus.shadow_resolution", labels, NULL, LEN(k_shadows));
        }
    } else if (g_shadow_custom >= 0) {
        g_settings.shadow_res = g_shadow_custom;
        g_settings.shadow_res_auto = false;
    }
    save_later();
}

static bool g_smooth_custom;
static void smooth_labels(const char *out[4]) {
    out[0] = TR("Off (game's)", "Desligado (do jogo)");
    out[1] = "SMAA";
    out[2] = "FSR";
    out[3] = TR("Custom (FSR 3.1)", "Personalizado (FSR 3.1)");
}
static double get_smoothing(void *u) {
    if (g_from->taa == 2 && g_from == &g_settings && g_smooth_custom) return 3;
    if (g_from->taa >= 1) return 2;
    if (g_from->antialias == AA_SMAA) return 1;
    return 0;
}
static void set_smoothing(double v, void *u) {
    int idx = (int)v;
    if (idx == 3 && g_smooth_custom) {
        g_settings.antialias = AA_OFF, g_settings.taa = 2;
    } else {
        if (idx == 2) g_settings.antialias = AA_OFF, g_settings.taa = 1;
        else if (idx == 1) g_settings.antialias = AA_SMAA, g_settings.taa = 0;
        else g_settings.antialias = AA_OFF, g_settings.taa = 0;
        if (g_smooth_custom) {
            g_smooth_custom = false;
            const char *labels[4];
            smooth_labels(labels);
            ceus_settings_set_choices("ceus.smoothing", labels, NULL, 3);
        }
    }
    save_later();
}

static void graphics(void) {
    const char *dd[] = {TR("Standard (1x)", "Padrão (1x)"), TR("High (2.5x)", "Alta (2.5x)"), "Ultra (4x)"};
    ADD(.id = "ceus.draw_distance", .tab = "graphics", .label = TR("Draw distance", "Distância de visão"), CHOICES(dd),
        INT(draw_distance), .on_change = on_draw_distance, .default_value = DRAW_DISTANCE_HIGH,
        .description = TR("How far away Pokémon, people and trees are drawn. Standard is the Switch's.",
                          "Até onde Pokémon, pessoas e árvores aparecem. Padrão é a do Switch."));
    ADD(.id = "ceus.fov", .tab = "graphics", .label = TR("Field of view", "Campo de visão"), .type = CEUS_SETTING_SLIDER,
        .min = FOV_MIN, .max = FOV_MAX, .step = 5, .format = "%d°", .default_value = FOV_DEFAULT, INT(fov),
        .description = TR("How much the camera sees. Lower is closer, higher is wider.",
                          "O quanto a câmera enxerga. Menor aproxima, maior afasta."));
    bool sh_std = false;
    for (int i = 0; i < LEN(k_shadows); i++) if (k_shadows[i] == g_settings.shadow_res) sh_std = true;
    g_shadow_custom = sh_std ? -1 : g_settings.shadow_res;
    if (g_shadow_custom >= 0) snprintf(g_shadow_custom_text, sizeof g_shadow_custom_text, TR("Custom (%dx)", "Personalizado (%dx)"), g_shadow_custom);
    const char *sh[4];
    shadow_labels(sh);
    ADD(.id = "ceus.shadow_resolution", .tab = "graphics", .label = TR("Shadows", "Sombras"),
        .type = CEUS_SETTING_CHOICE, .choices = sh, .choice_count = g_shadow_custom >= 0 ? 4 : 3,
        VIA(shadows), .flags = CEUS_SETTING_RESTART, .default_value = 0,
        .description = TR("Shadow detail and edge sharpness. Ultra uses more GPU memory.",
                          "Detalhe e nitidez das sombras. Ultra usa mais memória da GPU."));
    ADD(.id = "ceus.shadow_soft", .tab = "graphics", .label = TR("Soft shadows", "Sombras suaves"), TOGGLE,
        BOOL(shadow_soft), .flags = CEUS_SETTING_RESTART, .default_value = 0,
        .description = TR("Softens shadow edges and transitions.",
                          "Suaviza bordas e transições das sombras."));
    ADD(.id = "ceus.game_ao", .tab = "graphics", .label = TR("Ambient occlusion", "Oclusão ambiente"), TOGGLE,
        BOOL(game_ao), .on_change = on_remaster, .visible = game_ao_visible, .default_value = 0,
        .description = TR("Soft shadows in corners and where things touch the ground.",
                          "Sombras suaves nos cantos e onde as coisas tocam o chão."));
    g_smooth_custom = g_settings.taa == 2;
    const char *sm[4];
    smooth_labels(sm);
    ADD(.id = "ceus.smoothing", .tab = "graphics", .label = TR("Smoothing", "Suavização"),
        .type = CEUS_SETTING_CHOICE, .choices = sm, .choice_count = g_smooth_custom ? 4 : 3,
        VIA(smoothing), .default_value = 0,
        .description = TR("Off uses the game's own. SMAA softens edges. FSR reduces flicker.",
                          "Desligado usa a do jogo. SMAA suaviza bordas. FSR reduz tremor."));
#ifndef __APPLE__
    const char *sharpen[] = {"Auto", TR("Off", "Desligada"), TR("Low", "Baixa"), TR("Medium", "Média"), TR("High", "Alta")};
    ADD(.id = "ceus.sharpening", .tab = "graphics", .label = TR("Sharpening", "Nitidez"), CHOICES(sharpen), INT(sharpen),
        .default_value = SHARPEN_AUTO, .description = TR("Makes the picture crisper. Auto: only when scaling up.",
                                                         "Deixa a imagem mais nítida. Auto: só ao ampliar a imagem."));
#endif
    const char *tex[] = {TR("Original", "Originais"), "HD"};
    ADD(.id = "ceus.tex_hd", .tab = "graphics", .label = TR("Textures", "Texturas"), CHOICES(tex), BOOL(tex_hd), .default_value = 1,
        .description = TR("HD uses the texture pack in textures/hd where it has one, and more GPU memory.",
                          "HD usa o pacote em textures/hd onde houver, e mais memória da GPU."));
    const char *filtering[] = {TR("Game's", "Do jogo"), TR("High (16x)", "Alta (16x)")};
    ADD(.id = "ceus.aniso16", .tab = "graphics", .label = TR("Texture filtering", "Filtragem de texturas"), CHOICES(filtering),
        BOOL(aniso16), .default_value = 1,
        .description = TR("High keeps the ground and walls sharp at a distance.",
                          "Alta mantém o chão e as paredes nítidos de longe."));
    const char *filters[] = {TR("Off (original)", "Desligado (original)"), "Game Boy", "Game Boy Color",
                             TR("Grayscale", "Escala de cinza"), TR("Hisui Vibrant", "Hisui Vívido"),
                             TR("Hisui Cinematic", "Hisui Cinematográfico")};
    ADD(.id = "ceus.screen_filter", .tab = "graphics", .label = TR("Color filter", "Filtro de cores"), CHOICES(filters),
        INT(screen_filter), .default_value = 4,
        .description = TR("Colors over the whole picture. The Hisui filters clear the game's gray haze.",
                          "Cores sobre toda a imagem. Os filtros Hisui tiram a névoa cinza do jogo."));
}

// ------------------------------------------------------------------ remaster
#ifndef __APPLE__
static bool remaster_enabled(void *u) { return g_settings.remaster; }
static bool trees_enabled(void *u) { return remaster_enabled(u) && g_settings.remaster_trees; }
static bool water_enabled(void *u) { return g_settings.remaster && g_settings.remaster_water; }
static bool grass_enabled(void *u) { return g_settings.remaster && g_settings.remaster_grass; }
static bool undergrowth_enabled(void *u) { return grass_enabled(u) && g_settings.remaster_trees; }
static double get_wind(void *u) { return g_from->painted_grass.wind; }
static void set_wind(double v, void *u) { g_settings.painted_grass.wind = v; save_later(); }

static void remaster(void) {
    ADD(.id = "ceus.remaster", .tab = "remaster", .label = TR("Graphics remaster", "Remasterização gráfica"),
        TOGGLE, BOOL(remaster), .on_change = on_remaster,
        .description = TR("Turns on the painted remaster features below.",
                          "Ativa os recursos de remasterização pintada abaixo."));
    const char *painted[] = {"Original", TR("Painted", "Pintada")};
    ADD(.id = "ceus.remaster_light", .tab = "remaster", .label = TR("Light", "Luz"), CHOICES(painted),
        BOOL(remaster_light), .on_change = on_remaster, .default_value = 0, .enabled = remaster_enabled,
        .description = TR("Clearer sky, cooler shade and a softer distance.",
                          "Céu mais limpo, sombras frias e distância suave."));
    ADD(.id = "ceus.remaster_sun_shafts", .tab = "remaster", .label = TR("Sun shafts", "Raios de sol"), TOGGLE,
        BOOL(remaster_sun_shafts), .on_change = on_remaster, .default_value = 0, .enabled = remaster_enabled,
        .description = TR("Adds soft sunbeams through trees and hills.",
                          "Adiciona raios de sol entre árvores e colinas."));
    ADD(.id = "ceus.remaster_water", .tab = "remaster", .label = TR("Water", "Água"), CHOICES(painted),
        BOOL(remaster_water), .on_change = on_remaster,
        .default_value = 1, .enabled = remaster_enabled,
        .description = TR("Painted water surface with shore foam and movement rings.",
                          "Superfície pintada com espuma na margem e ondas de movimento."));
    ADD(.id = "ceus.remaster_water_vibrance", .tab = "remaster", .label = TR("Water vibrance", "Vivacidade da água"),
        .type = CEUS_SETTING_SLIDER, .min = 0, .max = 200, .step = 5, .format = "%d%%", .default_value = 70,
        INT(remaster_water_vibrance), .enabled = water_enabled, .on_change = on_remaster,
        .description = TR("Changes the intensity of the water colors.", "Ajusta a intensidade das cores da água."));

    ADD(.id = "ceus.remaster_trees", .tab = "remaster", .label = TR("Trees", "Árvores"), CHOICES(painted),
        BOOL(remaster_trees), .on_change = on_remaster, .default_value = 1, .enabled = remaster_enabled,
        .description = TR("Use painted scenery trees.", "Usa árvores pintadas no cenário."));
    ADD(.id = "ceus.remaster_tree_density", .tab = "remaster", .label = TR("Tree density", "Densidade de árvores"),
        .type = CEUS_SETTING_SLIDER, .min = 100, .max = REMASTER_TREE_DENSITY_MAX, .step = 1, .format = "%d%%",
        INT(remaster_tree_density), .enabled = trees_enabled, .default_value = 100, .flags = CEUS_SETTING_RESTART,
        .on_change = on_remaster, .description = TR("Adds trees to open land. Each area has a limit.",
                                                    "Adiciona árvores. Cada área tem um limite."));
    ADD(.id = "ceus.remaster_tree_sway", .tab = "remaster", .label = TR("Tree sway", "Balanço das árvores"),
        .type = CEUS_SETTING_SLIDER, .min = 0, .max = 300, .step = 10, .format = "%d%%", .default_value = 100,
        INT(remaster_tree_sway), .enabled = trees_enabled, .on_change = on_remaster,
        .description = TR("Sets how much trees sway in the wind. 0% turns sway off.",
                          "Ajusta quanto as árvores balançam ao vento. 0% desativa."));
    ADD(.id = "ceus.remaster_debris_amount", .tab = "remaster", .label = TR("Logs and rocks", "Troncos e pedras"),
        .type = CEUS_SETTING_SLIDER, .min = 0, .max = 200, .step = 5, .format = "%d%%", .default_value = 100,
        INT(remaster_debris_amount), .enabled = trees_enabled, .flags = CEUS_SETTING_RESTART, .on_change = on_remaster,
        .description = TR("Adds fallen logs and rocks near trees.",
                          "Adiciona troncos caídos e pedras perto das árvores."));
    ADD(.id = "ceus.remaster_flowers", .tab = "remaster", .label = TR("Flowers", "Flores"), CHOICES(painted),
        BOOL(remaster_flowers), .on_change = on_remaster, .default_value = 0, .enabled = remaster_enabled,
        .description = TR("Use painted meadow and garden flowers.", "Usa flores pintadas nos campos e jardins."));

    ADD(.id = "ceus.remaster_grass", .tab = "remaster", .label = TR("Grass", "Grama"), CHOICES(painted),
        BOOL(remaster_grass), .on_change = on_remaster,
        .default_value = 1, .enabled = remaster_enabled,
        .description = TR("Changes the grass and ground colors. Hiding places stay the same.",
                          "Muda a grama e as cores do chão. Mantém os esconderijos."));
    ADD(.id = "ceus.remaster_grass_wind", .tab = "remaster", .label = TR("Wind", "Vento"),
        .type = CEUS_SETTING_SLIDER, .min = 0, .max = 2, .step = .05, .format = "%gx", .default_value = .3,
        VIA(wind), .enabled = grass_enabled, .on_change = on_remaster,
        .description = TR("Sets how much the grass bends in the wind.", "Ajusta quanto a grama se curva ao vento."));
    ADD(.id = "ceus.remaster_grass_gust", .tab = "remaster", .label = TR("Gust size", "Tamanho da rajada"),
        .type = CEUS_SETTING_SLIDER, .min = 300, .max = 2000, .step = 50, .format = "%d cm", .default_value = 1750,
        INT(painted_grass.gust), .enabled = grass_enabled, .on_change = on_remaster,
        .description = TR("Sets the width of each gust.", "Ajusta a largura de cada rajada."));
    ADD(.id = "ceus.remaster_grass_speed", .tab = "remaster", .label = TR("Gust speed", "Velocidade da rajada"),
        .type = CEUS_SETTING_SLIDER, .min = 0, .max = 300, .step = 2, .format = "%d cm/s", .default_value = 72,
        INT(painted_grass.speed), .enabled = grass_enabled, .on_change = on_remaster,
        .description = TR("Sets how fast gusts cross the grass.", "Ajusta a velocidade das rajadas na grama."));
    ADD(.id = "ceus.remaster_grass_distance", .tab = "remaster", .label = TR("Grass distance", "Distância da grama"),
        .type = CEUS_SETTING_SLIDER, .min = 8, .max = 36, .step = 1, .format = "%d m", .default_value = 32,
        INT(painted_grass.distance), .enabled = grass_enabled, .on_change = on_remaster,
        .description = TR("Sets how far away blades disappear.", "Ajusta a distância em que a grama desaparece."));
    ADD(.id = "ceus.remaster_grass_height", .tab = "remaster", .label = TR("Grass height", "Altura da grama"),
        .type = CEUS_SETTING_SLIDER, .min = 50, .max = 500, .step = 5, .format = "%d%%", .default_value = 225,
        INT(painted_grass.height), .enabled = grass_enabled, .on_change = on_remaster,
        .description = TR("Changes only the height of short grass.", "Altera apenas a altura da grama baixa."));
    const char *colours[] = {TR("Fresh", "Fresca"), TR("Meadow", "Prado"), TR("Late summer", "Fim do verão"), TR("Dry", "Seca")};
    ADD(.id = "ceus.remaster_grass_colour", .tab = "remaster", .label = TR("Grass color", "Cor da grama"),
        CHOICES(colours), INT(painted_grass.colour), .default_value = 1, .enabled = grass_enabled, .on_change = on_remaster,
        .description = TR("Selects a palette for grass and ground tint.", "Escolhe as cores da grama e do chão."));
    ADD(.id = "ceus.remaster_grass_vibrance", .tab = "remaster", .label = TR("Grass vibrance", "Vivacidade da grama"),
        .type = CEUS_SETTING_SLIDER, .min = 0, .max = 200, .step = 5, .format = "%d%%", .default_value = 100,
        INT(painted_grass.vibrance), .enabled = grass_enabled, .on_change = on_remaster,
        .description = TR("Sets the color intensity of grass and ground tint.", "Ajusta a intensidade da cor da grama e do chão."));
    ADD(.id = "ceus.remaster_grass_ground", .tab = "remaster", .label = TR("Match ground to grass", "Combinar chão com a grama"),
        TOGGLE, BOOL(painted_grass.ground), .default_value = 1, .enabled = grass_enabled, .on_change = on_remaster,
        .description = TR("Matches the ground tint to the painted grass.", "Combina a cor do chão com a grama pintada."));

    ADD(.id = "ceus.remaster_undergrowth_amount", .tab = "remaster", .label = TR("Undergrowth", "Vegetação rasteira"),
        .type = CEUS_SETTING_SLIDER, .min = 0, .max = 200, .step = 5, .format = "%d%%", .default_value = 100,
        INT(remaster_undergrowth_amount), .enabled = undergrowth_enabled, .on_change = on_remaster,
        .description = TR("Adds shrubs and tufts near trees. Set to 0 to turn off.",
                          "Adiciona arbustos e tufos junto às árvores. Zero desativa."));
    ADD(.id = "ceus.remaster_undergrowth_distance", .tab = "remaster", .label = TR("Distance from trees", "Distância das árvores"),
        .type = CEUS_SETTING_SLIDER, .min = 2, .max = 20, .step = 1, .format = "%d m", .default_value = 12,
        INT(remaster_undergrowth_distance), .enabled = undergrowth_enabled, .on_change = on_remaster,
        .description = TR("Sets how far undergrowth spreads from a tree trunk.",
                          "Define até onde a vegetação rasteira se espalha de cada tronco."));
    ADD(.id = "ceus.remaster_particles", .tab = "remaster", .label = TR("Ambient particles", "Partículas do ambiente"),
        .type = CEUS_SETTING_SLIDER, .min = 0, .max = 200, .step = 5, .format = "%d%%", .default_value = 100,
        INT(remaster_particles), .enabled = remaster_enabled, .on_change = on_remaster,
        .description = TR("Falling leaves, seeds, fireflies and splashes. Zero turns them off.",
                          "Folhas, sementes, vaga-lumes e respingos. Zero desativa."));
    ADD(.id = "ceus.remaster_ground", .tab = "remaster", .label = TR("Stone and path textures", "Texturas de pedra e caminhos"),
        TOGGLE, BOOL(remaster_ground), .default_value = 1, .enabled = remaster_enabled, .on_change = on_remaster,
        .description = TR("Stylized cliff, path, sand, mud and rock textures.",
                          "Texturas estilizadas de pedra, caminho, areia e lama."));
}
#endif

// ------------------------------------------------------------------ audio
static double get_volume(void *u) { return round(g_from->volume * 100.0); }
static void set_volume(double v, void *u) { g_settings.volume = (float)(v / 100); save_later(); }

static void audio(void) {
    ADD(.id = "ceus.volume", .tab = "audio", .label = TR("Overall volume (Ceus)", "Volume geral (Ceus)"),
        .type = CEUS_SETTING_SLIDER, .max = 800, .step = 10, .format = "%d%%", .default_value = 300, VIA(volume),
        .description = TR("Everything at once, on top of the game's music, effects and voice volumes. 300% is normal.",
                          "Tudo de uma vez, por cima dos volumes de música, efeitos e vozes do jogo. 300% é o normal."));
    ADD(.id = "ceus.reverb", .tab = "audio", .label = TR("Room reverb", "Eco dos ambientes"), TOGGLE, BOOL(reverb), .default_value = 1,
        .description = TR("The echo in caves, buildings and big rooms.", "O eco em cavernas, prédios e salas grandes."));
    ADD(.id = "ceus.movie_audio", .tab = "audio", .label = TR("Movie audio", "Som dos vídeos"), TOGGLE, BOOL(movie_audio),
        .default_value = 1, .description = TR("Sound in the game's movies, from the next movie on.",
                                              "O som dos vídeos do jogo, a partir do próximo vídeo."));
}

// ------------------------------------------------------------------ controls
static void on_prompts(const char *id, double v, void *u) { settings_later(SETTINGS_LATER_PROMPTS); }
static void on_background(const char *id, double v, void *u) { input_apply_background(); }
static bool rumble_on(void *u) { return g_settings.rumble; }
static double get_sens(void *u) { return g_from->mouse_sens; }
static void set_sens(double v, void *u) { g_settings.mouse_sens = (float)v; save_later(); }
LISTED(rumble_strength, rumble_strength, 25, 50, 75, 100)
LISTED(rstick_snap, rstick_snap, 0, 10, 15, 20, 25)

// the Switch buttons a mouse button can press
static const int k_mouse[] = {-1, BIND_A, BIND_B, BIND_X, BIND_Y, BIND_L, BIND_R, BIND_ZL, BIND_ZR, BIND_PLUS, BIND_MINUS,
                              BIND_UP, BIND_DOWN, BIND_LEFT, BIND_RIGHT, BIND_LSTICK, BIND_RSTICK};
static double mouse_at(int slot) {
    for (int i = 0; i < LEN(k_mouse); i++) if (k_mouse[i] == slot) return i;
    return 0;
}
static double get_mouse(void *u) { return mouse_at(*(int16_t *)u); }
static void set_mouse(double v, void *u) { *(int16_t *)u = (int16_t)k_mouse[(int)v]; save_later(); }
static bool mouse_plays(void *u) { return g_settings.mouse_camera == MOUSE_CAM_CAPTURED; }
static bool mouse_changed(void *u) { return !bind_mouse_is_default(); }
static void on_mouse_reset(const char *id, double v, void *u) { bind_mouse_reset(); save_later(); }

static void get_bind_key(char *key_out, int key_cap, char *pad_out, int pad_cap, void *u) {
    int slot = (int)(intptr_t)u;
    if (key_out && key_cap > 0) {
        key_out[0] = 0;
        const char *kb = ceus_settings_key_from_scancode(g_bind_key[slot]);
        int n = kb && *kb ? snprintf(key_out, (size_t)key_cap, "%s", kb) : 0;
        if (slot < BIND_PAD_COUNT) {
            for (int m = 0; m < MOUSEB_COUNT; m++) {
                if (g_bind_mouse[m] != slot) continue;
                const char *mn = ceus_settings_key_from_mouse(m);
                if (mn && *mn && n < key_cap - 1)
                    n += snprintf(key_out + n, (size_t)(key_cap - n), "%s%s", n > 0 ? " + " : "", mn);
            }
        }
    }
    if (pad_out && pad_cap > 0) {
        pad_out[0] = 0;
        if (slot < BIND_PAD_COUNT) {
            const char *pn = ceus_settings_key_from_pad(g_bind_pad[slot]);
            if (pn && *pn) snprintf(pad_out, (size_t)pad_cap, "%s", pn);
        }
    }
}

static void set_bind_key(const char *key, const char *pad, void *u) {
    int slot = (int)(intptr_t)u;
    if (key) {
        int mb = ceus_settings_key_to_mouse(key);
        if (mb >= 0 && slot < BIND_PAD_COUNT) {
            g_bind_mouse[mb] = (int16_t)slot;
        } else if (!*key) {
            g_bind_key[slot] = 0;
        } else {
            int sc = ceus_settings_key_to_scancode(key);
            if (sc > 0) g_bind_key[slot] = (int16_t)sc;
        }
        save_later();
    }
    if (pad && slot < BIND_PAD_COUNT) {
        int pb = *pad ? ceus_settings_key_to_pad(pad) : -1;
        g_bind_pad[slot] = (int16_t)pb;
        save_later();
        settings_later(SETTINGS_LATER_PROMPTS);
    }
}

static void controls(void) {
    ADD(.id = "ceus.rumble", .tab = "controls", .label = TR("Rumble", "Vibração"), TOGGLE, BOOL(rumble), .default_value = 1,
        .description = TR("Controller vibration.", "A vibração do controle."));
    const char *pct[] = {"25%", "50%", "75%", "100%"};
    ADD(.id = "ceus.rumble_strength", .tab = "controls", .label = TR("Rumble strength", "Força da vibração"), CHOICES(pct),
        VIA(rumble_strength), .enabled = rumble_on, .default_value = 3,
        .description = TR("How strong the vibration is.", "O quanto a vibração é forte."));
    const char *icons[] = {"Auto", "Nintendo", "Xbox", "PlayStation", TR("Keyboard", "Teclado"), "Steam Deck"};
    ADD(.id = "ceus.prompts", .tab = "controls", .label = TR("Button icons", "Ícones dos botões"), CHOICES(icons), INT(prompts),
        .on_change = on_prompts, .default_value = PROMPTS_AUTO,
        .description = TR("The button icons the game shows. Auto follows your controller.",
                          "Os ícones de botões que o jogo mostra. Auto segue o seu controle."));
    ADD(.id = "ceus.battle_abxy_position", .tab = "controls", .label = TR("Battle moves by position", "Golpes por posição"), TOGGLE,
        BOOL(battle_abxy_position),
        .description = TR("While ZL is held, A / B / X / Y work by position, as the game draws the moves.",
                          "Com ZL segurado, A / B / X / Y valem pela posição, como o jogo desenha os golpes."));
    ADD(.id = "ceus.xbox_attack_layout", .tab = "controls", .label = TR("Xbox attack layout", "Layout de golpes Xbox"), TOGGLE,
        BOOL(xbox_attack_layout), .flags = CEUS_SETTING_RESTART,
        .description = TR("Shows moves as on your pad. Keep Battle moves by position off.",
                          "Golpes como no controle. Desligue Golpes por posição."));
    const char *confirm[] = {TR("Game layout", "Layout do jogo"), TR("Controller convention", "Padrão do controle")};
    ADD(.id = "ceus.menu_confirm", .tab = "controls", .label = TR("Confirm button", "Botão de confirmar"), CHOICES(confirm),
        INT(menu_confirm), .default_value = MENU_CONFIRM_CONTROLLER,
        .description = TR("The button that confirms on Ceus's own screens, such as the F1 menu.",
                          "O botão que confirma nas telas do próprio Ceus, como o menu F1."));
    ADD(.id = "ceus.background_input", .tab = "controls", .label = TR("Background input", "Comandos em segundo plano"), TOGGLE,
        BOOL(bg_input), .on_change = on_background,
#ifndef __APPLE__
        .default_value = 1,  // (macOS asks for a permission first: off there, runtime/settings.c)
#endif
        .description = TR("Controllers keep working while another window is in front.",
                          "Os controles continuam funcionando com outra janela na frente."));
    const char *snap[] = {TR("Off", "Desligado"), "10°", "15°", "20°", "25°"};
    ADD(.id = "ceus.rstick_snap", .tab = "controls", .label = TR("Right stick snap", "Encaixe do analógico direito"), CHOICES(snap),
        VIA(rstick_snap), .description = TR("Keeps the camera level when the stick is a little off sideways. Try 15° or 20°.",
                                            "Mantém a câmera reta se o analógico não está bem de lado. Tente 15° ou 20°."));

    const char *cam[] = {TR("Off", "Desligado"), TR("Hold the right button", "Segurando o botão direito"), TR("Always", "Sempre")};
    ADD(.id = "ceus.mouse_camera", .tab = "controls", .label = TR("Mouse camera", "Câmera com o mouse"), CHOICES(cam),
        INT(mouse_camera), .default_value = MOUSE_CAM_CAPTURED,
        .description = TR("Always: the mouse turns the camera and its buttons play. F1 or Esc frees the cursor.",
                          "Sempre: o mouse gira a câmera e seus botões jogam. F1 ou Esc solta o cursor."));
    ADD(.id = "ceus.mouse_sens", .tab = "controls", .label = TR("Mouse camera speed", "Velocidade da câmera com o mouse"),
        .type = CEUS_SETTING_SLIDER, .min = 0.1, .max = 5, .step = 0.05, .format = "%.2f", .default_value = 1, VIA(sens),
        .description = TR("How fast the mouse turns the camera.", "O quanto o mouse gira a câmera."));
    const char *buttons[LEN(k_mouse)];
    for (int i = 0; i < LEN(k_mouse); i++) buttons[i] = k_mouse[i] >= 0 ? bind_input_name(k_mouse[i]) : TR("(none)", "(nenhum)");
    const struct { const char *id, *label; } mouse[MOUSEB_COUNT] = {
        {"ceus.mouse_left", TR("Mouse: left button", "Mouse: botão esquerdo")},
        {"ceus.mouse_right", TR("Mouse: right button", "Mouse: botão direito")},
        {"ceus.mouse_middle", TR("Mouse: middle button", "Mouse: botão do meio")},
        {"ceus.mouse_x1", TR("Mouse: back button", "Mouse: botão voltar")},
        {"ceus.mouse_x2", TR("Mouse: forward button", "Mouse: botão avançar")}};
    for (int m = 0; m < MOUSEB_COUNT; m++)
        ADD_ELSEWHERE(.id = mouse[m].id, .tab = "controls", .label = mouse[m].label, CHOICES(buttons), .get = get_mouse, .set = set_mouse,
            .user = &g_bind_mouse[m], .enabled = mouse_plays, .default_value = mouse_at(bind_mouse_default(m)),
            .description = TR("The game button it presses. Needs Mouse camera on Always.",
                              "O botão que ele aperta. Precisa da Câmera com o mouse em Sempre."));
    ADD(.id = "ceus.mouse_reset", .tab = "controls", .label = TR("Reset mouse buttons", "Voltar os botões do mouse ao padrão"),
        .type = CEUS_SETTING_ACTION, .on_change = on_mouse_reset, .visible = mouse_changed,
        .description = TR("Left presses ZR, right presses ZL, the others nothing.", "O esquerdo aperta ZR, o direito ZL, os outros nada."));

    const struct { int slot; const char *id, *label; } binds[BIND_KEY_COUNT] = {
        {BIND_A, "ceus.bind.a", TR("Button A", "Botão A")},
        {BIND_B, "ceus.bind.b", TR("Button B", "Botão B")},
        {BIND_X, "ceus.bind.x", TR("Button X", "Botão X")},
        {BIND_Y, "ceus.bind.y", TR("Button Y", "Botão Y")},
        {BIND_LSTICK, "ceus.bind.lstick", TR("Left stick press", "Apertar analógico esq.")},
        {BIND_RSTICK, "ceus.bind.rstick", TR("Right stick press", "Apertar analógico dir.")},
        {BIND_L, "ceus.bind.l", TR("Button L", "Botão L")},
        {BIND_R, "ceus.bind.r", TR("Button R", "Botão R")},
        {BIND_ZL, "ceus.bind.zl", TR("Button ZL", "Botão ZL")},
        {BIND_ZR, "ceus.bind.zr", TR("Button ZR", "Botão ZR")},
        {BIND_PLUS, "ceus.bind.plus", TR("Plus (+)", "Mais (+)")},
        {BIND_MINUS, "ceus.bind.minus", TR("Minus (-)", "Menos (-)")},
        {BIND_LEFT, "ceus.bind.left", TR("D-pad Left", "Direcional esquerda")},
        {BIND_UP, "ceus.bind.up", TR("D-pad Up", "Direcional cima")},
        {BIND_RIGHT, "ceus.bind.right", TR("D-pad Right", "Direcional direita")},
        {BIND_DOWN, "ceus.bind.down", TR("D-pad Down", "Direcional baixo")},
        {BIND_LS_UP, "ceus.bind.ls_up", TR("Left stick Up", "Analógico esq. cima")},
        {BIND_LS_DOWN, "ceus.bind.ls_down", TR("Left stick Down", "Analógico esq. baixo")},
        {BIND_LS_LEFT, "ceus.bind.ls_left", TR("Left stick Left", "Analógico esq. esq.")},
        {BIND_LS_RIGHT, "ceus.bind.ls_right", TR("Left stick Right", "Analógico esq. dir.")},
        {BIND_RS_UP, "ceus.bind.rs_up", TR("Right stick Up", "Analógico dir. cima")},
        {BIND_RS_DOWN, "ceus.bind.rs_down", TR("Right stick Down", "Analógico dir. baixo")},
        {BIND_RS_LEFT, "ceus.bind.rs_left", TR("Right stick Left", "Analógico dir. esq.")},
        {BIND_RS_RIGHT, "ceus.bind.rs_right", TR("Right stick Right", "Analógico dir. dir.")},
    };
    for (int i = 0; i < BIND_KEY_COUNT; i++) {
        int slot = binds[i].slot;
        bool pad_ok = slot < BIND_PAD_COUNT;
        ADD_ELSEWHERE(.id = binds[i].id, .tab = "controls", .label = binds[i].label,
            .type = CEUS_SETTING_KEY, .flags = CEUS_KEY_CORE | (pad_ok ? 0 : CEUS_KEY_NO_PAD),
            .default_key = ceus_settings_key_from_scancode(bind_key_default(slot)),
            .default_pad = pad_ok ? ceus_settings_key_from_pad(bind_pad_default(slot)) : NULL,
            .get_key = get_bind_key, .set_key = set_bind_key, .user = (void *)(intptr_t)slot,
            .description = pad_ok
                ? TR("Select to rebind key, mouse or controller.", "Selecione para trocar tecla, mouse ou controle.")
                : TR("Select to rebind this keyboard stick key.", "Selecione para trocar esta tecla do analógico."));
    }
}

// ------------------------------------------------------------------ game
static bool instant_text_can(void *u) { return instant_text_available(); }
static bool discord_can(void *u) { return discord_presence_available(); }
static void on_discord(const char *id, double v, void *u) {
    if (v != 0) discord_presence_start();
}
static void on_quit(const char *id, double v, void *u) {
    save_later();
    SDL_Event q = {.type = SDL_EVENT_QUIT};
    SDL_PushEvent(&q);
}

static void game(void) {
    const char *names[N_LANGUAGES];
    for (int i = 0; i < N_LANGUAGES; i++) names[i] = g_language_names[i];
    ADD(.id = "ceus.instant_text", .tab = "game", .label = TR("Instant text", "Texto instantâneo"), TOGGLE, BOOL(instant_text),
        .visible = instant_text_can, .on_change = on_remaster, .default_value = 0,
        .description = TR("Messages appear all at once. Replaces the game's Text Speed while on.",
                          "Mensagens aparecem de uma vez. Substitui a velocidade do texto do jogo."));
    ADD(.id = "ceus.language", .tab = "game", .label = TR("Game language", "Idioma do jogo"), CHOICES(names), INT(language),
        .flags = CEUS_SETTING_RESTART, .default_value = LANG_AUTO,
        .description = TR("The language of the game's text.", "O idioma dos textos do jogo."));
    ADD(.id = "ceus.discord", .tab = "game", .label = TR("Discord status", "Status no Discord"), TOGGLE, BOOL(discord),
        .visible = discord_can, .on_change = on_discord, .default_value = 1,
        .description = TR("Shows \"Playing Ceus\" on Discord.",
                          "Mostra \"Jogando Ceus\" no Discord."));
    ADD(.id = "ceus.quit", .tab = "game", .label = TR("Quit Ceus", "Sair do Ceus"), .type = CEUS_SETTING_ACTION,
        .flags = CEUS_SETTING_CONFIRM, .on_change = on_quit, .order = 100,
        .description = TR("Closes the game. Progress since your last save is lost.", "Fecha o jogo. O progresso desde o último save é perdido."));
}

// ------------------------------------------------------------------ cheats (runtime/ceus_cheats.c: the cheats folder)
static int cheat_of(void *u) { return (int)(intptr_t)u; }
static double get_cheat(void *u) { return ceus_cheats_on(cheat_of(u)); }
static void set_cheat(double v, void *u) { ceus_cheats_set(cheat_of(u), v != 0), settings_later(SETTINGS_LATER_CHEATS); }
static bool cheat_can(void *u) { return !ceus_cheats_is_bad(cheat_of(u)) && !ceus_cheats_is_incompatible(cheat_of(u)); }
static bool never(void *u) { return false; }
static void no_action(const char *id, double v, void *u) {}

static bool has_nocase(const char *s, const char *w) {  // (no strcasestr on Windows)
    for (; *s; s++) {
        size_t i = 0;
        while (w[i] && s[i] && (s[i] | 32) == (w[i] | 32)) i++;
        if (!w[i]) return true;
    }
    return false;
}
// "X (off)" / "X Off" / "X - OFF": Atmosphere's way to undo X, writing the original values back. Here turning X off
// undoes it, so these aren't listed
static bool cheat_listed(void *u) {
    const char *s = ceus_cheats_name(cheat_of(u));
    size_t n = strlen(s);
    bool off = has_nocase(s, "(off)") || has_nocase(s, "- off") || (n > 4 && has_nocase(s + n - 4, " off"));
    return !off || ceus_cheats_on(cheat_of(u));
}

static void cheats(void) {
    ceus_cheats_load();
    int n = ceus_cheats_count();
    if (!n)
        ADD(.id = "ceus.cheats_none", .tab = "cheats", .label = TR("No cheats found", "Nenhum cheat encontrado"),
            .type = CEUS_SETTING_ACTION, .on_change = no_action, .enabled = never,
            .description = TR("Put a file for version 1.1.1 in the cheats folder, then restart.",
                              "Ponha um arquivo da versão 1.1.1 na pasta cheats e reinicie."));
    for (int i = 0; i < n; i++) {
        if (ceus_cheats_is_master(i)) continue;  // (on with any code cheat)
        bool code = ceus_cheats_is_code(i);
        char id[32];
        snprintf(id, sizeof id, "ceus.cheat.%d", i);
        ADD_ELSEWHERE(.id = id, .tab = "cheats", .label = ceus_cheats_name(i), TOGGLE, .get = get_cheat, .set = set_cheat,
            .user = (void *)(intptr_t)i, .enabled = cheat_can, .visible = cheat_listed,
            .flags = code ? CEUS_SETTING_RESTART : 0, .order = code,  // (the ones that work at once first)
            .description = ceus_cheats_is_bad(i) ? TR("Ceus can't run this cheat yet.", "O Ceus ainda não roda este cheat.")
                : ceus_cheats_is_incompatible(i) ? TR("It conflicts with Ceus's own changes to the game.",
                                                      "Conflita com as mudanças do próprio Ceus no jogo.")
                : code ? TR("Experimental, back up your save. Rebuilding may take a while.",
                            "Experimental, faça backup do save. Recompilar pode demorar.")
                       : TR("Experimental, back up your save. Works at once.", "Experimental, faça backup do save. Funciona na hora."));
    }
}

// ------------------------------------------------------------------ troubleshooting
#ifndef __APPLE__
static void troubleshooting(void) {
    const char *loading[] = {"Auto", TR("Preload all", "Pré-carregar tudo"), TR("Quick Play", "Jogo rápido")},
               *onoff[] = {"Auto", TR("On", "Ligado"), TR("Off", "Desligado")};
    const struct { int feature; const char *id, *label; } compat[] = {
        {GPU_SHADER_PREP, "ceus.gpu_prepare_shaders", TR("Shader loading", "Carregamento de shaders")},
        {GPU_DYN_VERTEX, "ceus.gpu_dynamic_vertex", TR("Dynamic vertex input", "Vertex input dinâmico")},
        {GPU_OVERLAP, "ceus.gpu_overlap", TR("CPU / GPU overlap", "Sobreposição CPU / GPU")},
        {GPU_STRAIGHT, "ceus.gpu_straight_shaders", TR("Straight-line shaders", "Shaders em linha reta")},
        {GPU_XFB_MIRROR, "ceus.gpu_xfb_mirror", TR("Skinning mirror", "Espelho do skinning")},
        {GPU_ROBUST2, "ceus.gpu_robust_access", TR("Robust GPU access", "Acesso robusto da GPU")},
        {GPU_TEX_PREFETCH, "ceus.gpu_texture_prefetch", TR("Early texture uploads", "Envio antecipado de texturas")},
        {GPU_PAGES_OUTSIDE, "ceus.gpu_pages_outside", TR("Wide page tracking", "Rastreio amplo de páginas")}};
    for (int i = 0; i < LEN(compat); i++) {
        bool prep = compat[i].feature == GPU_SHADER_PREP;
        ADD(.id = compat[i].id, .tab = "troubleshooting", .label = compat[i].label, .flags = CEUS_SETTING_RESTART,
            .type = CEUS_SETTING_CHOICE, .choices = prep ? loading : onoff, .choice_count = 3, INT(gpu_compat[compat[i].feature]),
            .default_value = GPU_AUTO,
            .description = prep ? TR("Quick Play loads shaders as you play. Preload all stutters less.",
                                     "Jogo rápido carrega ao jogar. Pré-carregar tudo trava menos.")
                                : TR("For graphics driver crashes: turn these off one at a time.",
                                     "Para travamentos do driver de vídeo: desligue um de cada vez."));
    }
}
#endif

void ceus_settings_rows_init(void) {
    static bool done;  // (an in-place reboot of the game comes here again)
    if (done) return;
    done = true;
    const struct { const char *id, *title; } tabs[] = {
        {"video", TR("Video", "Vídeo")},
        {"graphics", TR("Graphics", "Gráficos")},
#ifndef __APPLE__
        {"remaster", TR("Remaster", "Remaster")},
#endif
        {"audio", TR("Audio", "Áudio")},
        {"controls", TR("Controls", "Controles")},
        {"game", TR("Game", "Jogo")},
        {"cheats", "Cheats"},
#ifndef __APPLE__
        {"troubleshooting", TR("Troubleshooting", "Solução")},
#endif
    };
    for (int i = 0; i < LEN(tabs); i++) {
        ceus_settings_add_tab(tabs[i].id, tabs[i].title);
        ceus_settings_tab_order(tabs[i].id, i - LEN(tabs));  // (before every mod's)
    }
    char path[1100];
    bool there = rt_resource("ceus-default.ini", "tools/ceus/ceus-default.ini", path, sizeof path);
    g_have_defaults = settings_defaults(there ? path : NULL, &g_defaults);
    video(), graphics();
#ifndef __APPLE__
    remaster();
#endif
    audio(), controls(), game(), cheats();
#ifndef __APPLE__
    troubleshooting();
#endif
}
