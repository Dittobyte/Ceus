// No game files or graphics device needed.
#include "remaster/remaster.h"
#include "settings.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

bool bind_settings_load(const char *key, const char *val) { return false; }
void bind_settings_save(FILE *file) {}
int SDL_GetNumLogicalCPUCores(void) { return 8; }
int SDL_GetSystemRAM(void) { return 16384; }
bool rt_resource(const char *name, const char *dev, char *out, size_t n) {
    if (strcmp(dev, "../runtime/remaster/areas.ini")) return false;
    snprintf(out, n, "areas.ini");
    return true;
}

static void write_ini(const char *text) {
    FILE *fp = fopen("areas.ini", "wb");
    assert(fp);
    fputs(text, fp);
    fclose(fp);
}

#define NEAR(x, y) assert(fabsf((x) - (y)) < .00001f)
int main(int argc, char **argv) {
    settings_load();
    settings_save();
    assert(!remaster_on(NULL) && !remaster_on("unknown"));
    assert(remaster_on("water") == (argc > 1));
    assert(remaster_on("grass") == (g_settings.remaster && g_settings.remaster_grass));
    RemasterFrame f = {.time = {0, .5f, 0, 1}};
    remaster_config_fill(&f, 1);
    NEAR(f.shallow[0], powf(25.f / 255, 2.2f));
    NEAR(f.shallow[3], .30f);
    NEAR(f.look[0], 1.05f);
    NEAR(f.look[2], .89f);
    NEAR(f.look2[1], 5.4f);
    if (argc == 1) {
        assert(f.look2[2] == 0 && f.look2[3] == 254);
        return 0;
    }
    assert(f.look2[2] == (argc == 3 ? 1 : 4) && f.look2[3] == (argc == 3 ? 32 : 2));
    for (int i = 1; i <= 4; i++) {
        remaster_config_fill(&f, 2);
        NEAR(f.look[0], 1.05f - .65f * i / 4);
    }
    f.time[3] = 0;
    remaster_config_fill(&f, 2);
    f.time[3] = 1;
    remaster_config_fill(&f, 5);
    NEAR(f.look[0], .8f);
    NEAR(f.deep[3], .98f);
    write_ini("[icelands]\nfoam = #ff00ff\nshallow = #badhex\nhalf_depth = nan\n"
              "reflection = -1\nbed_light = 2oops\n[default]\nshallow = #0080ff\n"
              "half_depth = 2\n[debug]\nmode=6\nlayers=0x40\n");
    remaster_config_fill(&f, 5);
    NEAR(f.shallow[1], powf(128.f / 255, 2.2f));
    NEAR(f.foam[1], 0);
    NEAR(f.look[0], 2);
    NEAR(f.look[2], .89f);
    NEAR(f.look[3], 1);
    assert(f.look2[2] == (argc == 3 ? 1 : 6) && f.look2[3] == (argc == 3 ? 32 : 64));
    remaster_config_fill(&f, 5);
    assert(!remove("areas.ini"));
    remaster_config_fill(&f, 5);
    NEAR(f.look[0], .8f);
    f.time[1] = 2;
    remaster_config_fill(&f, -1);
    NEAR(f.look[0], 1.05f);
    return 0;
}
