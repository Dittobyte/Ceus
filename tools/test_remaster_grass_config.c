#include "remaster/remaster_grass.h"
#include "settings.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static GrassSettings player = {.vibrance = 100, .wind = .3, .gust = 1750, .speed = 72, .distance = 32, .height = 200, .ground = true};
GrassSettings settings_grass(void) { return player; }

bool rt_resource(const char *name, const char *dev, char *out, size_t n) {
    if (strcmp(dev, "../runtime/remaster/grass.ini")) return false;
    snprintf(out, n, "grass.ini");
    return true;
}

#define NEAR(x, y) assert(fabsf((x) - (y)) < .00001f)
int main(int argc, char **argv) {
    RemasterGrass g = {.time = {0, .5f, 0, 1}, .eye = {9, 8, 7}, .body = {{5}}};
    remaster_grass_config_fill(&g, 1);
    NEAR(g.shade[0], .056f * .66f * .90f);
    NEAR(g.sunny[1], .773f * .32f);
    NEAR(g.blade_shade[2], .099f * .17f);
    NEAR(g.tall_sunny[0], .052f * .66f);
    NEAR(g.tall_shade[3], 1.15f);
    NEAR(g.tall_sunny[3], 1.0f);
    NEAR(g.tall_blade[3], 1.0f);
    assert(g.eye[0] == 9 && g.eye[2] == 7 && g.body[0][0] == 5);
    NEAR(g.eye[3], 21.44f);
    assert(g.shape[2] == 32 && g.wind[3] == 1750);
    assert(g.wind[0] == 15 && g.wind[1] == .3f && g.wind[2] == 72);
    assert(g.shape[0] == 12 && g.shape[1] == 25 && g.shape[3] == 1);
    assert(g.debug[0] == (argc == 1 ? 0 : argc == 2 ? 4 : 1));
    assert(g.debug[1] == (argc == 1 ? 1022 : argc == 2 ? 512 : 32));
    for (int i = 1; i <= 4; i++) {
        remaster_grass_config_fill(&g, 2);
        NEAR(g.shade[0], (.056f + .046f * i / 4) * .66f * .90f);
    }
    g.time[3] = 0;
    remaster_grass_config_fill(&g, 2);
    g.time[3] = 1;
    remaster_grass_config_fill(&g, 5);
    NEAR(g.sunny[2], 1.16f * .32f);
    if (argc == 1) {
        const float red[] = {.230f, .230f, .560f, .216f, .560f, .92f, .216f};
        g.time[1] = 2;
        for (int area = 0; area < 7; area++) {
            remaster_grass_config_fill(&g, area);
            NEAR(g.sunny[0], red[area] * (area == 5 ? .32f : .66f));
            if (area == 3 || area == 6) {
                NEAR(g.sunny[1], .774f * .32f);
                NEAR(g.sunny[2], .190f * .17f);
                NEAR(g.shade[1], .219f * .32f);
                NEAR(g.blade_shade[0], .085f * .66f);
            }
        }
        for (int i = 0; i < 3; i++) assert(g.variation[i] > 0);
        float fresh = g.sunny[0];
        float luma = .2126f * fresh + .7152f * g.sunny[1] + .0722f * g.sunny[2];
        for (int colour = 1; colour <= 3; colour++) {
            player.colour = colour;
            remaster_grass_config_fill(&g, 6);
            assert(g.sunny[0] > fresh);
            fresh = g.sunny[0];
            NEAR(.2126f * fresh + .7152f * g.sunny[1] + .0722f * g.sunny[2], luma);
            assert(g.tall_sunny[0] < fresh);
        }
        player.vibrance = 0;
        remaster_grass_config_fill(&g, 6);
        for (int i = 0; i < 3; i++) NEAR(g.variation[i], 0);
        NEAR(g.sunny[0], luma);
        NEAR(g.sunny[2], luma);
        player.vibrance = 200;
        remaster_grass_config_fill(&g, 5);
        NEAR(g.sunny[2], 1.16f * .32f);
        remaster_grass_config_fill(&g, 2);
        NEAR(g.sunny[0], .560f * .66f);
        remaster_grass_config_fill(&g, 6);
        NEAR(.2126f * g.sunny[0] + .7152f * g.sunny[1] + .0722f * g.sunny[2], luma);
        float phase = g.blade_shade[3];
        player = (GrassSettings){.vibrance = 100, .wind = 2, .gust = 300, .speed = 0, .distance = 8, .height = 200};
        g.time[0] = 7345;
        g.time[1] = .1f;
        remaster_grass_config_fill(&g, 6);
        NEAR(g.blade_shade[3], phase);
        NEAR(g.eye[3], .67f * 8);
        assert(g.shape[2] == 8 && g.shade[3] == 2 && fabsf(g.tall_shade[3] - 1.15f) < .00001f && g.sunny[3] == 1);
        player.speed = 300;
        remaster_grass_config_fill(&g, 6);
        NEAR(g.blade_shade[3], phase + .62831853f);
        // Verify CEUS_GRASS_WIND_SPEED, CEUS_GRASS_BEND, and CEUS_GRASS_TRANSLUCENCY env overrides.
#ifdef _WIN32
        _putenv_s("CEUS_GRASS_WIND_SPEED", "144");
        _putenv_s("CEUS_GRASS_BEND", "1.75");
        _putenv_s("CEUS_GRASS_TRANSLUCENCY", "0.45");
#else
        setenv("CEUS_GRASS_WIND_SPEED", "144", 1);
        setenv("CEUS_GRASS_BEND", "1.75", 1);
        setenv("CEUS_GRASS_TRANSLUCENCY", "0.45", 1);
#endif
        remaster_grass_config_fill(&g, 6);
        NEAR(g.wind[2], 144.0f);
        NEAR(g.tall_sunny[3], 1.75f);
        NEAR(g.tall_blade[3], 0.45f);
#ifdef _WIN32
        _putenv_s("CEUS_GRASS_WIND_SPEED", "");
        _putenv_s("CEUS_GRASS_BEND", "");
        _putenv_s("CEUS_GRASS_TRANSLUCENCY", "");
#else
        unsetenv("CEUS_GRASS_WIND_SPEED");
        unsetenv("CEUS_GRASS_BEND");
        unsetenv("CEUS_GRASS_TRANSLUCENCY");
#endif
        return 0;
    }

    FILE *fp = fopen("grass.ini", "wb");
    assert(fp);
    fputs("[icelands]\nshade=1 2 bad\nsunny=.8 1 2\nstrength=nan\nwidth=4oops\n"
          "fade_end=20\nquality=0\ngust_size=0\nbend=1.4\ntranslucency=0.6\n[default]\nshade=.1 .2 .3\n"
          "press=30\n[debug]\nmode=6\nlayers=0x40\n", fp);
    fclose(fp);
    remaster_grass_config_fill(&g, 5);
    NEAR(g.shade[0], .1f * .66f * .90f);
    NEAR(g.sunny[2], 2 * .17f);
    NEAR(g.tall_sunny[3], 1.4f);
    NEAR(g.tall_blade[3], 0.6f);
    assert(g.wind[1] == .3f && g.wind[3] == 1750 && g.shape[3] == 1 && g.shape[1] == 30);
    assert(g.shape[2] == 32 && g.debug[2] == 0);
    assert(g.debug[0] == (argc == 2 ? 6 : 1) && g.debug[1] == (argc == 2 ? 64 : 32));
    remaster_grass_config_fill(&g, 5);
    assert(!remove("grass.ini"));
    remaster_grass_config_fill(&g, 5);
    NEAR(g.sunny[2], 1.16f * .32f);
    assert(g.debug[2] == 1);
    g.time[1] = 2;
    remaster_grass_config_fill(&g, -1);
    NEAR(g.shade[0], .056f * .66f * .90f);
    return 0;
}
