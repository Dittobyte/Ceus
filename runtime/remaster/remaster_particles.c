#include "remaster_particles.h"
#include "remaster_flowers.h"
#include "remaster_tree_density.h"
#include "remaster_trees.h"
#include "remaster_tree_variety.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(sizeof(ParticleFrame) == 145 * 16, "ParticleFrame std140");
_Static_assert(sizeof(ParticleSources) == 728 * 16, "ParticleSources std140");

static ParticleFlowerProvider flower_provider;

void remaster_particles_set_flower_provider(ParticleFlowerProvider fn) {
    flower_provider = fn;
}

bool remaster_particles_storm_enabled(void) {
    const char *e = getenv("CEUS_STORM_PARTICLES");
    if (e && *e) return atoi(e) != 0;
    return true;
}

static float approach(float a, float b, float step) {
    return a + fmaxf(-step, fminf(step, b - a));
}

static float area_water_level(int area) {
    switch (area) {
    case 1: return 26.8f;  // Fieldlands sea/lowlands
    case 2: return 32.0f;  // Mirelands rivers/swamp
    case 3: return 25.0f;  // Coastlands ocean
    case 4: return 23.0f;  // Highlands lower river
    case 5: return 25.0f;  // Icelands lower river
    case 6: return 58.3f;  // Village / Prelude Beach
    default: return -1000.f;
    }
}

// Default flower source provider: picks valid meadow cells around the camera.
// Replaced cleanly once dedicated flower models publish exact positions.
static unsigned default_flower_sources(int area, const float eye[3],
                                       float out[][4], unsigned max_flowers) {
    if (area == 5 || max_flowers == 0) return 0; // No meadow flowers in Icelands
    unsigned n = 0;
    int cx = (int)floorf(eye[0] / 8.0f);
    int cz = (int)floorf(eye[2] / 8.0f);
    for (int dz = -2; dz <= 2 && n < max_flowers; dz++) {
        for (int dx = -2; dx <= 2 && n < max_flowers; dx++) {
            int gx = cx + dx, gz = cz + dz;
            uint32_t h = (uint32_t)(gx * 73856093u) ^ (uint32_t)(gz * 19349663u) ^ (uint32_t)(area * 83492791u);
            h ^= h >> 16; h *= 0x7feb352du; h ^= h >> 15;
            if ((h & 3u) != 0) continue; // ~25% of 8m cells have flower patches
            float fx = (float)gx * 8.0f + (float)((h >> 2) & 255u) * (8.0f / 256.0f);
            float fz = (float)gz * 8.0f + (float)((h >> 10) & 255u) * (8.0f / 256.0f);
            float y = 0.0f, norm[3] = {0, 1, 0};
            if (!remaster_tree_ground(fx, fz, &y, norm) || norm[1] < 0.85f) continue;
            if (y < area_water_level(area) + 1.2f) continue;
            out[n][0] = fx;
            out[n][1] = y + 0.25f;
            out[n][2] = fz;
            out[n][3] = (float)((h >> 18) & 3u); // 0=cream, 1=pink, 2=yellow, 3=lavender
            n++;
        }
    }
    return n;
}

unsigned remaster_particles_resolve_flowers(int area, const float eye[3], bool has_patch,
                                            float out_flowers[][4], unsigned max_flowers,
                                            bool *used_recorded) {
    if (used_recorded) *used_recorded = false;
    if (!eye || !out_flowers || max_flowers == 0) return 0;
    if (flower_provider) {
        return has_patch ? flower_provider(area, eye, out_flowers, max_flowers) : 0;
    }
    unsigned recorded = remaster_flowers_pick_spots(area, eye, out_flowers, max_flowers);
    if (recorded > 0) {
        if (used_recorded) *used_recorded = true;
        return recorded;
    }
    return has_patch ? default_flower_sources(area, eye, out_flowers, max_flowers) : 0;
}

static bool same_flower(const float *a, const float *b) {
    return a[0] == b[0] && a[2] == b[2];  // (a spot's height and colour change with the tufts that share it)
}

