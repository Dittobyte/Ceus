// Single-shader replacement and post-translation GLSL rewrite system for the Vulkan backend.
#include "shader_replace.h"
#include "shaders.h"

#include <ctype.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#endif

// ================================================================== config & registry

#define MAX_BUILTIN_REPLACEMENTS 128
#define MAX_CUSTOM_REWRITES 32
#define MAX_DUMPED_SHADERS 2048
#define MAX_OVERRIDE_FILE_BYTES (4 * 1024 * 1024)

typedef struct {
    int stage;
    uint64_t hash;
    char name[96];
    char *glsl;
} BuiltinReplacement;

typedef struct {
    uint32_t stage_mask;
    uint64_t hash;  // 0 = all shaders in stage_mask
    char name[96];
    ShaderRewriteFn fn;
    void *userdata;
} CustomRewrite;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static bool g_env_loaded;
static bool g_kill_switch;           // CEUS_SHADER_REPLACE=0
static bool g_file_overrides;        // CEUS_SHADER_REPLACE=1 or CEUS_SHADER_REPLACE_DIR set
static char g_override_dir[512];     // default "shaders"
static bool g_dump_enabled;          // CEUS_SHADER_DUMP=<dir>
static char g_dump_dir[512];

static int g_soft_env = -1;          // -1 unset, 0 forced off, 1 forced on
static atomic_bool g_soft_runtime;   // runtime flag (hookable from settings)
static float g_soft_radius = 1.75f;  // texels
static int g_soft_taps = 12;         // Vogel disk taps
static float g_soft_cascade_margin = 0.10f;

static BuiltinReplacement g_builtins[MAX_BUILTIN_REPLACEMENTS];
static int g_nbuiltins;
static CustomRewrite g_rewrites[MAX_CUSTOM_REWRITES];
static int g_nrewrites;

static struct { int stage; uint64_t hash; } g_dumped[MAX_DUMPED_SHADERS];
static int g_ndumped;

static const char *get_env_nonempty(const char *name) {
    const char *v = getenv(name);
    return (v && v[0]) ? v : NULL;
}

static void make_dir_one(const char *path) {
#ifdef _WIN32
    _mkdir(path);
#else
    mkdir(path, 0755);
#endif
}

static void make_dirs(const char *dir) {
    char buf[512];
    size_t len = strlen(dir);
    if (!len || len >= sizeof buf) return;
    memcpy(buf, dir, len + 1);
    for (size_t i = 1; i < len; i++) {
        if (buf[i] == '/' || buf[i] == '\\') {
            char saved = buf[i];
            buf[i] = '\0';
            if (!(i == 2 && buf[1] == ':')) make_dir_one(buf);
            buf[i] = saved;
        }
    }
    make_dir_one(buf);
}

static void load_env_locked(void) {
    g_kill_switch = false;
    g_file_overrides = false;
    snprintf(g_override_dir, sizeof g_override_dir, "%s", "shaders");
    g_dump_enabled = false;
    g_dump_dir[0] = '\0';
    g_soft_env = -1;
    g_soft_radius = 1.75f;
    g_soft_taps = 12;
    g_soft_cascade_margin = 0.10f;

    const char *rep = get_env_nonempty("CEUS_SHADER_REPLACE");
    if (rep) {
        if (!strcmp(rep, "0") || !strcmp(rep, "off") || !strcmp(rep, "false")) {
            g_kill_switch = true;
        } else if (!strcmp(rep, "1") || !strcmp(rep, "on") || !strcmp(rep, "true")) {
            g_file_overrides = true;
        }
    }
    const char *dir = get_env_nonempty("CEUS_SHADER_REPLACE_DIR");
    if (dir && !g_kill_switch) {
        snprintf(g_override_dir, sizeof g_override_dir, "%s", dir);
        g_file_overrides = true;
    }
    const char *dump = get_env_nonempty("CEUS_SHADER_DUMP");
    if (dump) {
        snprintf(g_dump_dir, sizeof g_dump_dir, "%s", dump);
        g_dump_enabled = true;
    }
    const char *soft = get_env_nonempty("CEUS_SOFT_SHADOWS");
    if (soft) {
        if (!strcmp(soft, "0") || !strcmp(soft, "off") || !strcmp(soft, "false")) g_soft_env = 0;
        else if (!strcmp(soft, "1") || !strcmp(soft, "on") || !strcmp(soft, "true")) g_soft_env = 1;
    }
    const char *rad = get_env_nonempty("CEUS_SOFT_SHADOWS_RADIUS");
    if (rad) {
        float r = strtof(rad, NULL);
        if (isfinite(r)) {
            if (r < 0.5f) r = 0.5f;
            if (r > 4.0f) r = 4.0f;
            g_soft_radius = r;
        }
    }
    const char *taps = get_env_nonempty("CEUS_SOFT_SHADOWS_TAPS");
    if (taps) {
        int t = atoi(taps);
        if (t < 4) t = 4;
        if (t > 16) t = 16;
        g_soft_taps = t;
    }
    const char *cm = get_env_nonempty("CEUS_SOFT_SHADOWS_CASCADE_BLEND");
    if (cm) {
        float m = strtof(cm, NULL);
        if (isfinite(m)) {
            if (m < 0.0f) m = 0.0f;
            if (m > 0.25f) m = 0.25f;
            g_soft_cascade_margin = m;
        }
    }
    g_env_loaded = true;
}

