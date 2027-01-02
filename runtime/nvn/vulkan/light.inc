// Painted light (Settings > Graphics, remaster_light): cool shade, golden low sun and layers of air over the distance,
// plus optional volumetric sun shafts through tree crowns (sun_shafts / CEUS_SUN_SHAFTS).
// Two full-screen passes of our own, none of the game's shaders changed:
//  1. when the game's lighting pass has ended (begin_pass): how much sun each pixel got = the lit image / the albedo
//     (the game's shadow mask has no ground and no grass: those take their shadows inside their own lighting). With the
//     distance, the "character" flag and the sun-shaft emitter mask (alpha) into an image of ours, before water,
//     effects and transparents draw over it.
//  2. when the game has put its picture together (its tone map, LIGHT_LOOK_FS), before the HUD: the look itself and
//     (when enabled) the 14-tap radial sun-shaft raymarch in the same pass.
// The game's own fog is off while painted light runs (hle/light_values.c). CEUS_PAINTERLY_SKY=0/1 (default 1 when
// painted light is on) toggles painterly cumulus cloud relief, brooding storm skies, and multi-band alpine haze.
// CEUS_LIGHT_DEBUG: 1 the sun share, 2 the distance, 3 characters, 4 what water or effects cover, 5 the untouched
// picture (with the game's fog still off), 6 the sun patches of dusk, 7 the raw sun-shafts mask.
#define LIGHT_LOOK_FS 0xe97c08a2e5b3846aull

static bool light_painterly_sky_enabled(void) {
    const char *e = getenv("CEUS_PAINTERLY_SKY");
    if (e && *e) return atoi(e) != 0;
    return true;
}

// Pack haze multiplier (1..4) with sign bit encoding painterly sky enable (+haze = on, -haze = exact-zero off).
static float light_pack_haze(float fog_far, bool painterly_sky) {
    float haze = 650.0f / fmaxf(fog_far, 1.0f);
    haze = haze < 1.0f ? 1.0f : haze > 4.0f ? 4.0f : haze;
    return painterly_sky ? haze : -haze;
}

static struct {
    bool seen, done;            // this frame's lighting draw was found / its sun image is made
    bool want_light, want_shafts;
    float day_look;
    uint64_t frame;
    NvnTexture *lit, *picture;  // the pass that is open now: lit image, tone-mapped picture
    VkImageView depth, albedo;
    TexBackend copy;
    LightValues v;
    float pc[32], part[2];      // (part: of the images' width and height the frame fills)
} light;

static float light_env(int i) {
    static const char *const name[] = {"CEUS_LIGHT_DEBUG", "CEUS_LIGHT_STRENGTH"};
    static float val[2] = {-1, -1};
    if (val[i] < 0) { const char *e = getenv(name[i]); val[i] = e ? (float)atof(e) : (float)i; }
    return val[i];
}

static float light_smoothstep(float a, float b, float x) {
    x = (x - a) / (b - a);
    x = x < 0.0f ? 0.0f : x > 1.0f ? 1.0f : x;
    return x * x * (3.0f - 2.0f * x);
}

// Project the far sun point back through clip-to-world matrix `m` (already adjusted for `part`) to screen UV.
static bool light_project_sun(const float m[16], const float eye[3], const float sun[3], const float part[2],
                              float uv[2], float *fwd_dot) {
    float nx = part[0] - 1.0f, ny = 1.0f - part[1], p[4];
    for (int i = 0; i < 4; i++) p[i] = nx * m[i] + ny * m[4 + i] + 0.5f * m[8 + i] + m[12 + i];
    if (fabsf(p[3]) < 1e-7f) return false;
    float fx = p[0] / p[3] - eye[0], fy = p[1] / p[3] - eye[1], fz = p[2] / p[3] - eye[2];
    float fl = sqrtf(fx * fx + fy * fy + fz * fz);
    if (fl < 1e-6f) return false;
    *fwd_dot = (fx * sun[0] + fy * sun[1] + fz * sun[2]) / fl;
    if (*fwd_dot <= 0.05f) return false;

    float a[4][5];
    for (int r = 0; r < 4; r++) {
        for (int c = 0; c < 4; c++) a[r][c] = m[c * 4 + r];
        a[r][4] = r < 3 ? eye[r] + 1000.0f * sun[r] : 1.0f;
    }
    for (int col = 0; col < 4; col++) {
        int piv = col;
        float best = fabsf(a[col][col]);
        for (int r = col + 1; r < 4; r++) {
            float v = fabsf(a[r][col]);
            if (v > best) best = v, piv = r;
        }
        if (best < 1e-10f) return false;
        if (piv != col)
            for (int c = col; c < 5; c++) { float t = a[col][c]; a[col][c] = a[piv][c]; a[piv][c] = t; }
        for (int r = col + 1; r < 4; r++) {
            float f = a[r][col] / a[col][col];
            for (int c = col + 1; c < 5; c++) a[r][c] -= f * a[col][c];
        }
    }
    float x[4];
    for (int r = 3; r >= 0; r--) {
        float s = a[r][4];
        for (int c = r + 1; c < 4; c++) s -= a[r][c] * x[c];
        x[r] = s / a[r][r];
    }
    if (fabsf(x[3]) < 1e-10f) return false;
    uv[0] = (x[0] / x[3] + 1.0f) * 0.5f;
    uv[1] = (1.0f - x[1] / x[3]) * 0.5f;
    return isfinite(uv[0]) && isfinite(uv[1]);
}

