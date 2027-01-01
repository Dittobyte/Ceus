#include "remaster_grass.h"
#include "../paths.h"
#include "../settings.h"
#include "../rt.h"
#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

static const char *const names[] = {
    "[default]", "[fieldlands]", "[mirelands]", "[coastlands]", "[highlands]", "[icelands]", "[village]"
};
enum { AREAS = sizeof names / sizeof *names, FILE_LIMIT = 32768 };

enum { WIND, SHAPE, SHADE, SUNNY, BLADE, TALL_SHADE, TALL_SUNNY, TALL_BLADE, OTHER, TINT, FRESH, MEADOW, LATE_SUMMER, DRY, VARIATION, GROUPS };
typedef struct { float v[GROUPS][4]; } Look;
static Look looks[AREAS], fallback;
static int mode, layers;
static const struct {
    const char *key;
    int group, slot, count;
    float min, max;
} fields[] = {
    {"fresh", FRESH, 0, 2, 0, 2}, {"meadow", MEADOW, 0, 2, 0, 2},
    {"late_summer", LATE_SUMMER, 0, 2, 0, 2}, {"dry", DRY, 0, 2, 0, 2},
    {"variation", VARIATION, 0, 3, 0, 1},
    {"albedo", OTHER, 2, 1, 0, 2}, {"tint", TINT, 0, 3, 0, 4},
    {"ground_red", OTHER, 3, 1, 0, 2},
    {"shade", SHADE, 0, 3, 0, 4}, {"sunny", SUNNY, 0, 3, 0, 4},
    {"blade_shade", BLADE, 0, 3, 0, 4}, {"tall_shade", TALL_SHADE, 0, 3, 0, 4},
    {"tall_sunny", TALL_SUNNY, 0, 3, 0, 4}, {"tall_blade", TALL_BLADE, 0, 3, 0, 4},
    {"tall_height", TALL_SHADE, 3, 1, .1f, 4}, {"width", SHAPE, 3, 1, .1f, 4},
    {"bend", TALL_SUNNY, 3, 1, 0, 3}, {"translucency", TALL_BLADE, 3, 1, 0, 2},
    {"heading", WIND, 0, 1, -360, 360}, {"strength", WIND, 1, 1, 0, 2},
    {"speed", WIND, 2, 1, 0, 1000}, {"gust_size", WIND, 3, 1, 1, 10000},
    {"low_cut", SHAPE, 0, 1, 0, 100}, {"press", SHAPE, 1, 1, 0, 100},
    {"fade_start", OTHER, 0, 1, 0, 199}, {"fade_end", SHAPE, 2, 1, 1, 200},
    {"quality", OTHER, 1, 1, 0, 1},
};
enum { FIELDS = sizeof fields / sizeof *fields };

static char *trim(char *s) {
    while (isspace((unsigned char)*s)) s++;
    size_t n = strlen(s);
    while (n && isspace((unsigned char)s[n-1])) s[--n] = 0;
    return s;
}

static bool read_field(int i, const char *s, Look *look) {
    float *v = look->v[fields[i].group] + fields[i].slot;
    for (int j = 0; j < fields[i].count; j++) {
        char *end;
        float x = strtof(s, &end);
        if (end == s || !isfinite(x) || x < fields[i].min || x > fields[i].max) return false;
        if (*end && !isspace((unsigned char)*end)) return false;
        if (!strcmp(fields[i].key, "quality") && x != 0 && x != 1) return false;
        v[j] = x;
        s = end;
    }
    return !*s;
}

static bool read_debug(const char *s, int *out, int max) {
    char *end;
    long n = strtol(s, &end, !strncmp(s, "0x", 2) || !strncmp(s, "0X", 2) ? 16 : 10);
    if (end == s || *end || n < 0 || n > max) return false;
    *out = (int)n;
    return true;
}

static bool read_env_float(const char *name, float min, float max, float *out) {
    const char *s = getenv(name);
    if (!s || !*s) return false;
    char *end;
    float x = strtof(s, &end);
    if (end == s || *end || !isfinite(x)) return false;
    *out = fminf(max, fmaxf(min, x));
    return true;
}

