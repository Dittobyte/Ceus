#include "remaster.h"
#include "remaster_lawn.h"
#include "../settings.h"
#include "../paths.h"
#include "../rt.h"
#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

bool remaster_on(const char *part) {
    if (!part) return false;
    if (!strcmp(part, "water")) return settings_remaster_water();
    if (!strcmp(part, "grass")) return settings_remaster_grass();
    if (!strcmp(part, "grass_universal")) return remaster_lawn_enabled();
    if (!strcmp(part, "trees")) return settings_remaster_trees();
    if (!strcmp(part, "flowers")) return settings_remaster_flowers();
    if (!strcmp(part, "ground")) return settings_remaster_ground();
    if (!strcmp(part, "particles")) return settings_remaster_particles() > 0;
    if (!strcmp(part, "light")) return settings_remaster_light();
    if (!strcmp(part, "sun_shafts")) {
        const char *e = getenv("CEUS_SUN_SHAFTS");
        if (e && *e) return atoi(e) != 0;
        return settings_remaster_sun_shafts();
    }
    return false;
}

bool remaster_lawn_enabled(void) {
    if (!settings_remaster_grass()) return false;
    const char *e = getenv("CEUS_UNIVERSAL_GRASS");
    if (e && *e) return atoi(e) != 0;
    return settings_remaster_grass_universal();
}

float remaster_sun_shafts_strength(void) {
    if (!remaster_on("sun_shafts")) return 0.0f;
    const char *e = getenv("CEUS_SUN_SHAFTS_STRENGTH");
    if (!e || !*e) return 1.0f;
    char *end;
    float v = strtof(e, &end);
    if (end == e || !isfinite(v)) return 1.0f;
    return v < 0.0f ? 0.0f : v > 2.0f ? 2.0f : v;
}

static const char *const names[] = {
    "[default]", "[fieldlands]", "[mirelands]", "[coastlands]", "[highlands]", "[icelands]", "[village]"
};
enum { AREAS = sizeof names / sizeof *names, FILE_LIMIT = 32768 };

// In frame order through look2.xy, followed by the two outer foam controls.
enum { LOOK_VALUES = 20 };
typedef struct { float v[LOOK_VALUES]; } Look;
static Look looks[AREAS], fallback;
static int mode, layers;
static const struct {
    const char *key;
    int slot;
    float min, max;
} fields[] = {
    {"shallow", 0, 0, 0}, {"deep", 4, 0, 0}, {"foam", 8, 0, 0},
    {"shore_opacity", 3, 0, 1}, {"deep_opacity", 7, 0, 1}, {"foam_width", 11, .001f, 100},
    {"half_depth", 12, .001f, 100}, {"glints", 13, 0, 4}, {"reflection", 14, 0, 1},
    {"bed_light", 15, 0, 4}, {"patch_size", 16, .001f, 100}, {"bed_pattern_size", 17, .001f, 100},
    {"outer_foam_width", 18, 0, 100}, {"outer_foam_strength", 19, 0, 1},
};
enum { FIELDS = sizeof fields / sizeof *fields };

static char *trim(char *s) {
    while (isspace((unsigned char)*s)) s++;
    size_t n = strlen(s);
    while (n && isspace((unsigned char)s[n-1])) s[--n] = 0;
    return s;
}

static bool read_field(int i, const char *s, Look *look) {
    float *v = look->v + fields[i].slot;
    if (!fields[i].max) {
        if (*s != '#' || strlen(s) != 7 || strspn(s + 1, "0123456789abcdefABCDEF") != 6) return false;
        unsigned rgb = strtoul(s + 1, NULL, 16);
        for (int j = 0; j < 3; j++) v[j] = powf(((rgb >> (16 - 8*j)) & 255) / 255.f, 2.2f);
    } else {
        char *end;
        float x = strtof(s, &end);
        if (end == s || *end || !isfinite(x) || x < fields[i].min || x > fields[i].max) return false;
        *v = x;
    }
    return true;
}

static bool read_debug(const char *s, int *out, int max) {
    char *end;
    long n = strtol(s, &end, !strncmp(s, "0x", 2) || !strncmp(s, "0X", 2) ? 16 : 10);
    if (end == s || *end || n < 0 || n > max) return false;
    *out = (int)n;
    return true;
}

