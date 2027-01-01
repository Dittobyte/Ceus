// Unit & integration tests for runtime/nvn/vulkan/shader_replace.c and shaders.c.
// Verifies:
//  - zero-overhead untouched path when disabled
//  - built-in hash replacement (hit, miss, stage isolation)
//  - file-based override (CEUS_SHADER_REPLACE=1 + CEUS_SHADER_REPLACE_DIR)
//  - safe fallback to original shader on replacement compile error
//  - CEUS_SHADER_REPLACE=0 kill switch
//  - CEUS_SHADER_DUMP=<dir> original GLSL dump
//  - SPIR-V cache key differentiation between original and replaced shaders
//  - soft-shadow Vogel disk PCF + cascade-edge feathering rewrite on 2D and 2DArray shadow shaders
//  - shaderc compilation, SPIR-V reflection parity, and optional SPIRV-Tools validation
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#define set_env(k, v) _putenv_s((k), (v) ? (v) : "")
#else
#include <unistd.h>
#define set_env(k, v) ((v) ? setenv((k), (v), 1) : unsetenv(k))
#endif

#ifdef WITH_SPIRV_VAL
#include <spirv-tools/libspirv.h>
#endif

#include "../runtime/nvn/vulkan/shader_replace.h"
#include "../runtime/nvn/vulkan/shaders.h"

// ---- minimal stubs required by shaders.c
VkG g_vk;
VkCompat g_vkc = {.api = VK_API_VERSION_1_3};
void rt_fatal_msg(const char *fmt, ...) { (void)fmt; }
void rt_fatal_trace(void) { abort(); }
void vk_device_fault_report(void) {}
const char *remaster_light_source(const char *name) { (void)name; return NULL; }
const char smaa_hlsl_src[] = "";

static int g_failures;
static void check(bool cond, const char *msg) {
    if (!cond) {
        fprintf(stderr, "FAIL: %s\n", msg);
        g_failures++;
    }
}

#ifdef WITH_SPIRV_VAL
static bool validate_spirv(const uint32_t *spv, size_t nwords, const char *label) {
    spv_context ctx = spvContextCreate(SPV_ENV_VULKAN_1_3);
    spv_diagnostic diag = NULL;
    spv_result_t res = spvValidateBinary(ctx, spv, nwords, &diag);
    if (res != SPV_SUCCESS) {
        fprintf(stderr, "FAIL: spirv-val (%s): %s\n", label, diag ? diag->error : "unknown");
        g_failures++;
    }
    if (diag) spvDiagnosticDestroy(diag);
    spvContextDestroy(ctx);
    return res == SPV_SUCCESS;
}
#else
static bool validate_spirv(const uint32_t *spv, size_t nwords, const char *label) {
    (void)label;
    return spv && nwords >= 5 && spv[0] == 0x07230203u;
}
#endif

static void clear_env_all(void) {
    set_env("CEUS_SHADER_REPLACE", NULL);
    set_env("CEUS_SHADER_REPLACE_DIR", NULL);
    set_env("CEUS_SHADER_DUMP", NULL);
    set_env("CEUS_SOFT_SHADOWS", NULL);
    set_env("CEUS_SOFT_SHADOWS_RADIUS", NULL);
    set_env("CEUS_SOFT_SHADOWS_TAPS", NULL);
    set_env("CEUS_SOFT_SHADOWS_CASCADE_BLEND", NULL);
    shader_replace_reset();
    shader_replace_reload_env();
}

// Representative GLSL 460 translated fragment shader with 2-cascade sampler2DArrayShadow + regular sampler2D.
static const char *SAMPLE_FS_CASCADE_460 =
    "#version 460\n"
    "#extension GL_EXT_texture_shadow_lod : require\n"
    "layout(std140, set = 1, binding = 18) uniform RScale { vec4 rscale[65]; };\n"
    "vec2 uvs(vec2 uv, vec4 s) { return (s.z == 1.0f && s.w == 1.0f) ? uv : min(uv, 1.0f) * s.zw; }\n"
    "layout(set = 1, binding = 32) uniform sampler2D t0;\n"
    "layout(set = 1, binding = 33) uniform sampler2DArrayShadow t1;\n"
    "layout(location = 0) in vec4 v0;\n"
    "layout(location = 0) out vec4 c0;\n"
    "void main() {\n"
    "  // texture(t1, vec4(0.0)) inside a comment must stay untouched\n"
    "  vec4 albedo = texture(t0, uvs(v0.xy, rscale[1]));\n"
    "  float s0 = texture(t1, vec4(uvs(v0.xy, rscale[2]), 0.0f, v0.z));\n"
    "  float s1 = textureLod(t1, vec4(uvs(v0.xy, rscale[2]), 1.0f, v0.z), 0.0f);\n"
    "  float s2 = texture(t1, vec4(uvs(v0.xy, rscale[2]), 0.0f, v0.z), 0.25f);\n"
    "  c0 = vec4(albedo.rgb * (0.33f * (s0 + s1 + s2)), 1.0f);\n"
    "}\n";

