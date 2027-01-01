// Ceus's own settings in the game's settings screen, through the same API mods use (runtime/settings_api.h). The values
// stay in g_settings / ceus.ini (runtime/settings.c): get and set below read and write them there, on_change applies
// what doesn't follow by itself. Descriptions: two lines of 48 characters, with what the screen adds to them ("Not
// available right now.", "Applies at the next start."): tools/test_settings_api.py checks every one in both languages.
// "Restore Defaults" gives what a new player starts with: the values of the release's ceus-default.ini
// (runtime/paths.c copies it for them), and .default_value for all of them only when that file isn't there.
// Key and button bindings are not here (the F1 menu has them).
#include <SDL3/SDL.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "input_bind.h"
#include "paths.h"
#include "settings.h"
#include "settings_api.h"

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
bool discord_presence_available(void);    // runtime/discord_presence.c
extern bool g_za_frame_hook;              // runtime/hle/framepace.c: the game's handheld mode and resolution are ours to pick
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

static const int k_res[] = {RES_Q25, RES_Q50, RES_Q75, RES_MATCH, RES_DYNAMIC, RES_720, 1, RES_X15, 2, 3, 4};
static double get_res(void *u) {
    int mode = g_from == &g_settings ? settings_picture().res_mode : g_from->res_mode;
    for (int i = 0; i < LEN(k_res); i++) if (k_res[i] == mode) return i;
    return 3;  // (Match display)
}
// (these two change the size of the picture: not before the menu is closed, settings.h)
static void set_res(double v, void *u) {
    SettingsPicture p = settings_picture();
    p.res_mode = k_res[(int)v], p.res_auto = false;
    settings_picture_choose(p), save_later();
}
static double get_aspect(void *u) { return g_from == &g_settings ? settings_picture().aspect : g_from->aspect; }
static void set_aspect(double v, void *u) {
    SettingsPicture p = settings_picture();
    p.aspect = (int)v;
    settings_picture_choose(p), save_later();
}
static bool own_modes(void *u) { return g_za_frame_hook; }

#ifndef __APPLE__
static double get_vsync(void *u) { return g_from->vsync; }
static void set_vsync(double v, void *u) { g_settings.vsync = (int)v, g_settings.present_fifo = v == 1; save_later(); }
static bool hdr_can(void *u) { return vk_hdr_state() > 0 || g_settings.hdr; }  // (on: it can always be turned off)
static bool hdr_on(void *u) { return g_settings.hdr; }
LISTED(hdr_peak, hdr_peak, 400, 600, 800, 1000, 1500)
LISTED(hdr_paper, hdr_paper, 100, 150, 200, 250, 300)
#if defined(__x86_64__) || defined(_M_X64)
LISTED(frame_rate, frame_rate, 30, 60)
#endif
#endif