static void parse(char *text, bool dev) {
    bool set[AREAS][FIELDS] = {0}, bad = false;
    int area = -1;
    mode = 0;
    layers = 254;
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
            else if (!strcmp(key, "layers")) bad |= !read_debug(value, &layers, 255);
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
            int slot = fields[i].slot;
            memcpy(looks[a].v + slot, (a ? looks[0] : fallback).v + slot,
                   (fields[i].max ? 1 : 3) * sizeof(float));
        }
    }
    const char *s = getenv("CEUS_REMASTER_DEBUG");
    if (s && *s) bad |= !read_debug(s, &mode, 6);
    s = getenv("CEUS_REMASTER_LAYERS");
    if (s && *s) bad |= !read_debug(s, &layers, 255);
    s = getenv("CEUS_WATER_PEBBLES");
    if (s && (!strcmp(s, "0") || !strcmp(s, "false") || !strcmp(s, "FALSE") ||
              !strcmp(s, "off") || !strcmp(s, "OFF")))
        layers |= 1;
    if (bad) LOG("[remaster] areas.ini: invalid or missing values, using defaults\n");
}

static void update(float dt) {
    static bool ready, external;
    static char path[1024], previous[FILE_LIMIT], text[FILE_LIMIT];
    static float wait;
    if (!ready) {
        ready = true;
        snprintf(text, sizeof text, "%s", remaster_areas);
        parse(text, false);
        fallback = looks[0];
        const char *dir = getenv("CEUS_REMASTER_DIR"), *dev = getenv("CEUS_DEV");
        if (dir && *dir) {
            int n = snprintf(path, sizeof path, "%s/areas.ini", dir);
            if (n < 0 || n >= (int)sizeof path) path[0] = 0;
        } else if (dev && !strcmp(dev, "1")) {
            if (!rt_resource(NULL, "runtime/remaster/areas.ini", path, sizeof path) &&
                !rt_resource(NULL, "../runtime/remaster/areas.ini", path, sizeof path))
                strcpy(path, "runtime/remaster/areas.ini");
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
            LOG("[remaster] cannot read %s, using built-in areas\n", path);
            snprintf(text, sizeof text, "%s", remaster_areas);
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

void remaster_config_fill(RemasterFrame *f, int area) {
    static int last = -1;
    static Look start, current;
    static float blend;
    bool still = remaster_still();
    if (still) {
        f->time[0] = 0.0f;
        f->time[1] = 0.0f;
        memset(f->ring, 0, sizeof f->ring);
    }
    float dt = fmaxf(0, f->time[1]);
    update(dt);
    if (area < 0 || area >= AREAS) area = 0;
    if (area != last) {
        start = current;
        blend = last < 0 ? 1 : 0;
    }
    last = f->time[3] ? area : -1;
    blend = (last < 0 || still) ? 1 : fminf(1, blend + dt * .5f);
    for (int i = 0; i < LOOK_VALUES; i++)
        current.v[i] = start.v[i] * (1 - blend) + looks[area].v[i] * blend;
    memcpy(f->shallow, current.v, sizeof f->shallow);
    memcpy(f->deep, current.v + 4, sizeof f->deep);
    // Adjust only the blended linear RGB. Leave the original bytes and blend history intact at 100%.
    int vibrance = settings_water_vibrance();
    if (vibrance != 100) {
        for (int i = 0; i < 2; i++) {
            float *rgb = i ? f->deep : f->shallow;
            float y = .2126f * rgb[0] + .7152f * rgb[1] + .0722f * rgb[2];
            for (int j = 0; j < 3; j++)
                rgb[j] = fminf(1, fmaxf(0, y + (rgb[j] - y) * (vibrance * .01f)));
            // Restore luminance after clipping by mixing towards black or white.
            float clipped = .2126f * rgb[0] + .7152f * rgb[1] + .0722f * rgb[2];
            if (clipped > y) {
                for (int j = 0; j < 3; j++) rgb[j] *= y / clipped;
            } else if (clipped < y) {
                for (int j = 0; j < 3; j++) rgb[j] += (1 - rgb[j]) * ((y - clipped) / (1 - clipped));
            }
        }
    }
    memcpy(f->foam, current.v + 8, sizeof f->foam);
    memcpy(f->look, current.v + 12, sizeof f->look);
    memcpy(f->look2, current.v + 16, 2 * sizeof(float));
    // The lighting vectors carry RGB only. Keep the frame layout unchanged.
    f->sun[3] = current.v[18];
    f->ambient[3] = current.v[19];
    f->look2[2] = mode;
    f->look2[3] = layers;
}
