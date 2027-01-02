#include "remaster_trees.h"
#include "../paths.h"
#include "../settings.h"
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    float trunk;    // Tier 1 trunk/crown primary cantilever bend (m at H=16m)
    float branch;   // Tier 2 secondary branch/bough flex (m)
    float flutter;  // Tier 3 leaf spray flutter multiplier
    float bush;     // Undergrowth bush wind shake multiplier
    float size[2];     // Height (m) where a tree starts to get stiffer, and where it is massive
    float massive[4];  // What a massive tree keeps of trunk, branch, flutter and speed
} TreeSway;
static TreeSway sway_cfg[3];

static _Atomic int tree_weather = 1;

float remaster_trees_weather_wind(int weather) {
    switch (weather) {
        case 1: return 1.00f;  // Sunny
        case 2: return 1.25f;  // Cloudy
        case 3:                // Rain
        case 4: return 1.40f;  // Snow
        case 5:                // Drought
        case 6: return 0.65f;  // Fog
        case 7:                // Rainstorm
        case 8: return 1.75f;  // Snowstorm
        default: return 1.00f;
    }
}

void remaster_trees_set_weather(int weather) {
    atomic_store_explicit(&tree_weather, (weather >= 1 && weather <= 8) ? weather : 1, memory_order_relaxed);
}

int remaster_trees_weather(void) {
    return atomic_load_explicit(&tree_weather, memory_order_relaxed);
}

float remaster_tree_sway_scale(void) {
    const char *s = getenv("CEUS_TREE_SWAY");
    if (s && *s) {
        char *end = NULL;
        float x = strtof(s, &end);
        if (end == s || !isfinite(x)) return 1.0f;
        while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n') ++end;
        if (*end) return 1.0f;
        return fminf(4.0f, fmaxf(0.0f, x));
    }
    float pct = (float)settings_remaster_tree_sway() * 0.01f;
    return fminf(4.0f, fmaxf(0.0f, pct));
}

// By height, because that is what the eye goes by: the generator's trunks are all held within 0.52 m for the game's
// colliders, so their thickness says little. Smooth, so two trees of nearly the same size move nearly the same.
float remaster_tree_stiffness(float metres) {
    const float *size = sway_cfg[VEG_TREE].size;
    if (!(size[1] > size[0])) return 0.0f;  // (no look read yet)
    float t = fminf(1.0f, fmaxf(0.0f, (metres - size[0]) / (size[1] - size[0])));
    return t * t * (3.0f - 2.0f * t);
}

// A wind clock in radians. It starts over after 100 whole turns, like the gust phase of the grass: then every
// multiple of .01 of it runs on without a jump (turned() in tree.vert.glsl). `turns` is for the 8192 s of the field
// clock and has to be a multiple of 100 for the same reason, or everything jumps when that clock starts over.
static float wind_clock(float seconds, float turns) {
    return fmodf(seconds * (turns / 8192.0f), 100.0f) * 6.283185307f;
}

// The travelling gust of the trees, in radians. It is the grass's own phase, so both bend under the same gust, and runs
// on by itself while the painted grass is off. Turning the grass on or off moves only the offset between the two:
// going over to the other clock at once would snap every tree to another place. Once a frame.
static float tree_gust(const float wind[4], float dt, const RemasterGrass *grass) {
    static double phase, offset;
    static bool started, shared;
    const double all = 628.3185307179586;  // 100 turns, like the grass
    double next = fmod(phase + fmaxf(0.0f, dt) * (double)wind[2] / fmaxf(1.0f, wind[3]) * 6.283185307179586, all);
    if (grass) {
        if (!shared) offset = started ? next - grass->blade_shade[3] : 0.0;
        next = fmod(grass->blade_shade[3] + offset + all, all);
    }
    shared = grass != NULL;
    started = true;
    phase = next;
    return (float)phase;
}

typedef struct {
    uint64_t vs, fs, hash, albedo;
    uint32_t indices;
    RemasterPart part;
} TreeDraw;
static const TreeDraw draws[] = {
#include "remaster_tree_draws.inc"
};
// Reject unrelated draws before touching their index or texture data.
static size_t first_count(uint32_t count) {
    size_t lo = 0, hi = sizeof draws / sizeof *draws;
    while (lo < hi) {
        size_t mid = lo + (hi-lo)/2;
        if (draws[mid].indices < count) lo = mid+1;
        else hi = mid;
    }
    return lo;
}