static void video(void) {
    ADD(.id = "ceus.fullscreen", .tab = "video", .label = TR("Fullscreen", "Tela cheia"), TOGGLE, BOOL(fullscreen),
        .description = TR("Fills the screen. F11 and Alt+Enter do the same.", "Ocupa a tela toda. F11 e Alt+Enter fazem o mesmo."),
        .on_change = on_fullscreen);
    const char *aspects[] = {TR("Unlocked (ultrawide)", "Livre (ultrawide)"), TR("Original 16:9", "16:9 original")};
    ADD(.id = "ceus.aspect", .tab = "video", .label = TR("Aspect ratio", "Proporção"), CHOICES(aspects), VIA(aspect),
        .description = TR("Unlocked fills the window (experimental). Original adds bars. Set when the menu closes.",
                          "Livre ocupa a janela (experimental). Original usa barras. Vale ao fechar o menu."),
        .default_value = ASPECT_UNLOCKED);
    // (the order shown, not RES_*'s; up to 4x: 7680 x 4320, more only ran out of GPU memory)
    const char *res[] = {"25%", "50%", "75%", TR("Match display", "Igual à tela"), TR("Dynamic", "Dinâmica"),
                         TR("720p (Switch handheld)", "720p (Switch portátil)"), "1x", "1.5x (experimental)", "2x", "3x", "4x"};
    ADD(.id = "ceus.resolution", .tab = "video", .label = TR("Internal resolution", "Resolução interna"), CHOICES(res), VIA(res),
        .description = TR("How sharp the 3D image is: 1x is 1080p, % is of your screen. Applies when the menu closes.",
                          "A nitidez da imagem 3D: 1x é 1080p, % é da sua tela. Vale ao fechar o menu."),
        .default_value = 3);
#ifndef __APPLE__
#if defined(__x86_64__) || defined(_M_X64)
    const char *fps[] = {"30", "60"};
    ADD(.id = "ceus.frame_rate", .tab = "video", .label = TR("Frame rate", "Taxa de quadros"), CHOICES(fps), VIA(frame_rate),
        .flags = CEUS_SETTING_RESTART, .default_value = 0,
        .description = TR("60 is an early version: glitches are possible. It needs a faster PC.",
                          "60 é uma versão inicial: pode ter falhas. Exige um PC mais rápido."));
#endif
    const char *vs[] = {TR("Off (Mailbox)", "Desligado (Mailbox)"), TR("On (FIFO)", "Ligado (FIFO)"),
                        TR("Off (Immediate)", "Desligado (Imediato)")};
    ADD(.id = "ceus.vsync", .tab = "video", .label = "VSync", CHOICES(vs), VIA(vsync),
        .description = TR("Mailbox shows the newest frame. FIFO shows every frame in order. Immediate may tear.",
                          "Mailbox mostra o quadro mais novo. FIFO mostra todos em ordem. Imediato pode cortar a imagem."));
    ADD(.id = "ceus.hdr", .tab = "video", .label = "HDR", TOGGLE, BOOL(hdr), .enabled = hdr_can,
        .description = TR("Brighter highlights. Needs HDR turned on in the system.",
                          "Pontos claros mais brilhantes. Precisa do HDR ligado no sistema."));
    const char *peaks[] = {"400 nits", "600 nits", "800 nits", "1000 nits", "1500 nits"},
               *papers[] = {"100 nits", "150 nits", "200 nits", "250 nits", "300 nits"};
    ADD(.id = "ceus.hdr_peak", .tab = "video", .label = TR("HDR peak brightness", "Brilho máximo do HDR"), CHOICES(peaks),
        VIA(hdr_peak), .visible = hdr_on, .default_value = 1,
        .description = TR("The brightest highlights. Use your display's peak brightness or a little less.",
                          "Os pontos mais claros. Use o brilho máximo da sua tela ou um pouco menos."));
    ADD(.id = "ceus.hdr_paper", .tab = "video", .label = TR("HDR menu brightness", "Brilho dos menus no HDR"), CHOICES(papers),
        VIA(hdr_paper), .visible = hdr_on, .default_value = 2,
        .description = TR("The brightness of white in menus and in the normal parts of the picture.",
                          "O brilho do branco nos menus e nas partes normais da imagem."));
#endif
    const char *drs[] = {TR("Off (full)", "Desligada (cheia)"), TR("Game's", "Do jogo")};
    ADD(.id = "ceus.dynamic_res", .tab = "video", .label = TR("Dynamic resolution", "Resolução dinâmica"), CHOICES(drs),
        BOOL(game_drs), .visible = own_modes,
        .description = TR("Off keeps the full resolution. Game's lowers it when the GPU is busy, as on the Switch.",
                          "Desligada mantém a resolução cheia. Do jogo baixa quando a GPU está ocupada, como no Switch."));
    const char *modes[] = {"Auto", TR("Docked (1080p)", "Na base (1080p)"), TR("Handheld (720p)", "Portátil (720p)")};
    ADD(.id = "ceus.operation_mode", .tab = "video", .label = TR("Game mode", "Modo do jogo"), CHOICES(modes), INT(opmode),
        .flags = CEUS_SETTING_RESTART, .visible = own_modes,
        .description = TR("The mode the game runs in. Auto: handheld on a Steam Deck.",
                          "O modo em que o jogo acha que está. Auto: portátil no Steam Deck."));
    ADD(.id = "ceus.show_fps", .tab = "video", .label = TR("Show FPS", "Mostrar FPS"), TOGGLE, BOOL(show_fps),
        .description = TR("Shows the frame rate in the top right corner.", "Mostra a taxa de quadros no canto superior direito."));
}