unsigned remaster_particles_place_flowers(float slot[][4], unsigned used, const float pick[][4], unsigned n, float step) {
    if (n > PARTICLE_FLOWERS) n = PARTICLE_FLOWERS;
    if (!used && !n) return 0;
    unsigned uses[PARTICLE_FLOWERS] = {0};  // slots per picked flower
    int of[PARTICLE_FLOWERS];               // the slot's flower in the pick, or -1
    for (unsigned i = 0; i < PARTICLE_FLOWERS; i++) {
        of[i] = -1;
        if (!used) memset(slot[i], 0, sizeof slot[i]);
        else for (unsigned k = 0; k < n && of[i] < 0; k++)
            if (same_flower(slot[i], pick[k])) of[i] = (int)k, uses[k]++;
    }
    // All slots are always in use, few flowers share them: the number of petals stays the same.
    unsigned most = n ? (PARTICLE_FLOWERS + n - 1) / n : 0;
    bool lit = false;
    for (unsigned i = 0; i < PARTICLE_FLOWERS; i++) {
        float fade = (slot[i][3] - (int)slot[i][3]) / .9f;
        bool keep = of[i] >= 0 && uses[of[i]] <= most;
        if (of[i] >= 0 && !keep) uses[of[i]]--;
        fade = approach(fade, keep ? 1.f : 0.f, step);
        if (!keep && fade <= 0.f && n) {
            unsigned k = 0;
            for (unsigned j = 1; j < n; j++) if (uses[j] < uses[k]) k = j;
            uses[k]++;
            memcpy(slot[i], pick[k], sizeof slot[i]);
            fade = used ? 0.f : fminf(1.f, step);
        }
        slot[i][3] = (float)(int)slot[i][3] + .9f * fade;
        lit |= fade > 0.f || n;
    }
    return lit ? PARTICLE_FLOWERS : 0;
}

float remaster_particles_clock_fade(float time) {
    float left = fminf(time, 8192.f - time);
    return fminf(1.f, fmaxf(0.f, left * .5f));
}

// Known waterfall foot zones per area (populated from terrain/placement or area defaults).
// Waterfalls only emit when within 65 m of the camera.
static unsigned fill_waterfalls(int area, const float eye[3], float out[][4], unsigned cap) {
    // Approximate waterfall plunge-pool centers (x, y, z, width_m) per area.
    static const struct { int area; float x, y, z, w; } falls[] = {
        {1, 560.0f, 38.0f, 395.0f, 10.0f},  // Fieldlands Obsidian Falls
        {2, 650.0f, 52.0f, 360.0f, 12.0f},  // Mirelands waterfall
        {4, 525.0f, 65.0f, 510.0f, 10.0f},  // Highlands falls 1
        {4, 410.0f, 78.0f, 340.0f, 10.0f},  // Highlands falls 2
        {5, 495.0f, 44.0f, 460.0f, 12.0f},  // Icelands falls
    };
    unsigned n = 0;
    for (unsigned i = 0; i < sizeof falls / sizeof *falls && n < cap; i++) {
        if (falls[i].area != area) continue;
        float dx = falls[i].x - eye[0], dz = falls[i].z - eye[2];
        if (dx * dx + dz * dz > 65.0f * 65.0f) continue;
        out[n][0] = falls[i].x;
        out[n][1] = falls[i].y;
        out[n][2] = falls[i].z;
        out[n][3] = falls[i].w;
        n++;
    }
    return n;
}