static void ensure_env_locked(void) {
    if (!g_env_loaded) load_env_locked();
}

void shader_replace_reload_env(void) {
    pthread_mutex_lock(&g_lock);
    load_env_locked();
    g_ndumped = 0;
    pthread_mutex_unlock(&g_lock);
}

void shader_replace_reset(void) {
    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < g_nbuiltins; i++) free(g_builtins[i].glsl);
    g_nbuiltins = 0;
    g_nrewrites = 0;
    g_ndumped = 0;
    atomic_store(&g_soft_runtime, false);
    pthread_mutex_unlock(&g_lock);
}

void shader_replace_set_soft_shadows(bool enabled) {
    atomic_store(&g_soft_runtime, enabled);
}

static bool soft_shadows_active_locked(void) {
    if (g_kill_switch) return false;
    if (g_soft_env == 0) return false;
    if (g_soft_env == 1) return true;
    return atomic_load(&g_soft_runtime);
}

bool shader_replace_soft_shadows_enabled(void) {
    pthread_mutex_lock(&g_lock);
    ensure_env_locked();
    bool on = soft_shadows_active_locked();
    pthread_mutex_unlock(&g_lock);
    return on;
}

const char *shader_replace_stage_name(int stage) {
    switch (stage) {
    case STAGE_VERTEX: return "vs";
    case STAGE_FRAGMENT: return "fs";
    case STAGE_GEOMETRY: return "gs";
    case STAGE_TESS_CTRL: return "tcs";
    case STAGE_TESS_EVAL: return "tes";
    case STAGE_COMPUTE: return "cs";
    default: return "sh";
    }
}

uint64_t shader_replace_hash_source(const char *src, int stage) {
    uint64_t h = 0xcbf29ce484222325ull ^ ((uint64_t)(uint32_t)stage * 0x9E3779B97F4A7C15ull);
    if (!src) return h;
    for (const unsigned char *p = (const unsigned char *)src; *p; p++) {
        h ^= (uint64_t)*p;
        h *= 0x100000001B3ull;
    }
    return h;
}

static uint64_t hash_bytes(uint64_t h, const void *data, size_t n) {
    const unsigned char *p = (const unsigned char *)data;
    for (size_t i = 0; i < n; i++) {
        h ^= (uint64_t)p[i];
        h *= 0x100000001B3ull;
    }
    return h;
}

bool shader_replace_register(int stage, uint64_t program_hash, const char *name, const char *glsl_src) {
    if (!glsl_src || !glsl_src[0]) return false;
    char *copy = strdup(glsl_src);
    if (!copy) return false;
    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < g_nbuiltins; i++) {
        if (g_builtins[i].stage == stage && g_builtins[i].hash == program_hash) {
            free(g_builtins[i].glsl);
            g_builtins[i].glsl = copy;
            snprintf(g_builtins[i].name, sizeof g_builtins[i].name, "%s", name && name[0] ? name : "builtin");
            pthread_mutex_unlock(&g_lock);
            return true;
        }
    }
    if (g_nbuiltins >= MAX_BUILTIN_REPLACEMENTS) {
        pthread_mutex_unlock(&g_lock);
        free(copy);
        return false;
    }
    BuiltinReplacement *e = &g_builtins[g_nbuiltins++];
    e->stage = stage;
    e->hash = program_hash;
    snprintf(e->name, sizeof e->name, "%s", name && name[0] ? name : "builtin");
    e->glsl = copy;
    pthread_mutex_unlock(&g_lock);
    return true;
}