// ------------------------------------------------------------------ graphics
static void on_draw_distance(const char *id, double v, void *u) { settings_later(SETTINGS_LATER_DRAW); }

#ifdef __APPLE__
static const int k_ups[] = {-1, UPSCALE_BILINEAR, UPSCALE_METALFX};
#else
static const int k_ups[] = {-1, UPSCALE_BILINEAR, UPSCALE_FSR1, UPSCALE_XESS};
static void on_remaster(const char *id, double v, void *u) { settings_remaster_publish(); }
static bool remaster_enabled(void *u) { return g_settings.remaster; }
static bool water_enabled(void *u) { return g_settings.remaster && g_settings.remaster_water; }
static bool grass_enabled(void *u) { return g_settings.remaster && g_settings.remaster_grass; }
static double get_wind(void *u) { return g_from->painted_grass.wind; }
static void set_wind(double v, void *u) { g_settings.painted_grass.wind = v; save_later(); }
static bool xess_on(void *u) { return g_settings.upscaler == UPSCALE_XESS; }
static double get_taa(void *u) { return g_from->taa; }
static void set_taa(double v, void *u) { g_settings.taa = (uint8_t)v; save_later(); }
#endif
static double get_ups(void *u) {  // (Auto: this GPU's default, settings_resolve_defaults)
    for (int i = 1; i < LEN(k_ups); i++) if (!g_from->upscaler_auto && k_ups[i] == g_from->upscaler) return i;
    return 0;
}
static void set_ups(double v, void *u) {
    g_settings.upscaler_auto = v == 0;
    g_settings.upscaler = v == 0 ? g_default_upscaler : k_ups[(int)v];
    save_later();
}
static bool scaled(void *u) { return settings_picture().res_mode != RES_MATCH; }  // (Match display: nothing to scale up)

