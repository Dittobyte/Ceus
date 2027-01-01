// Exercise the actual parser/resolver/save path with isolated configuration files.
#include <assert.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include "settings.h"

bool bind_settings_load(const char *key, const char *val) { (void)key; (void)val; return false; }
void bind_settings_save(FILE *file) { (void)file; }
int SDL_GetNumLogicalCPUCores(void) { return 8; }
int SDL_GetSystemRAM(void) { return 16384; }

static void *save_often(void *arg) {
    for (int i = 0; i < 20; i++) settings_save();
    return arg;
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "grass")) {
        settings_load();
        settings_save();
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "save-threads")) {  // saves from several threads: the file is always whole
        settings_load();
        pthread_t t[4];
        for (int i = 0; i < 4; i++) assert(!pthread_create(&t[i], NULL, save_often, NULL));
        for (int i = 0; i < 4; i++) pthread_join(t[i], NULL);
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "upscaler-auto")) {  // upscaler is always automatic from the GPU
        settings_load();
        assert(g_settings.upscaler_auto);
        settings_resolve_defaults(true);
        assert(g_settings.upscaler == UPSCALE_BILINEAR && g_default_upscaler == UPSCALE_BILINEAR);
        settings_resolve_defaults(false);
        assert(g_settings.upscaler == UPSCALE_SHARP);
        settings_save();
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "res-auto")) {  // "resolution = auto" / none: Auto (RES_DYNAMIC) on every GPU
        settings_load();
        assert(g_settings.res_auto);
        settings_resolve_defaults(true);
        assert(g_settings.res_mode == RES_DYNAMIC && g_default_res_mode == RES_DYNAMIC && g_gpu_integrated);
        settings_resolve_defaults(false);
        assert(g_settings.res_mode == RES_DYNAMIC && !g_gpu_integrated);
        settings_save();
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "res-chosen")) {  // a saved resolution (including old 75%, 3x) is kept
        settings_load();
        assert(!g_settings.res_auto);
        int mode = g_settings.res_mode;
        settings_resolve_defaults(true);
        assert(g_settings.res_mode == mode);
        settings_save();
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "removed-keys")) {  // old ceus.ini with every removed key loads/saves cleanly
        settings_load();
        assert(g_settings.aspect == ASPECT_ORIGINAL);
        assert(g_settings.fullscreen == true);
        assert(fabsf(g_settings.volume - 2.5f) < 1e-5f);
        assert(g_settings.frame_rate == 60);
        assert(g_settings.res_mode == RES_Q75);
        assert(g_settings.vsync == 0 && !g_settings.present_fifo);  // old immediate -> Off
        assert(g_settings.game_ao == true);
        assert(g_settings.shadow_res == 3 && g_settings.shadow_sharp == 2);
        assert(g_settings.taa == 2);  // old fsr3 preserved
        assert(g_settings.fov == 75);
        assert(g_settings.draw_distance == DRAW_DISTANCE_ULTRA);
        assert(g_settings.remaster == true && g_settings.remaster_ground == true);
        // Dead features stay off
        assert(!g_settings.hud_decoupling && g_settings.gtao == 0 && g_settings.ssgi == 0 && !g_settings.water_ssr);
        settings_save();
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "frame-rate")) {  // frame_rate = 30|45|60 (default 30; legacy fps60 never turns it on)
        settings_load();
        int expected = !strcmp(argv[2], "60") ? 60 : !strcmp(argv[2], "45") ? 45 : 30;
        assert(g_settings.frame_rate == expected);
        settings_save();
        return 0;
    }
    assert(argc == 2);
    settings_load();
    assert(!strcmp(settings_language(), argv[1]));
    assert(g_settings.aspect == ASPECT_ORIGINAL);
    assert(g_settings.prompts == PROMPTS_XBOX);
    assert(g_settings.volume == 1.25f);
    settings_save();
    return 0;
}