// Representative GLSL 460 4-cascade receiver fragment shader (4 light-view-proj matrices, 3 split thresholds,
// dynamic cascade index clamped to [0, level - 1], sampling a 4-layer sampler2DArrayShadow).
static const char *SAMPLE_FS_FOUR_CASCADE_460 =
    "#version 460\n"
    "#extension GL_EXT_texture_shadow_lod : require\n"
    "layout(std140, set = 1, binding = 16) uniform SunShadow { vec4 splits; float fade_dist; float level; };\n"
    "layout(std140, set = 1, binding = 17) uniform CascadeMats { mat4 light_vp[4]; };\n"
    "layout(set = 1, binding = 32) uniform sampler2DArrayShadow shadow_arr;\n"
    "layout(location = 0) in vec4 v_world;\n"
    "layout(location = 1) in float v_cam_dist;\n"
    "layout(location = 0) out vec4 c0;\n"
    "void main() {\n"
    "  float t = v_cam_dist / max(fade_dist, 1.0f);\n"
    "  int idx = int(t > splits.x) + int(t > splits.y) + int(t > splits.z);\n"
    "  idx = min(idx, max(int(level) - 1, 0));\n"
    "  vec4 lp = light_vp[idx] * v_world;\n"
    "  vec3 ndc = lp.xyz / max(lp.w, 1e-5f);\n"
    "  vec2 uv = ndc.xy * 0.5f + 0.5f;\n"
    "  float lit = texture(shadow_arr, vec4(uv, float(idx), ndc.z));\n"
    "  c0 = vec4(vec3(lit), 1.0f);\n"
    "}\n";

// Representative Vulkan GLSL 450 fragment shader (no GL_EXT_texture_shadow_lod) with sampler2DShadow.
static const char *SAMPLE_FS_2D_450 =
    "#version 450\n"
    "layout(set = 1, binding = 32) uniform sampler2D colorTex;\n"
    "layout(set = 1, binding = 33) uniform sampler2DShadow shadowMap;\n"
    "layout(location = 0) in vec4 v_uv;\n"
    "layout(location = 0) out vec4 o_col;\n"
    "void main() {\n"
    "  vec4 c = texture(colorTex, v_uv.xy);\n"
    "  float sh = texture(shadowMap, vec3(v_uv.xy, v_uv.z));\n"
    "  float sh_lod = textureLod(shadowMap, vec3(v_uv.xy, v_uv.z), 0.0);\n"
    "  o_col = vec4(c.rgb * 0.5 * (sh + sh_lod), 1.0);\n"
    "}\n";

// Representative Vulkan GLSL 450 fragment shader (no GL_EXT_texture_shadow_lod) with sampler2DArrayShadow.
static const char *SAMPLE_FS_2DA_450 =
    "#version 450\n"
    "layout(set = 1, binding = 32) uniform sampler2DArrayShadow cascades;\n"
    "layout(location = 0) in vec4 v_uv;\n"
    "layout(location = 0) out vec4 o_col;\n"
    "void main() {\n"
    "  float sh = texture(cascades, vec4(v_uv.xy, 0.0, v_uv.z));\n"
    "  o_col = vec4(vec3(sh), 1.0);\n"
    "}\n";

// Non-shadow fragment shader.
static const char *SAMPLE_FS_NOSHADOW =
    "#version 450\n"
    "layout(set = 1, binding = 32) uniform sampler2D t0;\n"
    "layout(location = 0) in vec4 v0;\n"
    "layout(location = 0) out vec4 c0;\n"
    "void main() {\n"
    "  c0 = texture(t0, v0.xy);\n"
    "}\n";