bool remaster_tree_candidate(uint64_t vs, uint64_t fs, uint32_t count) {
    for (size_t i = first_count(count); i < sizeof draws / sizeof *draws && draws[i].indices == count; ++i)
        if (draws[i].vs == vs && draws[i].fs == fs) return true;
    return false;
}

RemasterPart remaster_tree_match(uint64_t vs, uint64_t fs, uint32_t count, uint64_t hash, uint64_t albedo) {
    for (size_t i = first_count(count); i < sizeof draws / sizeof *draws && draws[i].indices == count; ++i) {
        const TreeDraw *d = &draws[i];
        if (vs == d->vs && fs == d->fs && hash == d->hash &&
            (!d->albedo || albedo == d->albedo)) return d->part;
    }
    return (RemasterPart){0};
}

// Read once per asset, never watch or parse files per draw.
void *remaster_asset(int kind, bool model, const char *name, size_t limit, size_t *size) {
    const char *root = getenv(kind == VEG_TREE ? (model ? "CEUS_TREE_MODELS" : "CEUS_TREE_LOOK")
                                             : (model ? "CEUS_FLOWER_MODELS" : "CEUS_FLOWER_LOOK"));
    char folder[2048];
    if ((!root || !*root) && (kind == VEG_TREE || kind == VEG_FLOWER)) {
        if (!rt_resource("painted", "runtime/remaster/painted", folder, sizeof folder) &&
            !rt_resource(NULL, "../runtime/remaster/painted", folder, sizeof folder)) return NULL;
        root = folder;
    }
    if (!root || !*root) root = "runtime/remaster";
    char path[2304];
    int n = snprintf(path, sizeof path, "%s/%s", root, name);
    if (n < 0 || n >= (int)sizeof path || strstr(name, "..")) return NULL;
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    char *p = NULL;
    if (!fseek(f, 0, SEEK_END)) {
        long len = ftell(f);
        if (len > 0 && (size_t)len <= limit && !fseek(f, 0, SEEK_SET)) {
            p = malloc((size_t)len + 1);
            if (p && fread(p, 1, len, f) != (size_t)len) { free(p); p = NULL; }
            if (p) { p[len] = 0; if (size) *size = len; }
        }
    }
    fclose(f);
    return p;
}

char *remaster_veg_source(int kind, int pass, bool vertex, bool flip_x, bool flip_y, bool minus_one) {
    const char *stem = kind == VEG_TREE ? "tree" : "flower";
    char file[96], prefix[256];
    snprintf(file, sizeof file, "shaders/%s.%s.glsl", stem, vertex ? "vert" : "frag");
    char *src = remaster_asset(kind, false, file, 65536, NULL);
    if (!src) return NULL;
    snprintf(prefix, sizeof prefix, "#version 460\n#define REMASTER_VERTEX %d\n#define REMASTER_PASS %d\n"
             "#define REMASTER_FLIP_X %d\n#define REMASTER_FLIP_Y %d\n#define REMASTER_DEPTH_MINUS_ONE %d\n",
             vertex, pass, flip_x, flip_y, minus_one);
    char *out = NULL, *body = strchr(src, '\n');
    if (!body || strncmp(src, "#version 460", 12)) goto done;
    ++body;
    size_t bytes = strlen(prefix) + strlen(body) + 1;
    out = malloc(bytes);
    if (!out) goto done;
    snprintf(out, bytes, "%s%s", prefix, body);
    for (int j = 0; j < 3; ++j) {
        char include[128];
        if (j == 2) strcpy(file, "shaders/prop_common.glsl");
        else if (j == 1) strcpy(file, "shaders/vegetation_light.glsl");
        else snprintf(file, sizeof file, "shaders/%s_common.glsl", stem);
        snprintf(include, sizeof include, "#include \"%s\"", file + 8);
        char *at = strstr(out, include);
        if (!at) continue;
        char *insert = remaster_asset(j ? VEG_TREE : kind, false, file, 65536, NULL);
        if (!insert) { free(out); out = NULL; break; }
        bytes += strlen(insert);
        char *next = malloc(bytes);
        if (next) snprintf(next, bytes, "%.*s%s%s", (int)(at - out), out, insert, at + strlen(include));
        free(insert); free(out); out = next;
        if (!out) break;
    }
done:
    free(src);
    return out;
}