bool shader_replace_register_rewrite(uint32_t stage_mask, uint64_t program_hash, const char *name,
                                     ShaderRewriteFn fn, void *userdata) {
    if (!fn || !stage_mask) return false;
    pthread_mutex_lock(&g_lock);
    if (g_nrewrites >= MAX_CUSTOM_REWRITES) {
        pthread_mutex_unlock(&g_lock);
        return false;
    }
    CustomRewrite *r = &g_rewrites[g_nrewrites++];
    r->stage_mask = stage_mask;
    r->hash = program_hash;
    snprintf(r->name, sizeof r->name, "%s", name && name[0] ? name : "rewrite");
    r->fn = fn;
    r->userdata = userdata;
    pthread_mutex_unlock(&g_lock);
    return true;
}

uint64_t shader_replace_cache_salt(void) {
    pthread_mutex_lock(&g_lock);
    ensure_env_locked();
    if (g_kill_switch) {
        pthread_mutex_unlock(&g_lock);
        return 0;
    }
    uint64_t h = 0;
    bool soft = soft_shadows_active_locked();
    if (soft) {
        h = 0x534F465453484457ull;  // "SOFTSHDW"
        h = hash_bytes(h, &g_soft_radius, sizeof g_soft_radius);
        h = hash_bytes(h, &g_soft_taps, sizeof g_soft_taps);
        h = hash_bytes(h, &g_soft_cascade_margin, sizeof g_soft_cascade_margin);
    }
    if (g_file_overrides) {
        h ^= 0x46494C454F565244ull;
        h = hash_bytes(h, g_override_dir, strlen(g_override_dir));
    }
    if (g_nbuiltins > 0) h ^= (uint64_t)g_nbuiltins * 0x9E3779B97F4A7C15ull;
    if (g_nrewrites > 0) h ^= (uint64_t)g_nrewrites * 0xBF58476D1CE4E5B9ull;
    pthread_mutex_unlock(&g_lock);
    return h;
}

// ================================================================== file helpers

static char *read_text_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long n = ftell(f);
    if (n <= 0 || n > MAX_OVERRIDE_FILE_BYTES) { fclose(f); return NULL; }
    if (fseek(f, 0, SEEK_SET) != 0) { fclose(f); return NULL; }
    char *buf = malloc((size_t)n + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t got = fread(buf, 1, (size_t)n, f);
    fclose(f);
    if (got != (size_t)n) { free(buf); return NULL; }
    buf[n] = '\0';
    return buf;
}

static void maybe_dump_shader(const char *src, int stage, uint64_t hash, const char *dump_dir) {
    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < g_ndumped; i++) {
        if (g_dumped[i].stage == stage && g_dumped[i].hash == hash) {
            pthread_mutex_unlock(&g_lock);
            return;
        }
    }
    if (g_ndumped < MAX_DUMPED_SHADERS) {
        g_dumped[g_ndumped].stage = stage;
        g_dumped[g_ndumped].hash = hash;
        g_ndumped++;
    }
    pthread_mutex_unlock(&g_lock);

    make_dirs(dump_dir);
    char path[640];
    snprintf(path, sizeof path, "%s/%s_%016llx.glsl", dump_dir, shader_replace_stage_name(stage),
             (unsigned long long)hash);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fwrite(src, 1, strlen(src), f);
    fclose(f);
}

// ================================================================== soft shadows GLSL rewrite

typedef struct {
    char name[64];
    bool is_array;
    bool used;
} ShadowSampler;

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} StrBuf;

static bool sb_reserve(StrBuf *b, size_t extra) {
    if (b->len + extra + 1 <= b->cap) return true;
    size_t ncap = b->cap ? b->cap * 2 : 4096;
    while (ncap < b->len + extra + 1) ncap *= 2;
    char *nd = realloc(b->data, ncap);
    if (!nd) return false;
    b->data = nd;
    b->cap = ncap;
    return true;
}

static bool sb_append_n(StrBuf *b, const char *s, size_t n) {
    if (!sb_reserve(b, n)) return false;
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = '\0';
    return true;
}

static bool sb_append(StrBuf *b, const char *s) {
    return sb_append_n(b, s, strlen(s));
}

static bool is_ident_start(char c) {
    return isalpha((unsigned char)c) || c == '_';
}

