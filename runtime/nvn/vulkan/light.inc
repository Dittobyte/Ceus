// Painted light (Settings > Graphics, remaster_light): cool shade, golden low sun and layers of air over the distance.
// Two full-screen passes of our own, none of the game's shaders changed:
//  1. when the game's lighting pass has ended (begin_pass): how much sun each pixel got = the lit image / the albedo
//     (the game's shadow mask has no ground and no grass: those take their shadows inside their own lighting). With the
//     distance and the "character" flag into an image of ours, before water, effects and transparents draw over it.
//  2. when the game has put its picture together (its tone map, LIGHT_LOOK_FS), before the HUD: the look itself.
// The game's own fog is off while it runs (hle/light_values.c). CEUS_LIGHT_DEBUG: 1 the sun share, 2 the distance,
// 3 characters, 4 what water or effects cover, 5 the untouched picture (with the game's fog still off),
// 6 the sun patches of dusk.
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

static NvnTexEntry *light_texture(ShaderInfo *si, uint32_t w, uint32_t h, int *index) {
    for (int i = 0; i < si->ntex; i++) {
        NvnTexEntry *e = gtao_tex_entry(si, i);
        TexBackend *b = e ? e->tex->backend : NULL;
        if (!b || !b->image) continue;
        if (w ? e->tex->format == 0x38 && b->width == w && b->height == h
              : renderer_format_is_depth(e->tex->format) && b->scalable && b->layers == 1) { *index = i; return e; }
    }
    return NULL;
}

// Before a draw's pass opens. The lighting: HDR colour target, the scene depth and the albedo among its textures, the
// camera in constant buffer 1 (the same rows as GTAO's: 12..15 the inverse view-projection, 19 the position)
static void light_note(Prog *pr, uint64_t frame) {
    if (!remaster_on("light") || !pr->fi || !st.rt.ncolor || !st.rt.color[0]) return;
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
    if (!light.v.valid || light.v.look <= 0) return;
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
    light.lit = st.rt.color[0];
    static bool logged;
    if (!logged) LOG("[light] on: lighting %016llx, %ux%u, filled %.3f x %.3f\n", (unsigned long long)g_cur_fs_hash, db->width, db->height, light.part[0], light.part[1]);
    logged = true;
}

static float light_srgb(float x) { return x <= .0031308f ? 12.92f * x : 1.055f * powf(x, 1 / 2.4f) - .055f; }

// A pass over the part of `dst` the frame fills
static void light_pass(const char *name, const VkImageView in[3], TexBackend *dst) {
    post_pc_big = light.pc;
    if (light.part[0] < 1) post_area_w = (uint32_t)ceilf(dst->width * light.part[0]);
    if (light.part[1] < 1) post_area_h = (uint32_t)ceilf(dst->height * light.part[1]);
    post_pass(vk_cmd(), name, in, 3, dst, NULL, false);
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
        pc[19] = light_env(1) * v->look;
        for (int i = 0; i < 3; i++) pc[20 + i] = -v->sun_dir[i], pc[28 + i] = light_srgb(v->fog[i]);
        pc[23] = v->dusk;
        pc[24] = .6f * sky, pc[25] = 1 / fmaxf(.05f, .85f * sun);
        float haze = 650 / fmaxf(v->fog_far, 1);
        pc[26] = light_pack_haze(v->fog_far, light_painterly_sky_enabled());
        pc[31] = v->rain;
        VkImageView in[3] = {post_view(lit), light.albedo, light.depth};
        gp_mark(vk_cmd(), "painted light: sun share");
        light_pass("light_sun.frag", in, post_image_f(11, lit->width, lit->height, VK_FORMAT_R16G16B16A16_SFLOAT));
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
        light.pc[27] = light_env(0);
        VkImageView in[3] = {post_view(&light.copy), light.depth, post_view(sun)};
        light_pass("light_look.frag", in, pic);
        gp_mark(vk_cmd(), "after painted light");
    }
}