LISTED(shadow_res, shadow_res, 1, 2, 3, 4)
LISTED(shadow_sharp, shadow_sharp, 1, 2, 3, 4)
LISTED(gtao_strength, gtao_strength, 25, 50, 75, 100)
LISTED(ssgi_strength, ssgi_strength, 50, 100, 150, 200, 300)
static bool shadow_big(void *u) { return g_settings.shadow_res != 1; }  // (nothing to narrow at the game's size)
static bool gtao_on(void *u) { return g_settings.gtao != 0; }
static bool ssgi_on(void *u) { return g_settings.ssgi != 0; }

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
    const char *filters[] = {TR("Off (original)", "Desligado (original)"), "Game Boy", "Game Boy Color",
                             TR("Grayscale", "Escala de cinza"), TR("Hisui Vibrant", "Hisui Vívido"),
                             TR("Hisui Cinematic", "Hisui Cinematográfico")};
    ADD(.id = "ceus.screen_filter", .tab = "graphics", .label = TR("Color filter", "Filtro de cores"), CHOICES(filters),
        INT(screen_filter), .default_value = 4,
        .description = TR("Colors over the whole picture. The Hisui filters clear the game's gray haze.",
                          "Cores sobre toda a imagem. Os filtros Hisui tiram a névoa cinza do jogo."));
    const char *tex[] = {TR("Original", "Originais"), "HD"};
    ADD(.id = "ceus.tex_hd", .tab = "graphics", .label = TR("Textures", "Texturas"), CHOICES(tex), BOOL(tex_hd), .default_value = 1,
        .description = TR("HD uses the texture pack in textures/hd where it has one, and more GPU memory.",
                          "HD usa o pacote em textures/hd onde houver, e mais memória da GPU."));
    const char *filtering[] = {TR("Game's", "Do jogo"), TR("High", "Alta")};
    ADD(.id = "ceus.aniso16", .tab = "graphics", .label = TR("Texture filtering", "Filtragem de texturas"), CHOICES(filtering),
        BOOL(aniso16), .description = TR("High keeps the ground and walls sharp at a distance.",
                                         "Alta mantém o chão e as paredes nítidos de longe."));

    const char *sizes[] = {TR("Game's", "Do jogo"), "2x", "3x", "4x"};
    ADD(.id = "ceus.shadow_resolution", .tab = "graphics", .label = TR("Shadow resolution", "Resolução das sombras"),
        CHOICES(sizes), VIA(shadow_res), .flags = CEUS_SETTING_RESTART,
        .description = TR("Smoother shadow edges, more GPU memory (4x: about 240 MB).",
                          "Bordas mais lisas, mais memória da GPU (4x: uns 240 MB)."));
    ADD(.id = "ceus.shadow_sharpness", .tab = "graphics", .label = TR("Shadow sharpness", "Nitidez das sombras"), CHOICES(sizes),
        VIA(shadow_sharp), .enabled = shadow_big,
        .description = TR("How sharp the edges are. Needs Shadow resolution at 2x or more.",
                          "A nitidez das bordas. Precisa da Resolução das sombras em 2x ou mais."));
    const char *levels[] = {TR("Off", "Desligada"), TR("Low", "Baixa"), TR("Medium", "Média"), TR("High", "Alta")};
    ADD(.id = "ceus.ambient_occlusion", .tab = "graphics", .label = TR("Ambient occlusion", "Oclusão ambiente"), CHOICES(levels),
        INT(gtao), .default_value = 1,
        .description = TR("Soft shadows in corners and where things touch the ground. Higher costs more GPU time.",
                          "Sombras suaves nos cantos e onde as coisas tocam o chão. Maior usa mais a GPU."));
    const char *ao[] = {"25%", "50%", "75%", "100%"};
    ADD(.id = "ceus.ambient_occlusion_strength", .tab = "graphics", .label = TR("Occlusion strength", "Intensidade da oclusão"),
        CHOICES(ao), VIA(gtao_strength), .enabled = gtao_on, .default_value = 3,
        .description = TR("How dark the ambient occlusion shadows are.", "O quanto as sombras da oclusão ambiente são escuras."));
    ADD(.id = "ceus.indirect_light", .tab = "graphics", .label = TR("Indirect light", "Luz indireta"), CHOICES(levels), INT(ssgi),
        .description = TR("Light bounces off sunlit ground and walls into the shade. Higher costs more GPU time.",
                          "A luz reflete do chão e das paredes ao sol para a sombra. Maior usa mais a GPU."));
    const char *gi[] = {"50%", "100%", "150%", "200%", "300%"};
    ADD(.id = "ceus.indirect_light_strength", .tab = "graphics",
        .label = TR("Indirect light strength", "Intensidade da luz indireta"), CHOICES(gi), VIA(ssgi_strength), .enabled = ssgi_on,
        .default_value = 1, .description = TR("How much light bounces. 100% is natural.", "Quanta luz é refletida. 100% é o natural."));
    ADD(.id = "ceus.water_reflections", .tab = "graphics", .label = TR("Water reflections", "Reflexos na água"), TOGGLE,
        BOOL(water_ssr), .description = TR("Water mirrors the land, characters and sky around it.",
                                           "A água reflete a terra, os personagens e o céu ao redor."));

#ifdef __APPLE__
    const char *ups[] = {"Auto", "Bilinear", "MetalFX"};