static bool is_ident_char(char c) {
    return isalnum((unsigned char)c) || c == '_';
}

static const char *skip_ws(const char *p) {
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    return p;
}

static const char *skip_comment_or_char(const char *p) {
    if (p[0] == '/' && p[1] == '/') {
        p += 2;
        while (*p && *p != '\n') p++;
        return p;
    }
    if (p[0] == '/' && p[1] == '*') {
        p += 2;
        while (*p && !(p[0] == '*' && p[1] == '/')) p++;
        if (*p) p += 2;
        return p;
    }
    return p + 1;
}

static bool match_word(const char *p, const char *start, const char *word, size_t *wlen_out) {
    size_t wl = strlen(word);
    if (p > start && (is_ident_char(p[-1]) || p[-1] == '.')) return false;
    if (strncmp(p, word, wl) != 0) return false;
    if (is_ident_char(p[wl])) return false;
    if (wlen_out) *wlen_out = wl;
    return true;
}

static int find_shadow_samplers(const char *src, ShadowSampler *out, int max_out, size_t *insert_pos_out) {
    int n = 0;
    size_t last_decl_end = 0;
    const char *p = src;
    while (*p) {
        if (p[0] == '/' && (p[1] == '/' || p[1] == '*')) {
            p = skip_comment_or_char(p);
            continue;
        }
        size_t wl = 0;
        if (match_word(p, src, "uniform", &wl)) {
            const char *q = skip_ws(p + wl);
            bool is_arr = false;
            bool is_sh = false;
            if (strncmp(q, "sampler2DArrayShadow", 20) == 0 && !is_ident_char(q[20])) {
                is_sh = true;
                is_arr = true;
                q += 20;
            } else if (strncmp(q, "sampler2DShadow", 15) == 0 && !is_ident_char(q[15])) {
                is_sh = true;
                is_arr = false;
                q += 15;
            }
            if (is_sh) {
                q = skip_ws(q);
                if (is_ident_start(*q)) {
                    const char *id_start = q;
                    while (is_ident_char(*q)) q++;
                    size_t id_len = (size_t)(q - id_start);
                    const char *after = skip_ws(q);
                    if (*after == ';' && id_len < sizeof out[0].name && n < max_out) {
                        bool dup = false;
                        for (int i = 0; i < n; i++) {
                            if (strlen(out[i].name) == id_len && memcmp(out[i].name, id_start, id_len) == 0) {
                                dup = true;
                                break;
                            }
                        }
                        if (!dup) {
                            memcpy(out[n].name, id_start, id_len);
                            out[n].name[id_len] = '\0';
                            out[n].is_array = is_arr;
                            out[n].used = false;
                            n++;
                        }
                        const char *eol = after + 1;
                        while (*eol == ' ' || *eol == '\t' || *eol == '\r') eol++;
                        if (*eol == '\n') eol++;
                        last_decl_end = (size_t)(eol - src);
                    }
                }
            }
            p += wl;
            continue;
        }
        p++;
    }
    if (insert_pos_out) *insert_pos_out = last_decl_end;
    return n;
}

static int lookup_sampler(const ShadowSampler *list, int n, const char *id, size_t id_len) {
    for (int i = 0; i < n; i++) {
        if (strlen(list[i].name) == id_len && memcmp(list[i].name, id, id_len) == 0) return i;
    }
    return -1;
}