// Time-of-day, weather, and camera-facing envelope for sun shafts (0 at night/indoors/away from sun).
static float light_shafts_envelope(const LightValues *v, float day_look, float sun_y, float fwd_dot, float user_strength) {
    if (day_look <= 0.0f || user_strength <= 0.0f || fwd_dot <= 0.05f || sun_y <= 0.02f) return 0.0f;
    float sy = sun_y > 1.0f ? 1.0f : sun_y;
    float horizon = light_smoothstep(0.02f, 0.10f, sy);
    float low_elev = 1.0f - light_smoothstep(0.18f, 0.65f, sy);
    float low_sun = v->dusk > low_elev ? v->dusk : low_elev;
    float tod = 0.28f + 0.72f * low_sun;
    float weather = 1.0f - 0.85f * v->rain;
    float facing = light_smoothstep(0.05f, 0.30f, fwd_dot);
    float s = day_look * horizon * tod * weather * facing * user_strength;
    return s < 0.0f ? 0.0f : s > 2.0f ? 2.0f : s;
}

static NvnTexEntry *light_texture(ShaderInfo *si, uint32_t w, uint32_t h, int *index) {
    for (int i = 0; i < si->ntex; i++) {
        NvnTexEntry *e = shader_tex_entry(si, i);
        TexBackend *b = e ? e->tex->backend : NULL;
        if (!b || !b->image) continue;
        if (w ? e->tex->format == 0x38 && b->width == w && b->height == h
              : renderer_format_is_depth(e->tex->format) && b->scalable && b->layers == 1) { *index = i; return e; }
    }
    return NULL;
}

// Before a draw's pass opens. The lighting: HDR colour target, the scene depth and the albedo among its textures, the
// camera in constant buffer 1 (rows 12..15 the inverse view-projection, 19 the position)
static void light_note(Prog *pr, uint64_t frame) {
    // Called for every draw, so the switches are read once a frame (a change shows from the next one): remaster_on reads
    // CEUS_SUN_SHAFTS from the environment, which Windows searches under a lock. Per draw that was a third of the render
    // thread's work in Jubilife Village, with the features on or off.
    static uint64_t read_at = ~0ull;
    static bool want_light, want_shafts;
    if (read_at != frame) {
        read_at = frame;
        want_light = remaster_on("light");
        want_shafts = remaster_on("sun_shafts");
    }
    if ((!want_light && !want_shafts) || !pr->fi || !st.rt.ncolor || !st.rt.color[0]) return;
    if (g_cur_fs_hash == LIGHT_LOOK_FS) { light.picture = light.done && light.frame == frame ? st.rt.color[0] : NULL; return; }
    if (light.frame == frame || st.rt.color[0]->format != 0x3f || pr->fi->ntex < 6) return;
    const Range *cam = &st.ubuf[1][1];
    if (!cam->addr || cam->size < 22 * 16) return;
    int di, ai;
    NvnTexEntry *de = light_texture(pr->fi, 0, 0, &di);
    TexBackend *db = de ? de->tex->backend : NULL;
    NvnTexEntry *al = db ? light_texture(pr->fi, db->width, db->height, &ai) : NULL;
    if (!al) return;
    light_values_get(&light.v);
    if (!light.v.valid) return;
    float day_look = light.v.look;
    if (!want_light && want_shafts) {
        // Mirror hle/light_values.c mood() daylight + open-scene gate when sun shafts run without painted light
        float lum = .25f * light.v.sun[0] + .65f * light.v.sun[1] + .1f * light.v.sun[2];
        float day = light_smoothstep(.75f, 1.2f, lum);
        float low = light.v.dusk * light_smoothstep(.35f, .6f, lum);
        day_look = remaster_scene_open() ? (day > low ? day : low) : 0.0f;
    }
    if (day_look <= 0.0f) return;
    light.depth = vk_view(de->tex, &de->view, de->has_view, false, pr->fi->tex[di].type);
    light.albedo = vk_view(al->tex, &al->view, al->has_view, false, pr->fi->tex[ai].type);
    if (!light.depth || !light.albedo) return;
    const float *c = (const float *)(uintptr_t)cam->addr;
    float *pc = light.pc;
    memcpy(pc, c + 12 * 4, 16 * sizeof *pc);
    memcpy(pc + 16, c + 19 * 4, 3 * sizeof *pc);
    // The frame may fill only the top-left part of its images (handheld mode: 1280x720 of 1920x1080; Dynamic resolution).
    // The matrix takes that in, so the shaders keep 0..1 over the whole image: x' = x * k + (k - 1), y' = y * k + (1 - k)
    renderer_texture_fraction(de->tex, &light.part[0], &light.part[1]);
    for (int k = 0; k < 2; k++) {
        float whole = k ? de->tex->height : de->tex->width, seen = fabsf(st.viewport[0][2 + k]);
        if (seen >= whole / 4 && seen < whole) light.part[k] *= seen / whole;
        float by = 1 / light.part[k];
        for (int i = 0; i < 4; i++) {
            pc[12 + i] += (k ? 1 - by : by - 1) * pc[4 * k + i];
            pc[4 * k + i] *= by;
        }
    }
    light.frame = frame;
    light.done = false;
    light.want_light = want_light;
    light.want_shafts = want_shafts;
    light.day_look = day_look;
    light.lit = st.rt.color[0];
    static bool logged;
    if (!logged) LOG("[light] on: lighting %016llx, %ux%u, filled %.3f x %.3f\n", (unsigned long long)g_cur_fs_hash, db->width, db->height, light.part[0], light.part[1]);
    logged = true;
}