#else
    const char *ups[] = {"Auto", "Bilinear", "AMD FSR 1", "Intel XeSS"};
#endif
    ADD(.id = "ceus.upscaler", .tab = "graphics", .label = "Upscaler", CHOICES(ups), VIA(ups), .enabled = scaled,
        .description = TR("How a lower resolution fills the window. Unused with Match display.",
                          "Como uma resolução menor preenche a janela. Sem uso em Igual à tela."));
#ifndef __APPLE__
    const char *xq[] = {TR("Ultra Performance", "Ultra Desempenho"), TR("Performance", "Desempenho"), TR("Balanced", "Equilibrado"),
                        TR("Quality", "Qualidade"), TR("Ultra Quality", "Ultra Qualidade"), TR("Native AA", "AA Nativo")};
    ADD(.id = "ceus.xess_quality", .tab = "graphics", .label = TR("XeSS quality", "Qualidade do XeSS"), CHOICES(xq),
        INT(xess_quality), .visible = xess_on, .default_value = 3,
        .description = TR("Quality looks sharper, Performance is lighter.", "Qualidade é mais nítido, Desempenho é mais leve."));
#endif
    const char *aa[] = {TR("Off", "Desligado"), "SMAA"};
    ADD(.id = "ceus.antialias", .tab = "graphics", .label = "Anti-aliasing", CHOICES(aa), INT(antialias), .default_value = AA_OFF,
        .description = TR("Smooths jagged edges. Helps most at a lower internal resolution.",
                          "Suaviza bordas serrilhadas. Ajuda mais numa resolução interna menor."));
#ifndef __APPLE__
    const char *taa[] = {TR("Game's", "Do jogo"), "AMD FSR 2", "AMD FSR 3.1 (experimental)"};
    ADD(.id = "ceus.temporal_aa", .tab = "graphics", .label = TR("Temporal anti-aliasing", "Anti-aliasing temporal"), CHOICES(taa),
        VIA(taa), .description = TR("AMD FSR makes leaves, fences and thin lines flicker less than the game's own.",
                                    "O AMD FSR faz folhas, grades e linhas finas tremerem menos que o do próprio jogo."));
    const char *sharpen[] = {"Auto", TR("Off", "Desligada"), TR("Low", "Baixa"), TR("Medium", "Média"), TR("High", "Alta")};
    ADD(.id = "ceus.sharpening", .tab = "graphics", .label = TR("Sharpening", "Nitidez"), CHOICES(sharpen), INT(sharpen),
        .default_value = SHARPEN_AUTO, .description = TR("Makes the picture crisper. Auto: only when the upscaler is used.",
                                                         "Deixa a imagem mais nítida. Auto: só quando o upscaler é usado."));
#endif
    ADD(.id = "ceus.hud_decoupling", .tab = "graphics", .label = TR("HUD decoupling", "Desacoplamento de HUD"), TOGGLE,
        BOOL(hud_decoupling), .default_value = 1,
        .description = TR("Keeps the interface separate from the 3D scene.", "Mantém a interface separada da cena 3D."));