// Alternate valid replacement shader for hash-replacement tests.
static const char *REPLACEMENT_FS_VALID =
    "#version 450\n"
    "layout(set = 1, binding = 32) uniform sampler2D t0;\n"
    "layout(location = 0) in vec4 v0;\n"
    "layout(location = 0) out vec4 c0;\n"
    "void main() {\n"
    "  c0 = vec4(1.0, 0.5, 0.25, 1.0) * texture(t0, v0.xy);\n"
    "}\n";

// Intentionally broken GLSL for compile-error fallback tests.
static const char *REPLACEMENT_FS_BROKEN =
    "#version 450\n"
    "void main() { this_is_not_valid_glsl(@@@); }\n";

static char *custom_pass_noop_tag(const char *src, int stage, uint64_t hash, void *ud) {
    (void)stage; (void)hash; (void)ud;
    size_t n = strlen(src);
    const char *suffix = "\n// custom_pass_applied\n";
    char *out = malloc(n + strlen(suffix) + 1);
    if (!out) return NULL;
    memcpy(out, src, n);
    strcpy(out + n, suffix);
    return out;
}

static bool same_bindings(const uint32_t *a, size_t na, const uint32_t *b, size_t nb) {
    VkBindingInfo ba[32], bb[32];
    int ca = vk_reflect(a, na, ba, 32);
    int cb = vk_reflect(b, nb, bb, 32);
    if (ca != cb) return false;
    for (int i = 0; i < ca; i++) {
        bool found = false;
        for (int j = 0; j < cb; j++) {
            if (ba[i].set == bb[j].set && ba[i].binding == bb[j].binding && ba[i].type == bb[j].type) {
                found = true;
                break;
            }
        }
        if (!found) return false;
    }
    return true;
}