static bool plant_tree(ParticleState *s, unsigned i, const RemasterTreeSource *tree) {
    float m[16];
    memcpy(m, tree->world, sizeof m);
    float y, normal[3];
    if (!remaster_tree_ground(m[12], m[14], &y, normal) || fabsf(y - m[13]) > 1.f) return false;
    float root[8][3] = {0}, score[8];
    for (int j = 0; j < 8; j++) score[j] = 1e30f;
    int kind = -1, first = -1;
    if (remaster_variety_kind(tree->model) >= 0) {
        // A seeded tree brings its low outer leaves along.
        const TreegenResult *grown = remaster_tree_seeded(tree->model, m);
        if (!grown) return false;  // (still growing: tried again)
        kind = grown->leaf_kind == 7 ? 1 : grown->leaf_kind;  // (oak and slim tree: the green leaf)
        for (int j = 0; j < grown->anchors; j++) {
            const float *a = grown->anchor[j];
            first = score[j] = 0;
            for (int d = 0; d < 3; d++) root[j][d] = m[d] * a[0] + m[4 + d] * a[1] + m[8 + d] * a[2] + m[12 + d];
        }
    } else {
        const RemasterMesh *mesh = remaster_tree_mesh(tree->model);
        if (!mesh || !mesh->count || !mesh->lod[0].spray) return false;
        const RemasterLevel *level = &mesh->lod[0];
        float prev[3] = {0};
        for (unsigned k = 0; k < level->vertices; k++) {
            float a[16];
            memcpy(a, level->vertex + 64 * k, sizeof a);
            if (a[15] != 2 || (first >= 0 && !memcmp(prev, a + 3, sizeof prev))) continue;
            memcpy(prev, a + 3, sizeof prev);
            float x = a[3], z = a[5];
            int j = (int)((atan2f(z, x) + 3.14159265f) * 1.27323954f) & 7;
            float rank = a[4] - .25f * sqrtf(x * x + z * z);
            if (rank >= score[j]) continue;
            if (first < 0) { first = j; kind = (int)a[9]; }
            score[j] = rank;
            for (int d = 0; d < 3; d++) root[j][d] = m[d] * x + m[4 + d] * a[4] + m[8 + d] * z + m[12 + d];
        }
    }
    if (first < 0 || kind < 0 || kind > 6 || kind == 3) {
        s->active[i] = true;
        s->id[i] = tree->id;
        s->sources.anchor[i][0][3] = -1;
        s->frame.base[i][2] = 0;
        memcpy(s->frame.crown[i], m + 12, 12);
        s->frame.crown[i][3] = 1.0f; // still valid tree position for fireflies / sun motes
        return true;
    }
    for (int j = 0; j < 8; j++) {
        float *p = s->sources.anchor[i][j];
        memcpy(p, root[score[j] < 1e30f ? j : first], 12);
        p[3] = (float)kind;
    }
    s->active[i] = true;
    s->id[i] = tree->id;
    memcpy(s->frame.crown[i], m + 12, 12);
    s->frame.crown[i][3] = 1.0f;
    s->frame.base[i][1] = (float)((tree->id ^ (tree->id >> 32)) & 0xffffffu);
    s->frame.base[i][2] = 0;
    return true;
}

static void emit_splash(ParticleState *s, float x, float wy, float z, float time,
                        float vx, float vz, float strength, float radius) {
    unsigned idx = s->splash_head++ % PARTICLE_SPLASH_MAX;
    s->sources.splash_pos[idx][0] = x;
    s->sources.splash_pos[idx][1] = wy;
    s->sources.splash_pos[idx][2] = z;
    s->sources.splash_pos[idx][3] = time;
    s->sources.splash_vel[idx][0] = vx;
    s->sources.splash_vel[idx][1] = strength;
    s->sources.splash_vel[idx][2] = vz;
    s->sources.splash_vel[idx][3] = radius;
}

static void emit_step(ParticleState *s, float x, float y, float z, float time,
                      float vx, float vz, float speed, ParticleMaterial mat) {
    unsigned idx = s->step_head++ % PARTICLE_STEP_MAX;
    s->sources.step_pos[idx][0] = x;
    s->sources.step_pos[idx][1] = y;
    s->sources.step_pos[idx][2] = z;
    s->sources.step_pos[idx][3] = time;
    s->sources.step_dir[idx][0] = vx;
    s->sources.step_dir[idx][1] = speed;
    s->sources.step_dir[idx][2] = vz;
    s->sources.step_dir[idx][3] = (float)mat;
}