static float light_srgb(float x) { return x <= .0031308f ? 12.92f * x : 1.055f * powf(x, 1 / 2.4f) - .055f; }

// A pass over the part of `dst` the frame fills
static void light_pass(const char *name, const VkImageView in[3], TexBackend *dst, bool clear) {
    post_pc_big = light.pc;
    if (light.part[0] < 1) post_area_w = (uint32_t)ceilf(dst->width * light.part[0]);
    if (light.part[1] < 1) post_area_h = (uint32_t)ceilf(dst->height * light.part[1]);
    post_pass(vk_cmd(), name, in, 3, dst, NULL, clear);
    post_area_w = post_area_h = 0;
    post_pc_big = NULL;
}

// (begin_pass: no pass is open)
static void light_apply_pending(void) {
    if (light.lit) {
        TexBackend *lit = light.lit->backend;
        light.lit = NULL;
        if (!lit || !lit->image) return;
        const LightValues *v = &light.v;
        // Shade and full sun of a white surface, from the frame's own lights (fitted at noon and dusk)
        float sky = (v->gi[0] + v->gi[1] + v->gi[2]) / 3 * v->gi[3], sun = (v->sun[0] + v->sun[1] + v->sun[2]) / 3;
        float *pc = light.pc;
        pc[19] = light.want_light ? light_env(1) * v->look : 0.0f;
        for (int i = 0; i < 3; i++) pc[20 + i] = -v->sun_dir[i], pc[28 + i] = light_srgb(v->fog[i]);
        pc[23] = v->dusk;
        pc[24] = .6f * sky, pc[25] = 1 / fmaxf(.05f, .85f * sun);
        bool painterly_sky = light.want_light && light_painterly_sky_enabled();
        pc[26] = light_pack_haze(v->fog_far, painterly_sky);
        pc[31] = v->rain;
        VkImageView in[3] = {post_view(lit), light.albedo, light.depth};
        gp_mark(vk_cmd(), "painted light: sun share");
        light_pass("light_sun.frag", in, post_image_f(11, lit->width, lit->height, VK_FORMAT_R16G16B16A16_SFLOAT),
                   light.part[0] < 1.0f || light.part[1] < 1.0f);
        gp_mark(vk_cmd(), "after painted light");
        light.done = true;
    }
    if (light.picture) {
        TexBackend *pic = light.picture->backend;
        light.picture = NULL;
        light.done = false;
        gp_mark(vk_cmd(), "painted light: copy and look");
        if (!pic || !pic->image || !water_copy(&light.copy, pic, VK_IMAGE_ASPECT_COLOR_BIT)) return;
        TexBackend *sun = post_image_f(11, pic->width, pic->height, VK_FORMAT_R16G16B16A16_SFLOAT);
        float sun_uv[2] = {0.5f, 0.5f}, shafts = 0.0f;
        if (light.want_shafts) {
            float user_s = remaster_sun_shafts_strength();
            float sdir[3] = {light.pc[20], light.pc[21], light.pc[22]};
            float sl = sqrtf(sdir[0] * sdir[0] + sdir[1] * sdir[1] + sdir[2] * sdir[2]);
            if (sl > 1e-6f && user_s > 0.0f) {
                sdir[0] /= sl, sdir[1] /= sl, sdir[2] /= sl;
                float fwd_dot = 0.0f;
                if (light_project_sun(light.pc, light.pc + 16, sdir, light.part, sun_uv, &fwd_dot))
                    shafts = light_shafts_envelope(&light.v, light.day_look, sdir[1], fwd_dot, user_s);
            }
        }
        int dbg = (int)light_env(0);
        if (dbg < 0) dbg = 0;
        if (dbg > 7) dbg = 7;
        light.pc[24] = sun_uv[0];
        light.pc[25] = sun_uv[1];
        light.pc[27] = (float)dbg + fminf(shafts * 0.45f, 0.999f);
        VkImageView in[3] = {post_view(&light.copy), light.depth, post_view(sun)};
        light_pass("light_look.frag", in, pic, false);
        gp_mark(vk_cmd(), "after painted light");
    }
}