static void emit_soft_shadow_helpers(StrBuf *b, bool need_2d, bool need_2da, bool has_shadow_lod,
                                     float radius, int taps, float cascade_margin) {
    char tmp[1024];
    sb_append(b, "\n// [ceus_soft_shadows] rotated Vogel disk PCF with screen-space IGN + cascade-edge feathering\n");
    sb_append(b, "float ceus_ign(vec2 p) {\n");
    sb_append(b, "  return fract(52.9829189f * fract(dot(p, vec2(0.06711056f, 0.00583715f))));\n");
    sb_append(b, "}\n");
    sb_append(b, "vec2 ceus_vogel_disk(int i, int n, float phi) {\n");
    sb_append(b, "  float r = sqrt((float(i) + 0.5f) / float(n));\n");
    sb_append(b, "  float theta = float(i) * 2.39996323f + phi;\n");
    sb_append(b, "  return vec2(cos(theta), sin(theta)) * r;\n");
    sb_append(b, "}\n");

    if (need_2d) {
        snprintf(tmp, sizeof tmp,
                 "float ceus_soft_shadow(sampler2DShadow s, vec3 p) {\n"
                 "  vec2 texel = 1.0f / max(vec2(textureSize(s, 0)), vec2(1.0f));\n"
                 "  float phi = ceus_ign(gl_FragCoord.xy) * 6.2831853f;\n"
                 "  vec2 lo = texel * 0.5f, hi = vec2(1.0f) - lo;\n"
                 "  float acc = 0.0f;\n"
                 "  for (int i = 0; i < %d; i++) {\n"
                 "    vec2 uv = clamp(p.xy + ceus_vogel_disk(i, %d, phi) * texel * %.4ff, lo, hi);\n"
                 "    acc += texture(s, vec3(uv, p.z));\n"
                 "  }\n"
                 "  return acc * %.6ff;\n"
                 "}\n",
                 taps, taps, radius, 1.0f / (float)taps);
        sb_append(b, tmp);

        snprintf(tmp, sizeof tmp,
                 "float ceus_soft_shadow(sampler2DShadow s, vec3 p, float bias) {\n"
                 "  vec2 texel = 1.0f / max(vec2(textureSize(s, 0)), vec2(1.0f));\n"
                 "  float phi = ceus_ign(gl_FragCoord.xy) * 6.2831853f;\n"
                 "  vec2 lo = texel * 0.5f, hi = vec2(1.0f) - lo;\n"
                 "  float acc = 0.0f;\n"
                 "  for (int i = 0; i < %d; i++) {\n"
                 "    vec2 uv = clamp(p.xy + ceus_vogel_disk(i, %d, phi) * texel * %.4ff, lo, hi);\n"
                 "    acc += texture(s, vec3(uv, p.z), bias);\n"
                 "  }\n"
                 "  return acc * %.6ff;\n"
                 "}\n",
                 taps, taps, radius, 1.0f / (float)taps);
        sb_append(b, tmp);

        snprintf(tmp, sizeof tmp,
                 "float ceus_soft_shadow_lod(sampler2DShadow s, vec3 p, float lod) {\n"
                 "  vec2 texel = 1.0f / max(vec2(textureSize(s, 0)), vec2(1.0f));\n"
                 "  float phi = ceus_ign(gl_FragCoord.xy) * 6.2831853f;\n"
                 "  vec2 lo = texel * 0.5f, hi = vec2(1.0f) - lo;\n"
                 "  float acc = 0.0f;\n"
                 "  for (int i = 0; i < %d; i++) {\n"
                 "    vec2 uv = clamp(p.xy + ceus_vogel_disk(i, %d, phi) * texel * %.4ff, lo, hi);\n"
                 "    acc += textureLod(s, vec3(uv, p.z), lod);\n"
                 "  }\n"
                 "  return acc * %.6ff;\n"
                 "}\n",
                 taps, taps, radius, 1.0f / (float)taps);
        sb_append(b, tmp);
    }

    if (need_2da) {
        // Cascade-edge radius feathering: near the outer UV border of a non-final cascade, smoothly widen
        // the PCF footprint so cascade 0's penumbra matches cascade 1's coarser texels without a hard seam.
        snprintf(tmp, sizeof tmp,
                 "float ceus_cascade_radius(ivec3 sz, vec3 uvl, float base_r) {\n"
                 "  float margin = %.4ff;\n"
                 "  if (margin <= 0.0f || sz.z <= 1 || uvl.z >= float(sz.z - 1) - 0.5f) return base_r;\n"
                 "  float edge = min(min(uvl.x, 1.0f - uvl.x), min(uvl.y, 1.0f - uvl.y));\n"
                 "  float blend = smoothstep(0.0f, margin, edge);\n"
                 "  return base_r * mix(2.0f, 1.0f, blend);\n"
                 "}\n",
                 cascade_margin);
        sb_append(b, tmp);

        snprintf(tmp, sizeof tmp,
                 "float ceus_soft_shadow(sampler2DArrayShadow s, vec4 p) {\n"
                 "  ivec3 sz = textureSize(s, 0);\n"
                 "  vec2 texel = 1.0f / max(vec2(sz.xy), vec2(1.0f));\n"
                 "  float r = ceus_cascade_radius(sz, p.xyz, %.4ff);\n"
                 "  float phi = ceus_ign(gl_FragCoord.xy) * 6.2831853f;\n"
                 "  vec2 lo = texel * 0.5f, hi = vec2(1.0f) - lo;\n"
                 "  float acc = 0.0f;\n"
                 "  for (int i = 0; i < %d; i++) {\n"
                 "    vec2 uv = clamp(p.xy + ceus_vogel_disk(i, %d, phi) * texel * r, lo, hi);\n"
                 "    acc += texture(s, vec4(uv, p.z, p.w));\n"
                 "  }\n"
                 "  return acc * %.6ff;\n"
                 "}\n",
                 radius, taps, taps, 1.0f / (float)taps);
        sb_append(b, tmp);

        if (has_shadow_lod) {
            snprintf(tmp, sizeof tmp,
                     "float ceus_soft_shadow(sampler2DArrayShadow s, vec4 p, float bias) {\n"
                     "  ivec3 sz = textureSize(s, 0);\n"
                     "  vec2 texel = 1.0f / max(vec2(sz.xy), vec2(1.0f));\n"
                     "  float r = ceus_cascade_radius(sz, p.xyz, %.4ff);\n"
                     "  float phi = ceus_ign(gl_FragCoord.xy) * 6.2831853f;\n"
                     "  vec2 lo = texel * 0.5f, hi = vec2(1.0f) - lo;\n"
                     "  float acc = 0.0f;\n"
                     "  for (int i = 0; i < %d; i++) {\n"
                     "    vec2 uv = clamp(p.xy + ceus_vogel_disk(i, %d, phi) * texel * r, lo, hi);\n"
                     "    acc += texture(s, vec4(uv, p.z, p.w), bias);\n"
                     "  }\n"
                     "  return acc * %.6ff;\n"
                     "}\n",
                     radius, taps, taps, 1.0f / (float)taps);
            sb_append(b, tmp);

            snprintf(tmp, sizeof tmp,
                     "float ceus_soft_shadow_lod(sampler2DArrayShadow s, vec4 p, float lod) {\n"
                     "  ivec3 sz = textureSize(s, 0);\n"
                     "  vec2 texel = 1.0f / max(vec2(sz.xy), vec2(1.0f));\n"
                     "  float r = ceus_cascade_radius(sz, p.xyz, %.4ff);\n"
                     "  float phi = ceus_ign(gl_FragCoord.xy) * 6.2831853f;\n"
                     "  vec2 lo = texel * 0.5f, hi = vec2(1.0f) - lo;\n"
                     "  float acc = 0.0f;\n"
                     "  for (int i = 0; i < %d; i++) {\n"
                     "    vec2 uv = clamp(p.xy + ceus_vogel_disk(i, %d, phi) * texel * r, lo, hi);\n"
                     "    acc += textureLod(s, vec4(uv, p.z, p.w), lod);\n"
                     "  }\n"
                     "  return acc * %.6ff;\n"
                     "}\n",
                     radius, taps, taps, 1.0f / (float)taps);
            sb_append(b, tmp);
        } else {
            snprintf(tmp, sizeof tmp,
                     "float ceus_soft_shadow_lod(sampler2DArrayShadow s, vec4 p, float lod) {\n"
                     "  return ceus_soft_shadow(s, p);\n"
                     "}\n");
            sb_append(b, tmp);
        }
    }
    sb_append(b, "\n");
}