static void update_player_events(ParticleState *s, const ParticleView *view, float now, float dt) {
    if (!view->player_valid) {
        s->has_last_player = false;
        return;
    }
    float px = view->player_pos[0], py = view->player_pos[1], pz = view->player_pos[2];
    float moved = 0.0f;
    if (s->has_last_player) {
        float dx = px - s->last_player_pos[0];
        float dz = pz - s->last_player_pos[2];
        float d2 = dx * dx + dz * dz;
        if (d2 < 16.0f) moved = sqrtf(d2);
    }
    memcpy(s->last_player_pos, view->player_pos, 12);
    s->has_last_player = true;

    float speed = view->player_speed;
    float vx = view->player_dir[0] * speed;
    float vz = view->player_dir[1] * speed;

    // 1. Water splashes: ONLY when feet genuinely touch water, scaled by water depth.
    if (view->player_submerged) {
        float ground_y = py, norm[3] = {0, 1, 0};
        float terrain_depth = remaster_tree_ground(px, pz, &ground_y, norm)
            ? (view->player_water_y - ground_y)
            : (view->player_water_y - py);
        float foot_depth = view->player_water_y - py;
        float water_depth = fmaxf(terrain_depth, foot_depth);
        // Reject dry sand / shoreline where feet are not actually in water
        if (water_depth < 0.015f) {
            s->splash_dist = 0.0f;
            return;
        }
        // Waterline (2-5 cm) -> sparse (~0.22); ankle-deep (>= 14 cm) -> full fan (1.0)
        float depth_scale = fminf(1.0f, fmaxf(0.18f, (water_depth - 0.015f) / 0.125f));
        s->splash_dist += moved;
        float stride = view->riding ? 0.68f : (speed > 4.0f ? 0.50f : 0.38f);
        float cooldown = view->riding ? 0.08f : 0.09f;
        float elapsed = now - s->splash_last_time;
        if (elapsed < 0.0f) elapsed = cooldown; // time wrap safety
        if ((view->player_entered_water && elapsed >= 0.10f) ||
            (speed > 0.30f && s->splash_dist >= stride && elapsed >= cooldown)) {
            float strength = view->player_entered_water
                ? fminf(1.8f, 1.0f + speed * 0.14f)
                : fminf(1.7f, 0.38f + speed * 0.16f) * (view->riding ? 1.25f : 1.0f);
            // Pass depth_scale (0.18..1.0) in splash_vel.w; shader scales droplet count by depth
            emit_splash(s, px, view->player_water_y, pz, now, vx, vz, strength, depth_scale);
            s->splash_dist = 0.0f;
            s->splash_last_time = now;
            s->splash_active_until = now + 1.05f;
        }
        s->step_dist = 0.0f;
        return;
    }

    // 2. Kicked-up ground bits when running or riding on dry ground.
    float ground_y = py, norm[3] = {0, 1, 0};
    bool on_ground = !remaster_tree_ground(px, pz, &ground_y, norm) || fabsf(py - ground_y) < 0.75f;
    float min_speed = view->riding ? 2.4f : 3.4f;
    if (on_ground && speed >= min_speed) {
        s->step_dist += moved;
        float stride = view->riding ? 1.05f : 0.85f;
        float elapsed = now - s->step_last_time;
        if (elapsed < 0.0f) elapsed = 0.2f;
        if (s->step_dist >= stride && elapsed >= 0.10f) {
            emit_step(s, px, py + 0.05f, pz, now, vx, vz, speed, view->player_mat);
            s->step_dist = 0.0f;
            s->step_last_time = now;
            s->step_active_until = now + 0.80f;
        }
    }
    (void)dt;
}