static void parse(char *text, bool dev) {
    bool set[AREAS][FIELDS] = {0}, bad = false;
    int area = -1;
    mode = 0;
    layers = 1022;
    char *next;
    for (char *line = strtok_r(text, "\n", &next); line; line = strtok_r(NULL, "\n", &next)) {
        line[strcspn(line, ";")] = 0;
        char *key = trim(line);
        if (!*key || *key == '#') continue;
        if (*key == '[') {
            for (area = 0; area < AREAS; area++) if (!strcmp(key, names[area])) break;
            if (area == AREAS && strcmp(key, "[debug]")) { bad = true; area = -1; }
            continue;
        }
        char *value = strchr(key, '=');
        if (!value || area < 0) { bad = true; continue; }
        *value++ = 0;
        key = trim(key);
        value = trim(value);
        if (area == AREAS) {
            if (!dev) continue;
            if (!strcmp(key, "mode")) bad |= !read_debug(value, &mode, 6);
            else if (!strcmp(key, "layers")) bad |= !read_debug(value, &layers, 1023);
            else bad = true;
            continue;
        }
        int i = 0;
        while (i < FIELDS && strcmp(key, fields[i].key)) i++;
        if (i == FIELDS) { bad = true; continue; }
        set[area][i] = read_field(i, value, &looks[area]);
        bad |= !set[area][i];
    }
    // Resolve inheritance after parsing so section order doesn't matter.
    for (int a = 0; a < AREAS; a++) {
        for (int i = 0; i < FIELDS; i++) {
            if (set[a][i]) continue;
            if (!a) bad = true;
            int group = fields[i].group, slot = fields[i].slot;
            const Look *base = a ? &looks[0] : &fallback;
            memcpy(looks[a].v[group] + slot, base->v[group] + slot, fields[i].count * sizeof(float));
        }
        if (looks[a].v[OTHER][0] >= looks[a].v[SHAPE][2]) {
            bad = true;
            const Look *base = a ? &looks[0] : &fallback;
            looks[a].v[OTHER][0] = base->v[OTHER][0];
            looks[a].v[SHAPE][2] = base->v[SHAPE][2];
        }
    }
    const char *s = getenv("CEUS_GRASS_DEBUG");
    if (s && *s) bad |= !read_debug(s, &mode, 6);
    s = getenv("CEUS_GRASS_LAYERS");
    if (s && *s) bad |= !read_debug(s, &layers, 1023);
    if (bad) LOG("[remaster] grass.ini: invalid or missing values, using defaults\n");
}

static void update(float dt) {
    static bool ready, external;
    static char path[1024], previous[FILE_LIMIT], text[FILE_LIMIT];
    static float wait;
    if (!ready) {
        ready = true;
        snprintf(text, sizeof text, "%s", remaster_grass_ini);
        parse(text, false);
        fallback = looks[0];
        const char *dir = getenv("CEUS_REMASTER_DIR"), *dev = getenv("CEUS_DEV");
        if (dir && *dir) {
            int n = snprintf(path, sizeof path, "%s/grass.ini", dir);
            if (n < 0 || n >= (int)sizeof path) path[0] = 0;
        } else if (dev && !strcmp(dev, "1")) {
            if (!rt_resource(NULL, "runtime/remaster/grass.ini", path, sizeof path) &&
                !rt_resource(NULL, "../runtime/remaster/grass.ini", path, sizeof path))
                strcpy(path, "runtime/remaster/grass.ini");
        }
        external = true; // Report a missing file once, including on first use.
    }
    if (!*path || (wait -= dt) > 0) return;
    wait = .25f;
    // A short file comparison also catches two saves within one filesystem clock tick.
    FILE *fp = fopen(path, "rb");
    size_t n = fp ? fread(text, 1, sizeof text, fp) : 0;
    bool ok = fp && !ferror(fp) && n && n < sizeof text && !memchr(text, 0, n);
    if (fp) fclose(fp);
    if (!ok) {
        if (external) {
            LOG("[remaster] cannot read %s, using built-in grass\n", path);
            snprintf(text, sizeof text, "%s", remaster_grass_ini);
            parse(text, false);
        }
        external = false;
        return;
    }
    text[n] = 0;
    if (external && !strcmp(previous, text)) return;
    external = true;
    memcpy(previous, text, n + 1);
    parse(text, true);
}