char *shader_replace_rewrite_soft_shadows(const char *src, int stage, float radius_texels, int taps,
                                          float cascade_blend_margin) {
    if (!src || stage != STAGE_FRAGMENT) return NULL;
    if (!strstr(src, "sampler2DShadow") && !strstr(src, "sampler2DArrayShadow")) return NULL;

    ShadowSampler samplers[32];
    size_t insert_pos = 0;
    int nsamplers = find_shadow_samplers(src, samplers, 32, &insert_pos);
    if (nsamplers <= 0 || insert_pos == 0) return NULL;

    if (!isfinite(radius_texels) || radius_texels < 0.5f) radius_texels = 0.5f;
    if (radius_texels > 4.0f) radius_texels = 4.0f;
    if (taps < 4) taps = 4;
    if (taps > 16) taps = 16;
    if (!isfinite(cascade_blend_margin) || cascade_blend_margin < 0.0f) cascade_blend_margin = 0.0f;
    if (cascade_blend_margin > 0.25f) cascade_blend_margin = 0.25f;

    // Pass 1: rewrite body after insert_pos and track which sampler kinds are actually sampled.
    StrBuf body = {0};
    int nrewrites = 0;
    const char *p = src + insert_pos;
    const char *chunk = p;
    while (*p) {
        if (p[0] == '/' && (p[1] == '/' || p[1] == '*')) {
            p = skip_comment_or_char(p);
            continue;
        }
        bool is_lod = false;
        size_t wl = 0;
        if (match_word(p, src, "textureLod", &wl)) {
            is_lod = true;
        } else if (match_word(p, src, "texture", &wl)) {
            is_lod = false;
        } else {
            p++;
            continue;
        }
        const char *q = skip_ws(p + wl);
        if (*q != '(') { p += wl; continue; }
        const char *arg = skip_ws(q + 1);
        if (!is_ident_start(*arg)) { p += wl; continue; }
        const char *arg_end = arg;
        while (is_ident_char(*arg_end)) arg_end++;
        const char *comma = skip_ws(arg_end);
        if (*comma != ',') { p += wl; continue; }

        int idx = lookup_sampler(samplers, nsamplers, arg, (size_t)(arg_end - arg));
        if (idx < 0) { p += wl; continue; }

        samplers[idx].used = true;
        nrewrites++;
        if (!sb_append_n(&body, chunk, (size_t)(p - chunk)) ||
            !sb_append(&body, is_lod ? "ceus_soft_shadow_lod" : "ceus_soft_shadow")) {
            free(body.data);
            return NULL;
        }
        p += wl;
        chunk = p;
    }

    if (nrewrites == 0) {
        free(body.data);
        return NULL;
    }
    if (!sb_append(&body, chunk)) {
        free(body.data);
        return NULL;
    }

    bool need_2d = false, need_2da = false;
    for (int i = 0; i < nsamplers; i++) {
        if (!samplers[i].used) continue;
        if (samplers[i].is_array) need_2da = true;
        else need_2d = true;
    }
    bool has_shadow_lod = strstr(src, "GL_EXT_texture_shadow_lod") != NULL;

    StrBuf out = {0};
    if (!sb_reserve(&out, insert_pos + body.len + 2048) ||
        !sb_append_n(&out, src, insert_pos)) {
        free(body.data);
        free(out.data);
        return NULL;
    }
    emit_soft_shadow_helpers(&out, need_2d, need_2da, has_shadow_lod, radius_texels, taps, cascade_blend_margin);
    if (!sb_append_n(&out, body.data, body.len)) {
        free(body.data);
        free(out.data);
        return NULL;
    }
    free(body.data);
    return out.data;
}