static float *field(RemasterVegetation *v, const char *name) {
    if (!strcmp(name, "sun")) return v->sun;
    if (!strcmp(name, "sky")) return v->sky;
    if (!strcmp(name, "fog")) return v->fog;
    if (!strcmp(name, "wind")) return v->wind;
    char key[16], extra;
    int i;
    if (sscanf(name, "%15[a-z]%d%c", key, &i, &extra) != 2 || i < 0) return NULL;
    if (!strcmp(key, "look") && i < 32) return v->look[i];
    if (i >= 8) return NULL;
    if (!strcmp(key, "deep")) return v->deep[i];
    if (!strcmp(key, "middle")) return v->middle[i];
    if (!strcmp(key, "bright")) return v->bright[i];
    if (!strcmp(key, "wood")) return v->wood[i];
    return NULL;
}

static bool read_look(RemasterVegetation *v, TreeSway *sway, int kind, int area) {
    static const char *names[] = {"default","fieldlands","mirelands","coastlands","highlands","icelands","village"};
    char *ini = remaster_asset(kind, false, kind == VEG_TREE ? "trees.ini" : "flowers.ini", 65536, NULL);
    if (!ini) return false;
    *v = (RemasterVegetation){.look={[29]={35,80,140,.10f}},.debug={0,2046},.sun={1,1,1,1},.sky={1,1,1,1}};
    *sway = (TreeSway){.trunk = 0.30f, .branch = 0.18f, .flutter = 1.00f, .bush = 1.00f,
                       .size = {6.0f, 20.0f}, .massive = {.04f, .08f, .45f, .55f}};
    int section = 0;
    bool ok = true;
    for (char *p = ini, *end; p; p = end) {
        end = strchr(p, '\n');
        if (end) *end++ = 0;
        char key[32];
        if (sscanf(p, " [%31[^]]", key) == 1) {
            section = !strcmp(key, "debug") ? 2 : (!strcmp(key, "default") || !strcmp(key,names[area]));
            continue;
        }
        int off = 0;
        if (!section || sscanf(p," %31[a-zA-Z0-9_] = %n",key,&off) != 1 || !off) continue;
        if (section == 2) {
            int x;
            if (sscanf(p + off, "%d", &x) == 1) {
                if (!strcmp(key,"mode") && x >= 0 && x <= 32) v->debug[0] = x;
                if (!strcmp(key,"layers") && x >= 0 && x <= 65535) v->debug[1] = x;
            }
            continue;
        }
        if (kind == VEG_TREE && !strcmp(key, "sway")) {
            float tmp[4];
            if (sscanf(p + off, "%f %f %f %f", tmp, tmp + 1, tmp + 2, tmp + 3) != 4) { ok = false; break; }
            for (int j = 0; j < 4; ++j) if (!isfinite(tmp[j]) || tmp[j] < 0.0f) ok = false;
            if (!ok) break;
            sway->trunk   = fminf(4.0f, tmp[0]);
            sway->branch  = fminf(2.0f, tmp[1]);
            sway->flutter = fminf(4.0f, tmp[2]);
            sway->bush    = fminf(4.0f, tmp[3]);
            continue;
        }
        if (kind == VEG_TREE && !strcmp(key, "sway_size")) {
            if (sscanf(p + off, "%f %f", sway->size, sway->size + 1) != 2 || !(sway->size[0] >= 0.0f) ||
                !(sway->size[1] > sway->size[0]) || !isfinite(sway->size[1])) { ok = false; break; }
            continue;
        }
        if (kind == VEG_TREE && !strcmp(key, "sway_massive")) {
            float *m = sway->massive;
            if (sscanf(p + off, "%f %f %f %f", m, m + 1, m + 2, m + 3) != 4) { ok = false; break; }
            for (int j = 0; j < 4; ++j) if (!(m[j] >= 0.0f && m[j] <= 1.0f)) ok = false;
            if (!ok) break;
            continue;
        }
        float *f = field(v,key);
        if (!f) continue;
        if (sscanf(p + off,"%f %f %f %f", f, f+1, f+2, f+3) != 4) { ok = false; break; }
        for (int j = 0; j < 4; ++j) if (!isfinite(f[j])) ok = false;
    }
    free(ini);
    return ok && (kind != VEG_TREE || (v->look[9][3] > 0 && v->look[9][0] > 0 && v->look[9][0] < 1));
}