#ifndef __APPLE__
    ADD(.id = "ceus.remaster", .tab = "graphics", .label = TR("Graphics remaster", "Remasterização gráfica"),
        TOGGLE, BOOL(remaster), .on_change = on_remaster,
        .description = TR("This new feature may cause visual glitches.", "Esta novidade pode ter falhas visuais."));
    const char *painted[] = {"Original", TR("Painted", "Pintada")};
    ADD(.id = "ceus.remaster_water", .tab = "graphics", .label = TR("Water", "Água"), CHOICES(painted),
        BOOL(remaster_water), .on_change = on_remaster,
        .default_value = 1, .enabled = remaster_enabled,
        .description = TR("Foam and rings around characters may need a restart.",
                          "Espuma e ondas ao redor dos personagens podem exigir reinício."));

    ADD(.id = "ceus.remaster_water_vibrance", .tab = "graphics", .label = TR("Water vibrance", "Vivacidade da água"),
        .type = CEUS_SETTING_SLIDER, .min = 0, .max = 200, .step = 5, .format = "%d%%", .default_value = 70,
        INT(remaster_water_vibrance), .enabled = water_enabled, .on_change = on_remaster,
        .description = TR("Changes the intensity of the water colors.", "Ajusta a intensidade das cores da água."));

    ADD(.id = "ceus.remaster_grass", .tab = "graphics", .label = TR("Grass", "Grama"), CHOICES(painted),
        BOOL(remaster_grass), .on_change = on_remaster,
        .default_value = 1, .enabled = remaster_enabled,
        .description = TR("Changes the grass and ground colors. Hiding places stay the same.",
                          "Muda a grama e as cores do chão. Mantém os esconderijos."));

    ADD(.id = "ceus.remaster_grass_wind", .tab = "graphics", .label = TR("Wind", "Vento"),
        .type = CEUS_SETTING_SLIDER, .min = 0, .max = 2, .step = .05, .format = "%gx", .default_value = .3,
        VIA(wind), .enabled = grass_enabled, .on_change = on_remaster,
        .description = TR("Sets how much the grass bends in the wind.", "Ajusta quanto a grama se curva ao vento."));
    ADD(.id = "ceus.remaster_grass_gust", .tab = "graphics", .label = TR("Gust size", "Tamanho da rajada"),
        .type = CEUS_SETTING_SLIDER, .min = 300, .max = 2000, .step = 50, .format = "%d cm", .default_value = 1750,
        INT(painted_grass.gust), .enabled = grass_enabled, .on_change = on_remaster,
        .description = TR("Sets the width of each gust.", "Ajusta a largura de cada rajada."));
    ADD(.id = "ceus.remaster_grass_speed", .tab = "graphics", .label = TR("Gust speed", "Velocidade da rajada"),
        .type = CEUS_SETTING_SLIDER, .min = 0, .max = 300, .step = 2, .format = "%d cm/s", .default_value = 72,
        INT(painted_grass.speed), .enabled = grass_enabled, .on_change = on_remaster,
        .description = TR("Sets how fast gusts cross the grass.", "Ajusta a velocidade das rajadas na grama."));
    ADD(.id = "ceus.remaster_grass_distance", .tab = "graphics", .label = TR("Grass distance", "Distância da grama"),
        .type = CEUS_SETTING_SLIDER, .min = 8, .max = 36, .step = 1, .format = "%d m", .default_value = 32,
        INT(painted_grass.distance), .enabled = grass_enabled, .on_change = on_remaster,
        .description = TR("Sets how far away blades disappear.", "Ajusta a distância em que a grama desaparece."));
    ADD(.id = "ceus.remaster_grass_height", .tab = "graphics", .label = TR("Grass height", "Altura da grama"),
        .type = CEUS_SETTING_SLIDER, .min = 50, .max = 500, .step = 5, .format = "%d%%", .default_value = 225,
        INT(painted_grass.height), .enabled = grass_enabled, .on_change = on_remaster,
        .description = TR("Changes only the height of short grass.", "Altera apenas a altura da grama baixa."));
    const char *colours[] = {TR("Fresh", "Fresca"), TR("Meadow", "Prado"), TR("Late summer", "Fim do verão"), TR("Dry", "Seca")};
    ADD(.id = "ceus.remaster_grass_colour", .tab = "graphics", .label = TR("Grass colour", "Cor da grama"),
        CHOICES(colours), INT(painted_grass.colour), .default_value = 1, .enabled = grass_enabled, .on_change = on_remaster,
        .description = TR("Selects a palette for grass and painted ground.", "Escolhe as cores da grama e do chão pintado."));
    ADD(.id = "ceus.remaster_grass_vibrance", .tab = "graphics", .label = TR("Grass vibrance", "Vivacidade da grama"),
        .type = CEUS_SETTING_SLIDER, .min = 0, .max = 200, .step = 5, .format = "%d%%", .default_value = 100,
        INT(painted_grass.vibrance), .enabled = grass_enabled, .on_change = on_remaster,
        .description = TR("Sets the colour intensity of grass and painted ground.", "Ajusta a intensidade da cor da grama e do chão pintado."));
    ADD(.id = "ceus.remaster_grass_ground", .tab = "graphics", .label = TR("Painted ground", "Chão pintado"),
        TOGGLE, BOOL(painted_grass.ground), .default_value = 1, .enabled = grass_enabled, .on_change = on_remaster,
        .description = TR("Matches the ground to the painted grass.", "Combina o chão com a grama pintada."));

    // Compatibility (settings.h GPU_*), last on the page: for crashes only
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
        ADD(.id = compat[i].id, .tab = "graphics", .label = compat[i].label, .flags = CEUS_SETTING_RESTART, .order = 100,
            .type = CEUS_SETTING_CHOICE, .choices = prep ? loading : onoff, .choice_count = 3, INT(gpu_compat[compat[i].feature]),
            .default_value = GPU_AUTO,
            .description = prep ? TR("Quick Play loads shaders as you play. Preload all stutters less.",
                                     "Jogo rápido carrega ao jogar. Pré-carregar tudo trava menos.")
                                : TR("For graphics driver crashes: turn these off one at a time.",
                                     "Para travamentos do driver de vídeo: desligue um de cada vez."));
    }