// ================================================================== main apply pipeline

bool shader_replace_apply(const char *src, int stage, uint64_t program_hash, ShaderReplaceResult *out) {
    if (!src || !out) return false;
    memset(out, 0, sizeof *out);

    pthread_mutex_lock(&g_lock);
    ensure_env_locked();

    // Fast path: hard kill switch or nothing active at all.
    bool kill = g_kill_switch;
    bool dump = g_dump_enabled;
    bool file_on = !kill && g_file_overrides;
    bool soft_on = soft_shadows_active_locked();
    int nbuiltins = kill ? 0 : g_nbuiltins;
    int nrewrites = kill ? 0 : g_nrewrites;

    if (!dump && !file_on && !soft_on && nbuiltins == 0 && nrewrites == 0) {
        pthread_mutex_unlock(&g_lock);
        return false;
    }

    char dump_dir[512] = "";
    char ovr_dir[512] = "";
    if (dump) snprintf(dump_dir, sizeof dump_dir, "%s", g_dump_dir);
    if (file_on) snprintf(ovr_dir, sizeof ovr_dir, "%s", g_override_dir);
    float s_rad = g_soft_radius;
    int s_taps = g_soft_taps;
    float s_margin = g_soft_cascade_margin;
    pthread_mutex_unlock(&g_lock);

    uint64_t hash = program_hash ? program_hash : shader_replace_hash_source(src, stage);

    // Optional dev dump (captures the original translated GLSL before any replacement/rewrite).
    if (dump) maybe_dump_shader(src, stage, hash, dump_dir);
    if (kill) return false;

    // 1. User file override: <dir>/<stage>_<hash>.glsl
    if (file_on) {
        char path[640];
        snprintf(path, sizeof path, "%s/%s_%016llx.glsl", ovr_dir, shader_replace_stage_name(stage),
                 (unsigned long long)hash);
        char *text = read_text_file(path);
        if (text) {
            out->glsl = text;
            out->kind = SHADER_REPLACE_FILE;
            snprintf(out->label, sizeof out->label, "file:%s_%016llx.glsl", shader_replace_stage_name(stage),
                     (unsigned long long)hash);
            out->cache_tag = hash_bytes(0x46494C4552455031ull ^ hash, out->label, strlen(out->label));
            if (!out->cache_tag) out->cache_tag = 1;
            return true;
        }
    }

    // 2. Built-in exact-hash GLSL replacement
    if (nbuiltins > 0) {
        char *copy = NULL;
        char label[128] = "";
        pthread_mutex_lock(&g_lock);
        for (int i = 0; i < g_nbuiltins; i++) {
            if (g_builtins[i].stage == stage && g_builtins[i].hash == hash) {
                copy = strdup(g_builtins[i].glsl);
                snprintf(label, sizeof label, "builtin:%s", g_builtins[i].name);
                break;
            }
        }
        pthread_mutex_unlock(&g_lock);
        if (copy) {
            out->glsl = copy;
            out->kind = SHADER_REPLACE_BUILTIN;
            snprintf(out->label, sizeof out->label, "%s", label);
            out->cache_tag = hash_bytes(0x42494E5245503132ull ^ hash, out->label, strlen(out->label));
            if (!out->cache_tag) out->cache_tag = 2;
            return true;
        }
    }

    // 3. Structured GLSL post-translation rewrites (custom registered passes + built-in soft shadows)
    char *cur = NULL;
    char label[128] = "";
    uint64_t tag = 0;

    if (nrewrites > 0) {
        CustomRewrite local[MAX_CUSTOM_REWRITES];
        int nlocal = 0;
        uint32_t sbit = (stage >= 0 && stage < 32) ? (1u << stage) : 0u;
        pthread_mutex_lock(&g_lock);
        for (int i = 0; i < g_nrewrites && nlocal < MAX_CUSTOM_REWRITES; i++) {
            if ((g_rewrites[i].stage_mask & sbit) && (g_rewrites[i].hash == 0 || g_rewrites[i].hash == hash))
                local[nlocal++] = g_rewrites[i];
        }
        pthread_mutex_unlock(&g_lock);
        for (int i = 0; i < nlocal; i++) {
            char *next = local[i].fn(cur ? cur : src, stage, hash, local[i].userdata);
            if (next) {
                free(cur);
                cur = next;
                snprintf(label, sizeof label, "rewrite:%s", local[i].name);
                tag = hash_bytes(tag ? tag : 0x5245575249544531ull, local[i].name, strlen(local[i].name));
            }
        }
    }

    if (soft_on && stage == STAGE_FRAGMENT) {
        char *next = shader_replace_rewrite_soft_shadows(cur ? cur : src, stage, s_rad, s_taps, s_margin);
        if (next) {
            free(cur);
            cur = next;
            if (!label[0]) snprintf(label, sizeof label, "%s", "rewrite:soft_shadows");
            else strncat(label, "+soft_shadows", sizeof label - strlen(label) - 1);
            tag = tag ? (tag ^ 0x534F465453484457ull) : 0x534F465453484457ull;
            tag = hash_bytes(tag, &s_rad, sizeof s_rad);
            tag = hash_bytes(tag, &s_taps, sizeof s_taps);
            tag = hash_bytes(tag, &s_margin, sizeof s_margin);
        }
    }

    if (cur) {
        out->glsl = cur;
        out->kind = SHADER_REPLACE_REWRITE;
        snprintf(out->label, sizeof out->label, "%s", label);
        out->cache_tag = tag ? tag : 3;
        return true;
    }

    return false;
}

// ================================================================== hook bridge to shaders.c

static bool shaders_c_hook(const char *src, int stage, uint64_t program_hash,
                           char **out_glsl, uint64_t *out_tag, char *out_label, size_t label_cap) {
    ShaderReplaceResult r;
    if (!shader_replace_apply(src, stage, program_hash, &r)) return false;
    *out_glsl = r.glsl;
    if (out_tag) *out_tag = r.cache_tag;
    if (out_label && label_cap) snprintf(out_label, label_cap, "%s", r.label);
    return true;
}

void shader_replace_init(void) {
    vk_shaders_set_replace_hook(shaders_c_hook);
}

__attribute__((constructor))
static void shader_replace_auto_init(void) {
    shader_replace_init();
}
