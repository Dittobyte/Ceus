#include "../../remaster/remaster_particles.h"

// One 64 px mask per species in the previously empty bottom strip of the leaf atlas.
// Leaves fall from the largest leaf groups of seeded oak, slim, birch, round, rowan,
// spire, and conifer crowns, tinted per biome through tree.frag.glsl's palette channel.
static int fall_family(int kind, int area) {
    switch (kind) {
        case TREEGEN_OAK:
        case TREEGEN_SLIM:
            return 0;
        case TREEGEN_ROUND:
            return area == 2 ? 1 : 0; // tapered autumn silhouette in Mirelands
        case TREEGEN_BIRCH:
        case TREEGEN_ROWAN:
        case TREEGEN_SPIRE:
            return 1;
        case TREEGEN_PINE:
        case TREEGEN_SNOWFIR:
            return 2;
        default:
            return -1;
    }
}

// Map (tree kind, leaf mesh family, runtime area, random [0,1)) to a safe tree.frag.glsl
// palette code (world[1].w). Never emits 6 or 7 (which shift UVs in tree.vert.glsl) and
// never emits 13.x on fall_pine (kind==3, which routes to the lush bush branch).
static float fall_palette(int kind, int family, int area, float r) {
    if (family == 2) {
        if (area == 4) return 14.f; // mountain pine needles
        if (area == 5) return 15.f; // frosted alpine conifer needles
        return 0.f;
    }
    if (area == 2) {
        // Crimson Mirelands: rich autumn gold, burnt amber & fiery crimson leaves.
        if (kind == TREEGEN_ROWAN)
            return r < 0.72f ? 12.f : (13.f + 0.30f + 0.65f * ((r - 0.72f) / 0.28f));
        if (r < 0.44f) return 12.f; // burnt orange / fiery crimson-rust
        if (r < 0.78f) return 4.f;  // glowing autumn birch gold
        return 13.f + 0.25f + 0.70f * ((r - 0.78f) / 0.22f); // warm copper-amber
    }
    if (area == 4) {
        // Coronet Highlands: autumn rust & golden birch leaves.
        if (r < 0.40f) return 12.f;
        if (r < 0.76f) return 4.f;
        return 13.f + 0.20f + 0.72f * ((r - 0.76f) / 0.24f);
    }
    if (area == 5) {
        // Alabaster Icelands: frost-muted winter leaves.
        return 13.f + 0.20f + 0.65f * r;
    }
    if (area == 3) {
        // Cobalt Coastlands: warm coastal olive & fresh woodland leaves.
        return r < 0.42f ? (13.f + 0.15f + 0.65f * (r / 0.42f)) : 0.f;
    }
    // Obsidian Fieldlands (1) & Jubilife Village (6): warm ochre-olive, sunlit gold & green.
    if (kind == TREEGEN_BIRCH) {
        if (r < 0.45f) return 4.f;
        if (r < 0.80f) return 13.f + 0.15f + 0.75f * ((r - 0.45f) / 0.35f);
        return 0.f;
    }
    if (r < 0.45f) return 13.f + 0.10f + 0.75f * (r / 0.45f);
    if (r < 0.62f) return 4.f;
    return 0.f;
}

static const char *const fall_names[] = {"fall_oak", "fall_birch", "fall_pine"};
enum { FALL_MAX = 1024 };
static struct {
    int amount;
    unsigned count[3];
    float world[3][FALL_MAX][16];
} fall;

static float fall_rand(uint32_t *seed) {
    *seed = *seed * 1664525u + 1013904223u;
    return (*seed >> 8) * (1.f / 16777216.f);
}