bool remaster_veg_frame(RemasterVegetation *v, int kind, const RemasterFrame *scene, const RemasterGrass *grass) {
    static RemasterVegetation look[3];
    static int loaded[3], last[3];
    int area = (int)scene->time[2];
    if (!scene->time[3] || area < 1 || area > 6) return false;
    bool fresh = last[kind] != area;
    if (fresh) {
        last[kind] = area;
        loaded[kind] = read_look(&look[kind], &sway_cfg[kind], kind, area);
    }
    if (!loaded[kind]) return false;
    const char *still_env = getenv("CEUS_REMASTER_STILL");
    bool still = still_env && !strcmp(still_env, "1");
    *v = look[kind];
    memcpy(v->time, scene->time, 16);
    if (still) {
        v->time[0] = 0.0f;
        v->time[1] = 0.0f;
    }
    memcpy(v->eye, scene->eye, 12);
    remaster_grass_chest(v->body, &v->look[31][2]);
    if (kind == VEG_TREE) {
        // The wind rises and drops over seconds: a part of the bend is a steady lean, so a new weather taken over at
        // once would throw every crown aside in one frame.
        static float weather_gain;
        float weather_target = remaster_trees_weather_wind(remaster_trees_weather());
        if (fresh || still) weather_gain = weather_target;
        else weather_gain += (weather_target - weather_gain) * (1.0f - expf(-fmaxf(0.0f, scene->time[1]) / 4.0f));
        float sway_scale = still ? 0.0f : remaster_tree_sway_scale();
        float base_wind = 1.0f;
        if (grass) {
            memcpy(v->look[30], grass->wind, 16);
            v->wind[0] *= grass->wind[1];
            v->wind[3] = grass->wind[0] * .01745329252f;
            base_wind = fminf(2.5f, fmaxf(0.0f, grass->wind[1] / 0.3f));
        } else {
            v->look[30][0] = 15.0f;
            v->look[30][1] = 0.3f;
            v->look[30][2] = 72.0f;
            v->look[30][3] = 1750.0f;
            v->wind[0] *= 0.3f;
            v->wind[3] = 15.0f * .01745329252f;
        }
        v->wind[0] = still ? 0.0f : v->wind[0] * sway_cfg[kind].flutter * weather_gain * sway_scale;
        v->look[31][0] = still ? 0.0f : tree_gust(v->look[30], scene->time[1], grass);
        v->wind[1] = still ? 0.0f : wind_clock(v->time[0], 3200.0f);  // 2.6 s a turn
        v->wind[2] = still ? 0.0f : wind_clock(v->time[0], 1200.0f);  // 6.8 s
        if (!remaster_weather_surfaces_enabled()) {
            memset(v->look[12], 0, sizeof v->look[12]);
        } else if (grass) {
            memcpy(v->look[12], grass->weather, sizeof v->look[12]);
        } else {
            int forced = remaster_weather_force_id();
            remaster_weather_targets(forced ? forced : 1, v->look[12]);
        }
        float drive = still ? 0.0f : base_wind * weather_gain * sway_scale;
        memcpy(v->look[11], sway_cfg[kind].massive, sizeof v->look[11]);
        v->look[31][1] = sway_cfg[kind].trunk * drive;
        v->look[31][3] = sway_cfg[kind].branch * drive;
        v->look[13][0] = sway_cfg[kind].bush * drive;
    }
    return true;
}

// Culling boxes of the models that seeded trees replace, for the archive mount.
FILE *remaster_tree_bounds_file(void) {
    const char *root = getenv("CEUS_TREE_MODELS");
    char folder[2048], path[2304];
    if (!root || !*root) {
        if (!rt_resource("painted", "runtime/remaster/painted", folder, sizeof folder) &&
            !rt_resource(NULL, "../runtime/remaster/painted", folder, sizeof folder)) return NULL;
        root = folder;
    }
    int n = snprintf(path, sizeof path, "%s/trees/bounds.tsv", root);
    return n > 0 && n < (int)sizeof path ? fopen(path,"r") : NULL;
}