int main(void) {
    set_env("CEUS_VK_NO_SPIRV_CACHE", "1");
    vk_shaders_init();
    shader_replace_init();

    // 1. Disabled by default: zero overhead, untouched
    clear_env_all();
    {
        ShaderReplaceResult r;
        check(!shader_replace_apply(SAMPLE_FS_CASCADE_460, STAGE_FRAGMENT, 0x1111ull, &r),
              "disabled: shader_replace_apply returns false");
        check(r.glsl == NULL, "disabled: out.glsl is NULL");
        check(shader_replace_cache_salt() == 0, "disabled: cache salt is 0");
        check(!shader_replace_soft_shadows_enabled(), "disabled: soft shadows off by default");
    }

    // 2. Built-in exact-hash replacement (hit, miss, stage isolation)
    clear_env_all();
    {
        const uint64_t H = 0x123456789abcdef0ull;
        check(shader_replace_register(STAGE_FRAGMENT, H, "test_override", REPLACEMENT_FS_VALID),
              "builtin register succeeds");

        ShaderReplaceResult r;
        check(shader_replace_apply(SAMPLE_FS_NOSHADOW, STAGE_FRAGMENT, H, &r), "builtin hit on exact (stage, hash)");
        check(r.kind == SHADER_REPLACE_BUILTIN, "builtin kind is SHADER_REPLACE_BUILTIN");
        check(r.glsl && strcmp(r.glsl, REPLACEMENT_FS_VALID) == 0, "builtin returns replacement GLSL");
        check(r.cache_tag != 0, "builtin sets non-zero cache_tag");
        free(r.glsl);

        check(!shader_replace_apply(SAMPLE_FS_NOSHADOW, STAGE_FRAGMENT, H + 1, &r), "builtin miss on different hash");
        check(!shader_replace_apply(SAMPLE_FS_NOSHADOW, STAGE_VERTEX, H, &r), "builtin miss on different stage");

        size_t n_orig = 0, n_rep = 0;
        uint32_t *spv_orig = vk_glsl_to_spirv_hash(SAMPLE_FS_NOSHADOW, STAGE_FRAGMENT, "fs", H + 1, &n_orig);
        uint32_t *spv_rep = vk_glsl_to_spirv_hash(SAMPLE_FS_NOSHADOW, STAGE_FRAGMENT, "fs", H, &n_rep);
        check(spv_orig != NULL && spv_rep != NULL, "both original and builtin replacement compile to SPIR-V");
        check(validate_spirv(spv_orig, n_orig, "orig"), "orig SPIR-V validates");
        check(validate_spirv(spv_rep, n_rep, "builtin_rep"), "builtin replacement SPIR-V validates");
        check(n_orig != n_rep || memcmp(spv_orig, spv_rep, n_orig * 4) != 0,
              "replacement SPIR-V differs from original");
        free(spv_orig);
        free(spv_rep);
    }

    // 3. Compile-error safe fallback to original
    clear_env_all();
    {
        const uint64_t H = 0xdeadbeefcafebabeull;
        check(shader_replace_register(STAGE_FRAGMENT, H, "broken_test", REPLACEMENT_FS_BROKEN),
              "register broken shader succeeds");
        size_t n_fb = 0, n_ref = 0;
        uint32_t *spv_fb = vk_glsl_to_spirv_hash(SAMPLE_FS_NOSHADOW, STAGE_FRAGMENT, "fs", H, &n_fb);
        uint32_t *spv_ref = vk_glsl_to_spirv_hash(SAMPLE_FS_NOSHADOW, STAGE_FRAGMENT, "fs", H + 1, &n_ref);
        check(spv_fb != NULL && spv_ref != NULL, "broken replacement safely falls back to original SPIR-V");
        check(n_fb == n_ref && memcmp(spv_fb, spv_ref, n_ref * 4) == 0,
              "fallback SPIR-V is byte-identical to original");
        free(spv_fb);
        free(spv_ref);
    }

    // 4. File-based override + CEUS_SHADER_DUMP
    clear_env_all();
    {
        const char *tmp_dir = "build/test_shader_replace_tmp";
        const char *dump_dir = "build/test_shader_replace_dump";
#ifdef _WIN32
        _mkdir("build");
        _mkdir(tmp_dir);
#else
        mkdir("build", 0755);
        mkdir(tmp_dir, 0755);
#endif
        const uint64_t H = 0x00fedcba98765432ull;
        char ovr_path[256];
        snprintf(ovr_path, sizeof ovr_path, "%s/fs_%016llx.glsl", tmp_dir, (unsigned long long)H);
        FILE *f = fopen(ovr_path, "wb");
        check(f != NULL, "created temp override file");
        if (f) {
            fwrite(REPLACEMENT_FS_VALID, 1, strlen(REPLACEMENT_FS_VALID), f);
            fclose(f);
        }

        set_env("CEUS_SHADER_REPLACE", "1");
        set_env("CEUS_SHADER_REPLACE_DIR", tmp_dir);
        set_env("CEUS_SHADER_DUMP", dump_dir);
        shader_replace_reload_env();

        ShaderReplaceResult r;
        check(shader_replace_apply(SAMPLE_FS_NOSHADOW, STAGE_FRAGMENT, H, &r), "file override hit");
        check(r.kind == SHADER_REPLACE_FILE, "file override kind is SHADER_REPLACE_FILE");
        check(r.glsl && strcmp(r.glsl, REPLACEMENT_FS_VALID) == 0, "file override contents match");
        free(r.glsl);

        // Verify dump file was written with original GLSL
        char dump_path[256];
        snprintf(dump_path, sizeof dump_path, "%s/fs_%016llx.glsl", dump_dir, (unsigned long long)H);
        FILE *df = fopen(dump_path, "rb");
        check(df != NULL, "CEUS_SHADER_DUMP created dump file");
        if (df) {
            char buf[4096] = {0};
            size_t got = fread(buf, 1, sizeof buf - 1, df);
            fclose(df);
            check(got == strlen(SAMPLE_FS_NOSHADOW) && strcmp(buf, SAMPLE_FS_NOSHADOW) == 0,
                  "dumped GLSL matches original source");
        }
        remove(ovr_path);
        remove(dump_path);
    }

    // 5. Kill switch CEUS_SHADER_REPLACE=0 overrides everything
    clear_env_all();
    {
        const uint64_t H = 0x5555666677778888ull;
        shader_replace_register(STAGE_FRAGMENT, H, "blocked_by_kill", REPLACEMENT_FS_VALID);
        shader_replace_register_rewrite(1u << STAGE_FRAGMENT, 0, "custom", custom_pass_noop_tag, NULL);
        shader_replace_set_soft_shadows(true);
        set_env("CEUS_SOFT_SHADOWS", "1");
        set_env("CEUS_SHADER_REPLACE", "0");
        shader_replace_reload_env();

        ShaderReplaceResult r;
        check(!shader_replace_soft_shadows_enabled(), "kill switch forces soft shadows off");
        check(!shader_replace_apply(SAMPLE_FS_CASCADE_460, STAGE_FRAGMENT, H, &r),
              "kill switch blocks builtin, rewrite, and soft shadows");
        check(shader_replace_cache_salt() == 0, "kill switch yields 0 cache salt");
    }

    // 6. Cache key differentiation
    clear_env_all();
    {
        uint64_t h0 = vk_glsl_cache_hash(SAMPLE_FS_NOSHADOW, STAGE_FRAGMENT, 0);
        uint64_t h1 = vk_glsl_cache_hash(SAMPLE_FS_NOSHADOW, STAGE_FRAGMENT, 0x534F465453484457ull);
        check(h0 != h1, "cache key differentiates replaced vs original even on identical source");

        uint64_t salt_off = shader_replace_cache_salt();
        shader_replace_set_soft_shadows(true);
        uint64_t salt_on = shader_replace_cache_salt();
        check(salt_off != salt_on, "cache salt changes when soft shadows toggled");
    }

    // 7. Soft-shadow GLSL rewrite (460 cascade array, 450 2D, 450 2DArray, non-shadow, vertex, CEUS_SOFT_SHADOWS=0)
    clear_env_all();
    {
        set_env("CEUS_SOFT_SHADOWS", "1");
        shader_replace_reload_env();
        check(shader_replace_soft_shadows_enabled(), "CEUS_SOFT_SHADOWS=1 enables soft shadows");

        // 7a. GLSL 460 2-cascade sampler2DArrayShadow
        ShaderReplaceResult r;
        check(shader_replace_apply(SAMPLE_FS_CASCADE_460, STAGE_FRAGMENT, 0x101ull, &r),
              "soft shadows rewrites GLSL 460 cascade shader");
        check(r.kind == SHADER_REPLACE_REWRITE, "soft shadows kind is SHADER_REPLACE_REWRITE");
        check(r.glsl && strstr(r.glsl, "ceus_ign") != NULL, "rewrite injects ceus_ign");
        check(r.glsl && strstr(r.glsl, "ceus_vogel_disk") != NULL, "rewrite injects ceus_vogel_disk");
        check(r.glsl && strstr(r.glsl, "ceus_cascade_radius") != NULL, "rewrite injects cascade-edge feathering");
        check(r.glsl && strstr(r.glsl, "ceus_soft_shadow(t1,") != NULL, "rewrite replaces texture(t1, ...)");
        check(r.glsl && strstr(r.glsl, "ceus_soft_shadow_lod(t1,") != NULL, "rewrite replaces textureLod(t1, ...)");
        check(r.glsl && strstr(r.glsl, "texture(t0,") != NULL, "rewrite preserves non-shadow texture(t0, ...)");
        check(r.glsl && strstr(r.glsl, "// texture(t1, vec4(0.0))") != NULL, "rewrite preserves comment");
        free(r.glsl);

        // Compile original vs rewritten and verify SPIR-V validity + identical descriptor bindings
        size_t n_soft = 0, n_orig = 0;
        uint32_t *spv_soft = vk_glsl_to_spirv_hash(SAMPLE_FS_CASCADE_460, STAGE_FRAGMENT, "fs", 0x101ull, &n_soft);
        set_env("CEUS_SOFT_SHADOWS", "0");
        shader_replace_reload_env();
        uint32_t *spv_orig = vk_glsl_to_spirv_hash(SAMPLE_FS_CASCADE_460, STAGE_FRAGMENT, "fs", 0x101ull, &n_orig);
        check(spv_soft != NULL && spv_orig != NULL, "GLSL 460 cascade soft-shadow and original both compile");
        check(validate_spirv(spv_soft, n_soft, "cascade_460_soft"), "GLSL 460 cascade soft-shadow SPIR-V validates");
        check(validate_spirv(spv_orig, n_orig, "cascade_460_orig"), "GLSL 460 cascade orig SPIR-V validates");
        check(same_bindings(spv_soft, n_soft, spv_orig, n_orig), "GLSL 460 cascade bindings unchanged");
        check(n_soft != n_orig || memcmp(spv_soft, spv_orig, n_orig * 4) != 0, "soft-shadow SPIR-V differs from orig");
        free(spv_soft);
        free(spv_orig);

        // 7b. GLSL 450 sampler2DShadow (no GL_EXT_texture_shadow_lod)
        set_env("CEUS_SOFT_SHADOWS", "1");
        shader_replace_reload_env();
        uint32_t *spv_2d = vk_glsl_to_spirv_hash(SAMPLE_FS_2D_450, STAGE_FRAGMENT, "fs", 0x102ull, &n_soft);
        check(spv_2d != NULL, "GLSL 450 sampler2DShadow soft-shadow compiles");
        check(validate_spirv(spv_2d, n_soft, "shadow_2d_450_soft"), "GLSL 450 sampler2DShadow SPIR-V validates");
        free(spv_2d);

        // 7c. GLSL 450 sampler2DArrayShadow (no GL_EXT_texture_shadow_lod)
        uint32_t *spv_2da = vk_glsl_to_spirv_hash(SAMPLE_FS_2DA_450, STAGE_FRAGMENT, "fs", 0x103ull, &n_soft);
        check(spv_2da != NULL, "GLSL 450 sampler2DArrayShadow soft-shadow compiles");
        check(validate_spirv(spv_2da, n_soft, "shadow_2da_450_soft"), "GLSL 450 sampler2DArrayShadow SPIR-V validates");
        free(spv_2da);

        // 7d. Non-shadow shader untouched
        check(!shader_replace_apply(SAMPLE_FS_NOSHADOW, STAGE_FRAGMENT, 0x104ull, &r),
              "non-shadow fragment shader is untouched");

        // 7e. Vertex shader untouched
        check(!shader_replace_apply(SAMPLE_FS_2D_450, STAGE_VERTEX, 0x105ull, &r),
              "vertex stage is untouched by soft shadow rewrite");

        // 7f. CEUS_SOFT_SHADOWS=0 overrides runtime flag
        shader_replace_set_soft_shadows(true);
        set_env("CEUS_SOFT_SHADOWS", "0");
        shader_replace_reload_env();
        check(!shader_replace_soft_shadows_enabled(), "CEUS_SOFT_SHADOWS=0 overrides runtime flag");
        check(!shader_replace_apply(SAMPLE_FS_CASCADE_460, STAGE_FRAGMENT, 0x106ull, &r),
              "CEUS_SOFT_SHADOWS=0 leaves shadow shader untouched");

        // 7g. 4-cascade receiver fragment shader: compiles & validates both untouched and with soft-shadow feathering
        set_env("CEUS_SOFT_SHADOWS", "1");
        shader_replace_reload_env();
        size_t n_4c_soft = 0, n_4c_orig = 0;
        uint32_t *spv_4c_soft = vk_glsl_to_spirv_hash(SAMPLE_FS_FOUR_CASCADE_460, STAGE_FRAGMENT, "fs", 0x107ull, &n_4c_soft);
        set_env("CEUS_SOFT_SHADOWS", "0");
        shader_replace_reload_env();
        uint32_t *spv_4c_orig = vk_glsl_to_spirv_hash(SAMPLE_FS_FOUR_CASCADE_460, STAGE_FRAGMENT, "fs", 0x107ull, &n_4c_orig);
        check(spv_4c_soft != NULL && spv_4c_orig != NULL, "4-cascade receiver soft-shadow and original both compile");
        check(validate_spirv(spv_4c_soft, n_4c_soft, "four_cascade_460_soft"), "4-cascade soft-shadow SPIR-V validates");
        check(validate_spirv(spv_4c_orig, n_4c_orig, "four_cascade_460_orig"), "4-cascade orig SPIR-V validates");
        check(same_bindings(spv_4c_soft, n_4c_soft, spv_4c_orig, n_4c_orig), "4-cascade bindings unchanged");
        free(spv_4c_soft);
        free(spv_4c_orig);
    }

    if (g_failures == 0) {
        printf("test_shader_replace: ALL PASSED\n");
        return 0;
    }
    fprintf(stderr, "test_shader_replace: %d FAILURE(S)\n", g_failures);
    return 1;
}