// Deterministic slots use the field clock (strictly frozen at t = 0 under CEUS_REMASTER_STILL=1).
// Both camera passes reuse the same matrices. No simulation state or game entities survive area travel.
static void fall_prepare(void) {
    memset(fall.count, 0, sizeof fall.count);
    if (!fall.amount) return;
    const RemasterVegetation *scene = &veg_frame[VEG_TREE];
    int area = (int)(scene->time[2] + 0.5f);
    bool still = remaster_still();
    RemasterTreeSource sources[128];
    size_t n = remaster_tree_nearby(scene->eye, 46.f, sources, 128);
    float clock = still ? 0.f : scene->time[0];
    float flow = scene->wind[3];
    float dx = cosf(flow), dz = sinf(flow);
    float gust_size = scene->look[30][3] > 1.f ? scene->look[30][3] : 1750.f;
    float gust_phase = still ? 0.f : scene->look[31][0];
    float wind_gain = still ? 0.45f : fminf(2.2f, fmaxf(0.30f, scene->look[30][1] / 0.3f));
    float gk = 628.31853f / gust_size;
    float clock_fade = still ? 1.f : remaster_particles_clock_fade(clock);
    unsigned total = 0;

    for (size_t i = 0; i < n && total < FALL_MAX; i++) {
        RemasterTreeSource *root = sources + i;
        int kind = remaster_variety_kind(root->model);
        int family = fall_family(kind, area);
        if (family < 0) continue;
        float *m = root->world;
        const TreegenResult *tree = seeded_at(root->model, m);
        if (!tree || !tree->crowns) continue;

        float base_slots = tree->age > .75f ? 26.f : (tree->age > .3f ? 13.f : 6.f);
        if (family == 2) {
            base_slots *= (area == 5 || area == 3) ? 0.60f : 0.78f;
        } else if (area == 2 || kind == TREEGEN_ROWAN) {
            base_slots *= 1.48f; // generous autumn leaf fall in Mirelands & rowans
        } else if (area == 4 || kind == TREEGEN_BIRCH) {
            base_slots *= 1.25f;
        }
        unsigned slots = (unsigned)((base_slots * (float)fall.amount + 50.f) / 100.f);

        for (unsigned j = 0; j < slots && total < FALL_MAX; j++) {
            uint32_t seed = (uint32_t)root->id ^ (uint32_t)(root->id >> 32) ^ (j * 2654435761u);
            float period = 7.5f + fall_rand(&seed) * 6.5f;
            float age = clock / period + fall_rand(&seed);
            seed ^= (uint32_t)floorf(age) * 2246822519u;
            age -= floorf(age);
            float u = fminf(1.f, age * 1.12f), pick = fall_rand(&seed);
            unsigned k = (unsigned)(pick * tree->crowns);
            const float *c = tree->crown[k < tree->crowns ? k : tree->crowns - 1];
            float a = c[0] + (.86f * fall_rand(&seed) - .43f) * c[3];
            float b = c[1] - .52f * c[3];
            float d = c[2] + (.86f * fall_rand(&seed) - .43f) * c[3];
            float x = m[12] + m[0] * a + m[4] * b + m[8] * d;
            float y = m[13] + m[1] * a + m[5] * b + m[9] * d;
            float z = m[14] + m[2] * a + m[6] * b + m[10] * d;

            // Traveling gust envelope synced with treeGust() in tree_common.glsl.
            float gx = gk * (x * dx + z * dz) - gust_phase;
            float gy = gk * (-x * dz + z * dx);
            float gwarp = sinf(0.73f * gx + 1.83f * gy);
            float gswell = sinf(1.41f * gx - 0.91f * gy + 1.3f * gwarp);
            float gust = fminf(1.f, fmaxf(0.f, 0.5f + 0.16f * gwarp + 0.34f * gswell));

            float drift = (5.f + 12.f * fall_rand(&seed)) * 1.03f * (0.72f + 0.42f * wind_gain);
            float phase = 6.2831853f * fall_rand(&seed);
            float arc = sinf(3.141593f * u);
            float flutter = (0.58f + 0.52f * gust) * sinf(phase + u * 19.f) * arc
                          + 0.22f * gust * cosf(phase * 1.7f + u * 31.f) * arc;
            // The gust pushes an airborne leaf a little ahead. It must not scale the whole way: the leaf slid back as the
            // gust passed, for metres, even lying on the ground.
            float way = drift * (u + 0.2f * (gust - 0.5f) * arc);
            x += dx * way - dz * flutter;
            z += dz * way + dx * flutter;

            float floor_y, normal[3];
            if (!remaster_tree_ground(x, z, &floor_y, normal) || y <= floor_y + .3f) continue;
            // Subtle thermal gust lift while airborne, settling cleanly onto the forest floor.
            y += (floor_y + .034f - y) * u + 0.36f * gust * arc * (1.f - u);

            float dist = sqrtf((x - scene->eye[0]) * (x - scene->eye[0]) +
                               (z - scene->eye[2]) * (z - scene->eye[2]));
            if (dist > 38.f) continue;

            float size = (.11f + .095f * fall_rand(&seed)) * fminf(1.f, (38.f - dist) * .2f);
            size *= fminf(1.f, 20.f * fminf(age, 1.f - age)) * clock_fade;
            float palette = fall_palette(kind, family, area, fall_rand(&seed));
            float theta = phase + u * 16.f + 0.8f * (gust - 0.5f) * arc;
            float tilt = 1.5707963f + cosf(theta * 2.3f + gust * 1.4f) * (1.25f + 0.25f * gust) * fminf(1.f, (1.f - u) * 10.f);
            float cs = cosf(theta), sn = sinf(theta), ct = cosf(tilt), st = sinf(tilt);

            float *q = fall.world[family][fall.count[family]++];
            float matrix[16] = {
                size * cs, 0.f, size * sn, 0.f,
                -size * sn * st, size * ct, size * cs * st, palette,
                -size * sn * ct, -size * st, size * cs * ct, 0.f,
                x, y, z, 1.f
            };
            memcpy(q, matrix, sizeof matrix);
            ++total;
        }
    }
    for (int j = 0; j < 3; j++) if (fall.count[j]) {
        VegModel *m = veg_model(VEG_TREE, fall_names[j]);
        if (!m || !veg_upload(m, 0)) fall.count[j] = 0;
    }
    if (veg_trace && remaster_frame_id % 60 == 0)
        LOG("[remaster] airborne/settling leaves %u/%u/%u\n", fall.count[0], fall.count[1], fall.count[2]);
}