unsigned remaster_particles_prepare(ParticleState *s, const RemasterVegetation *v,
                                    const ParticleView *view) {
    if (!s) return 0;
    int amount = remaster_particles_amount();
    const char *ov = getenv("CEUS_PARTICLES_OVERRIDE");
    if (ov && *ov) {
        FILE *fp = fopen(ov, "rb");
        if (fp) {
            int val = -1;
            if (fscanf(fp, "%d", &val) == 1 && val >= 0 && val <= 200) amount = val;
            fclose(fp);
        }
    }
    if (!v || !view || !view->outdoor_play || !v->time[3] || !v->sunDir[3] ||
        amount <= 0 || !(v->time[2] >= 1 && v->time[2] <= 6) ||
        !(v->eye[0] >= 0 && v->eye[0] <= 1025) || !(v->eye[2] >= 0 && v->eye[2] <= 1025)) {
        s->area = 0;
        return 0;
    }

    ParticleFrame *f = &s->frame;
    bool still = remaster_still();
    int area = (int)v->time[2];
    bool changed = area != s->area || s->revision != view->revision;
    float dt = still ? 0.f : fminf(.1f, fmaxf(0.f, v->time[1]));
    if (changed) {
        memset(s->active, 0, sizeof s->active);
        memset(f->base, 0, sizeof f->base);
        memset(f->crown, 0, sizeof f->crown);
        memset(s->sources.splash_pos, 0, sizeof s->sources.splash_pos);
        memset(s->sources.splash_vel, 0, sizeof s->sources.splash_vel);
        memset(s->sources.step_pos, 0, sizeof s->sources.step_pos);
        memset(s->sources.step_dir, 0, sizeof s->sources.step_dir);
        s->splash_head = s->step_head = 0;
        s->splash_dist = s->step_dist = 0.0f;
        s->splash_active_until = s->step_active_until = -1.0f;
        s->has_last_player = false;
        s->flower_slots = 0;
        s->revision = view->revision;
        s->area = area;
    }

    int gx = (int)(v->eye[0] * (1024.f / 1025.f)) / 4 * 4 - 48;
    int gz = (int)(v->eye[2] * (1024.f / 1025.f)) / 4 * 4 - 48;
    bool has_patch = true;
    if (changed || f->grid[0] != (float)gx || f->grid[1] != (float)gz) {
        if (!remaster_tree_patch(gx, gz, PARTICLE_GRID, s->patch)) {
            has_patch = false;
        } else {
            f->grid[0] = (float)gx;
            f->grid[1] = (float)gz;
            s->patch_serial++;
        }
    }

    memcpy(f->vp, view->vp, 64);
    memcpy(f->eye_time, v->eye, 12);
    f->eye_time[3] = still ? 0.0f : v->time[0];
    memcpy(f->sun, v->sun, 16);
    memcpy(f->sky, v->sky, 16);
    memcpy(f->key, v->sunDir, 12);
    f->key[3] = v->eye[3]; // night blend 0..1
    memcpy(f->fog, view->fog, 16);
    memcpy(f->limits, view->limits, 16);
    memcpy(f->depth_params, view->depth_params, 16);

    bool grass = v->look[30][3] > 0;
    f->wind[0] = grass ? v->look[30][0] : v->wind[3] * 57.29578f;
    f->wind[1] = fminf(2.f, fmaxf(0.f, grass ? v->look[30][1] : v->wind[0] * .3f));
    f->wind[2] = still ? 0.0f : (grass ? v->look[31][0] : fmodf(v->time[0] * (1200.f * 6.2831853f / 8192.f), 628.31853f));
    f->wind[3] = grass ? v->look[30][3] : 1750.f;
    f->grid[2] = grass ? 6.2831853f * v->look[30][2] / f->wind[3] : 1200.f * 6.2831853f / 8192.f;

    float target = .01f * fminf((float)amount, 200.f);
    f->options[0] = (changed || still) ? target : approach(f->options[0], target, dt * 2.f);
    f->options[1] = 18.f;
    f->options[2] = 28.f;
    f->options[3] = still ? 1.f : remaster_particles_clock_fade(v->time[0]);

    f->env[0] = (float)area;
    f->env[1] = (float)view->time_zone;
    f->env[2] = (float)view->weather;
    f->env[3] = area_water_level(area);

    // Nearby trees place fireflies and sunlit specks. Falling leaves are drawn with the trees (nvn/vulkan/falling.inc).
    unsigned tree_count = 0;
    if (has_patch) {
        RemasterTreeSource near[PARTICLE_TREES];
        size_t n = remaster_tree_nearby(v->eye, 32.f, near, PARTICLE_TREES);
        bool seen[PARTICLE_TREES] = {0};
        for (size_t t = 0; t < n; t++) {
            unsigned i, free_slot = PARTICLE_TREES;
            for (i = 0; i < PARTICLE_TREES; i++) {
                if (s->active[i] && s->id[i] == near[t].id) break;
                if (!s->active[i] && free_slot == PARTICLE_TREES) free_slot = i;
            }
            if (i == PARTICLE_TREES) {
                i = free_slot;
                if (i == PARTICLE_TREES || !plant_tree(s, i, &near[t])) continue;
            }
            seen[i] = true;
        }
        bool is_clear = view->weather == PWEATHER_SUNNY || view->weather == PWEATHER_CLOUDY ||
                        view->weather == PWEATHER_DROUGHT || view->weather == PWEATHER_FOG ||
                        view->weather == PWEATHER_UNKNOWN;
        bool is_rain = view->weather == PWEATHER_RAIN || view->weather == PWEATHER_RAINSTORM;
        for (unsigned i = 0; i < PARTICLE_TREES; i++) {
            if (!s->active[i]) continue;
            tree_count = i + 1;
            int kind = (int)s->sources.anchor[i][0][3];
            if (kind < 0) {
                s->active[i] = seen[i];
                if (!seen[i]) f->crown[i][3] = 0.f;
                continue;
            }
            float gain = is_clear ? 1.f : is_rain ? .5f : 0.f;
            if (kind == 5) gain = is_rain ? 0.f : 1.f;
            float *fade = &f->base[i][2];
            *fade = still ? (seen[i] ? gain : 0.f) : approach(*fade, seen[i] ? gain : 0.f, dt * 2.f);
            if (!seen[i] && *fade <= 0.f) {
                s->active[i] = false;
                f->crown[i][3] = 0.f;
                continue;
            }
            float *p = s->sources.palette[i];
            for (int j = 0; j < 3; j++) p[j] = .77f * v->middle[kind][j] + .23f * v->bright[kind][j];
            p[3] = (kind == 2 || kind == 6) ? 46.f : kind == 5 ? 9.f : 21.f;
        }
    }
    f->grid[3] = (float)tree_count;

    // Update reactive player splashes and footstep bursts (suppressed in still mode).
    if (still) {
        s->splash_active_until = -1.0f;
        s->step_active_until = -1.0f;
    } else {
        update_player_events(s, view, v->time[0], dt);
    }

    // Populate flower sources (prefers real recorded decorative flowers, falls back to meadow heuristic).
    float picked[PARTICLE_FLOWERS][4];
    unsigned n_picked = remaster_particles_resolve_flowers(area, v->eye, has_patch, picked, PARTICLE_FLOWERS, NULL);
    unsigned n_flowers = s->flower_slots = remaster_particles_place_flowers(
        s->sources.flower, s->flower_slots, picked, n_picked, still ? 1.f : dt * 2.f);
    unsigned n_falls = fill_waterfalls(area, v->eye, s->sources.waterfall, PARTICLE_WATERFALLS);

    // Ambient slots layout (fixed upper limit, scaled by options.x in VS):
    //   0..895    : Fireflies (dusk/night everywhere, 64 view-cone cluster cells x 7 = 448 at 100%, 896 at 200%)
    //   896..1407 : Regional primary (Fieldlands dandelion seeds / Mirelands mist / Coastlands spray / Highlands ridge / Icelands snow)
    //   1408..1663: Regional secondary (Fieldlands backlit specks / Mirelands mud bubbles / Coastlands sand / Icelands ice glints)
    //   1664..1855: Flower petals (everywhere near flowers)
    //   1856..2111: Waterfall foot mist (when waterfalls nearby)
    //   2112..2623: Wind-slanted storm precipitation (rain streaks / blizzard snow streaks & diamond glints; only in rain/snow when CEUS_STORM_PARTICLES!=0)
    bool is_storm_weather = view->weather == PWEATHER_RAIN || view->weather == PWEATHER_RAINSTORM ||
                            view->weather == PWEATHER_SNOW || view->weather == PWEATHER_SNOWSTORM;
    const unsigned storm_slots = (is_storm_weather && remaster_particles_storm_enabled()) ? PARTICLE_STORM_SLOTS : 0;
    const unsigned ambient_slots = 2112 + storm_slots;
    // Zero GPU instances for splashes/steps when no recent events are alive
    float now = v->time[0];
    bool splash_alive = (s->splash_active_until > now && (s->splash_active_until - now) < 5.0f);
    bool step_alive = (s->step_active_until > now && (s->step_active_until - now) < 5.0f);
    const unsigned splash_slots = splash_alive ? (PARTICLE_SPLASH_MAX * PARTICLE_SPLASH_QUADS) : 0;
    const unsigned step_slots = step_alive ? (PARTICLE_STEP_MAX * PARTICLE_STEP_QUADS) : 0;

    f->ambient[0] = 0;
    f->ambient[1] = (float)ambient_slots;
    f->ambient[2] = (float)splash_slots;
    f->ambient[3] = (float)step_slots;
    f->counts[0] = (float)n_flowers;
    f->counts[1] = (float)n_falls;
    f->counts[2] = view->player_speed;
    f->counts[3] = view->riding ? 1.0f : 0.0f;

    return ambient_slots + splash_slots + step_slots;
}