#endif
}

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
                          "Golpes como no seu controle. Deixe Golpes por posição desligado."));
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
}

// ------------------------------------------------------------------ game
static bool discord_can(void *u) { return discord_presence_available(); }
static void on_quit(const char *id, double v, void *u) {
    save_later();
    SDL_Event q = {.type = SDL_EVENT_QUIT};
    SDL_PushEvent(&q);
}

static void game(void) {
    const char *names[N_LANGUAGES];
    for (int i = 0; i < N_LANGUAGES; i++) names[i] = g_language_names[i];
    ADD(.id = "ceus.language", .tab = "game", .label = TR("Game language", "Idioma do jogo"), CHOICES(names), INT(language),
        .flags = CEUS_SETTING_RESTART, .default_value = LANG_AUTO,
        .description = TR("The language of the game's text.", "O idioma dos textos do jogo."));
    ADD(.id = "ceus.discord", .tab = "game", .label = TR("Discord status", "Status no Discord"), TOGGLE, BOOL(discord),
        .visible = discord_can, .default_value = 1,
        .description = TR("Shows \"Playing Ceus\" on Discord. Turning it on again works from the next start.",
                          "Mostra \"Jogando Ceus\" no Discord. Ligar de novo vale a partir do próximo início."));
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

void ceus_settings_rows_init(void) {
    static bool done;  // (an in-place reboot of the game comes here again)
    if (done) return;
    done = true;
    const struct { const char *id, *title; } tabs[] = {
        {"video", TR("Video", "Vídeo")}, {"graphics", TR("Graphics", "Gráficos")}, {"audio", TR("Audio", "Áudio")},
        {"controls", TR("Controls", "Controles")}, {"game", TR("Game", "Jogo")}, {"cheats", "Cheats"}};
    for (int i = 0; i < LEN(tabs); i++) {
        ceus_settings_add_tab(tabs[i].id, tabs[i].title);
        ceus_settings_tab_order(tabs[i].id, i - LEN(tabs));  // (before every mod's)
    }
    char path[1100];
    bool there = rt_resource("ceus-default.ini", "tools/ceus/ceus-default.ini", path, sizeof path);
    g_have_defaults = settings_defaults(there ? path : NULL, &g_defaults);
    video(), graphics(), audio(), controls(), game(), cheats();
}