// Adjust only green pigments. Fade the effect out towards frost and brown soil.
static void grass_colour(float *rgb, int vibrance, const float *preset) {
    float green = rgb[1] - fmaxf(rgb[0], rgb[2]);
    if (green <= 0 || (vibrance == 100 && !preset[0] && preset[1] == 1)) return;
    float amount = fminf(1, 5 * green / rgb[1]);
    float y = .2126f * rgb[0] + .7152f * rgb[1] + .0722f * rgb[2];
    float shift = amount * preset[0] * green;
    float red = shift * .75f;
    float blue = -shift * .22f;
    rgb[0] += red;
    rgb[2] += blue;
    rgb[1] -= (.2126f * red + .0722f * blue) / .7152f;
    float saturation = 1 + amount * (vibrance * .01f * preset[1] - 1);
    for (int j = 0; j < 3; j++)
        rgb[j] = fminf(1, fmaxf(0, y + (rgb[j] - y) * saturation));
    // Restore luminance after clipping, as for water vibrance.
    float clipped = .2126f * rgb[0] + .7152f * rgb[1] + .0722f * rgb[2];
    if (clipped > y) {
        for (int j = 0; j < 3; j++) rgb[j] *= y / clipped;
    } else if (clipped < y && clipped < 1) {
        for (int j = 0; j < 3; j++) rgb[j] += (1 - rgb[j]) * ((y - clipped) / (1 - clipped));
    }
}

void remaster_grass_config_fill(RemasterGrass *g, int area) {
    static int last = -1;
    static Look start, current;
    static float blend;
    const char *still_env = getenv("CEUS_REMASTER_STILL");
    bool still = still_env && !strcmp(still_env, "1");
    if (still) {
        g->time[0] = 0.0f;
        g->time[1] = 0.0f;
    }
    float dt = fmaxf(0, g->time[1]);
    update(dt);
    if (area < 0 || area >= AREAS) area = 0;
    if (area != last) {
        start = current;
        blend = last < 0 ? 1 : 0;
    }
    last = g->time[3] ? area : -1;
    blend = (last < 0 || still) ? 1 : fminf(1, blend + dt * .5f);
    for (int i = 0; i < GROUPS; i++)
        for (int j = 0; j < 4; j++)
            current.v[i][j] = start.v[i][j] * (1 - blend) + looks[area].v[i][j] * blend;
    float *out[] = {g->wind, g->shape, g->shade, g->sunny, g->blade_shade,
                    g->tall_shade, g->tall_sunny, g->tall_blade};
    for (int i = 0; i < OTHER; i++) memcpy(out[i], current.v[i], sizeof current.v[i]);
    // The palette is linear. The renderer handles the sRGB attachment conversion.
    for (int i = SHADE; i <= TALL_BLADE; i++)
        for (int j = 0; j < 3; j++)
            out[i][j] *= current.v[OTHER][2] * current.v[TINT][j];
    g->shade[0] *= current.v[OTHER][3];
    // The area file gives the values at the player's default slider positions.
    GrassSettings player = settings_grass();
    for (int i = SHADE; i <= TALL_BLADE; i++)
        grass_colour(out[i], player.vibrance, current.v[FRESH + player.colour]);
    for (int i = 0; i < 3; i++)
        g->variation[i] = current.v[VARIATION][i] * fminf(1, player.vibrance * .01f);
    g->wind[1] = fminf(2, g->wind[1] * (float)player.wind / .3f);
    g->wind[2] *= player.speed / 72.f;
    g->wind[3] *= player.gust / 1750.f;
    read_env_float("CEUS_GRASS_WIND_SPEED", 0.0f, 1000.0f, &g->wind[2]);
    read_env_float("CEUS_GRASS_BEND", 0.0f, 3.0f, &g->tall_sunny[3]);
    read_env_float("CEUS_GRASS_TRANSLUCENCY", 0.0f, 2.0f, &g->tall_blade[3]);
    g->eye[3] = current.v[OTHER][0] * (player.distance / 32.f);
    g->shape[2] *= player.distance / 32.f;
    g->shade[3] = player.height * .01f;
    g->sunny[3] = !player.ground;

    // All coefficients of the travelling wave are multiples of 0.01.
    // Wrapping after 100 cycles preserves every harmonic.
    static double cycles;
    if (still) {
        g->blade_shade[3] = 0.0f;
    } else {
        if (g->time[3]) cycles = fmod(cycles + dt * (double)g->wind[2] / g->wind[3], 100.);
        g->blade_shade[3] = (float)(cycles * 6.283185307179586);
    }
    g->debug[0] = mode;
    g->debug[1] = layers;
    g->debug[2] = looks[area].v[OTHER][1];
}
