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
static float luminance(const float *rgb) {
    return .2126f * rgb[0] + .7152f * rgb[1] + .0722f * rgb[2];
}

static void test_vibrance(void) {
    RemasterFrame frame = {.time = {0, 2, 0, 1}};
    assert(settings_water_vibrance() == 100);
    for (int area = 0; area <= 6; ++area) {
        remaster_config_fill(&frame, area);
        RemasterFrame base = frame;
        for (int v = 0; v <= 200; v += 5) {
            g_settings.remaster_water_vibrance = v;
            settings_remaster_publish();
            remaster_config_fill(&frame, area);
            for (int deep = 0; deep <= 1; ++deep) {
                const float *rgb = deep ? frame.deep : frame.shallow;
                const float *ref = deep ? base.deep : base.shallow;
                float y = luminance(ref);
                NEAR(luminance(rgb), y);
                for (int j = 0; j < 3; ++j) {
                    assert(rgb[j] >= 0 && rgb[j] <= 1);
                    if (v <= 100) NEAR(rgb[j], y + (ref[j] - y) * v / 100.f);
                }
                assert(rgb[3] == ref[3]);
            }
            if (v == 200 && (area == 0 || area == 6)) {
                assert(frame.shallow[0] == 0 && frame.deep[0] == 0);
                assert(frame.shallow[1] > base.shallow[1] && frame.deep[2] > base.deep[2]);
            }
            assert(!memcmp(frame.foam, base.foam, sizeof frame.foam));
            assert(!memcmp(frame.look, base.look, sizeof frame.look));
            if (v == 100) assert(!memcmp(&frame, &base, sizeof frame));
        }
        g_settings.remaster_water_vibrance = 100;
        settings_remaster_publish();
        remaster_config_fill(&frame, area);
        assert(!memcmp(&frame, &base, sizeof frame));
    }

    // Halfway from the village to the default, change vibrance without advancing time.
    frame.time[1] = 1;
    remaster_config_fill(&frame, 0);
    RemasterFrame halfway = frame;
    frame.time[1] = 0;
    g_settings.remaster_water_vibrance = 150;
    settings_remaster_publish();
    remaster_config_fill(&frame, 0);
    NEAR(luminance(frame.shallow), luminance(halfway.shallow));
    g_settings.remaster_water_vibrance = 100;
    settings_remaster_publish();
    remaster_config_fill(&frame, 0);
    assert(!memcmp(frame.shallow, halfway.shallow, sizeof frame.shallow));
    assert(!memcmp(frame.deep, halfway.deep, sizeof frame.deep));
}

int main(int argc, char **argv) {
    settings_load();
    settings_save();
    assert(!remaster_on(NULL) && !remaster_on("unknown"));
    assert(remaster_on("water") == (argc > 1));
    assert(remaster_on("grass") == (g_settings.remaster && g_settings.remaster_grass));
    assert(settings_water_vibrance() == 70);
    g_settings.remaster_water_vibrance = 100;  // (the area colours unchanged)
    settings_remaster_publish();
    RemasterFrame f = {.time = {0, .5f, 0, 1}};
    remaster_config_fill(&f, 1);
    const char *shallow = strstr(remaster_areas, "shallow = #");
    unsigned red;
    assert(shallow && sscanf(shallow, "shallow = #%2x", &red) == 1);
    NEAR(f.shallow[0], powf(red / 255.f, 2.2f));
    float width = f.sun[3], strength = f.ambient[3], bed_light = f.look[3];
    assert(width >= 0 && width <= 100 && strength >= 0 && strength <= 1);
    NEAR(f.shallow[3], .30f);
    NEAR(f.look[0], 1.05f);
    NEAR(f.look[2], .89f);
    NEAR(f.look2[1], 5.4f);
    if (argc == 1) {
        test_vibrance();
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
              "outer_foam_width = -1\nouter_foam_strength = 1.1\n"
              "reflection = -1\nbed_light = 2oops\n[default]\nshallow = #0080ff\n"
              "outer_foam_width = 3.25\nouter_foam_strength = 0.6\n"
              "half_depth = 2\n[debug]\nmode=6\nlayers=0x40\n");
    remaster_config_fill(&f, 5);
    NEAR(f.shallow[1], powf(128.f / 255, 2.2f));
    NEAR(f.foam[1], 0);
    NEAR(f.look[0], 2);
    NEAR(f.look[2], .89f);
    NEAR(f.look[3], bed_light);
    NEAR(f.sun[3], 3.25f);
    NEAR(f.ambient[3], .6f);
    assert(f.look2[2] == (argc == 3 ? 1 : 6) && f.look2[3] == (argc == 3 ? 32 : 64));
    write_ini(remaster_areas);
    FILE *fp = fopen("areas.ini", "ab");
    assert(fp);
    fputs("\n[icelands]\nouter_foam_width = 0\nouter_foam_strength = 0\n", fp);
    fclose(fp);
    remaster_config_fill(&f, 5);
    NEAR(f.sun[3], 0);
    NEAR(f.ambient[3], 0);
    assert(!remove("areas.ini"));
    remaster_config_fill(&f, 5);
    NEAR(f.sun[3], width);
    NEAR(f.ambient[3], strength);
    NEAR(f.look[0], .8f);
    f.time[1] = 2;
    remaster_config_fill(&f, -1);
    NEAR(f.look[0], 1.05f);
    return 0;
}
