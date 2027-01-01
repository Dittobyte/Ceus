// Render-only woodland plants. Never edit placement, navigation or actors.
#include "remaster_undergrowth.h"
#include "remaster_tree_density.h"
#include <math.h>
#include <string.h>

enum { BRIER, BRIER_B, BRIER_C, LOW, CANE, FERN, DOCK, SEDGE };
const char *const remaster_plant_models[UNDERGROWTH_TYPES] = {
    "brier_0", "brier_1", "brier_2", "plants_shrub02", "plants_shrub03", "bracken", "dock", "sedge"
};

static uint32_t mix_seed(uint32_t n) {
    n = (n ^ (n >> 16)) * 0x7feb352du;
    n = (n ^ (n >> 15)) * 0x846ca68bu;
    return n ^ (n >> 16);
}
static float unit(uint32_t n) { return (mix_seed(n) >> 8) * (1.f / 16777216.f); }
static float smooth(float a, float b, float x) {
    float t = fminf(1, fmaxf(0, (x - a) / (b - a)));
    return t * t * (3 - 2 * t);
}

// The original view matrix uses column vectors. Give the whole plant
// a margin for its spread and wind at the sides of the screen.
static bool visible(const float *vp, float x, float y, float z) {
    if (!vp) return true;
    float w = vp[3]*x + vp[7]*y + vp[11]*z + vp[15];
    for (int k = 0; k < 2; ++k) {
        float p = vp[k]*x + vp[k+4]*y + vp[k+8]*z + vp[k+12];
        float margin = fabsf(vp[k]) + fabsf(vp[k+4]) + fabsf(vp[k+8]) + 1;
        if (fabsf(p) > w + 1.4f*margin) return false;
    }
    return true;
}

typedef struct {
    float x, y, z, height, width, fade, nx, nz;
    uint32_t seed, type;
} Plant;

enum { PLANE = 1024 * 1024 / 8 };
static uint8_t mask[2 * PLANE];
static uint64_t version;
static float height_extent;
static bool terrain_at(float x, float z, unsigned base) {
    if (!(x >= 0 && x < 1025 && z >= 0 && z < 1025)) return false;
    unsigned i = (unsigned)(x * (1024.f / 1025.f)) + 1024 * (unsigned)(z * (1024.f / 1025.f));
    return (mask[base + i / 8] >> (i % 8)) & 1;
}
static bool grass_at(float x, float z) {
    return terrain_at(x,z,0);
}

static bool place(Plant *p, const RemasterGrass *g, const float *vp, float x, float z,
                  unsigned type, uint32_t seed) {
    float dx = x - g->eye[0], dz = z - g->eye[2], end = g->shape[2];
    if (dx*dx + dz*dz >= end*end) return false;
    bool hiding = !grass_at(x,z);
    if (hiding) {
        // Retain a few tall clumps at the edge of hiding grass. These
        // have no gameplay effect. The event and path veto still applies.
        if (!terrain_at(x,z,PLANE) || unit(seed+19) >= .27f) return false;
        type = (seed & 1) ? CANE : SEDGE;
    }
    float y, n[3];
    if (!remaster_tree_ground(x,z,&y,n) || n[1] < .90f || !visible(vp,x,y+.32f,z)) return false;
    float dy = y - g->eye[1];
    float d = sqrtf(dx*dx + dy*dy + dz*dz);
    float fade = smooth(.8f,2.25f,d) * (1 - smooth(g->eye[3],end,d + 2*unit(seed+1)));
    if (fade < .002f) return false;
    if (type <= BRIER_C && (!grass_at(x-.48f,z) || !grass_at(x+.48f,z) ||
                            !grass_at(x,z-.48f) || !grass_at(x,z+.48f))) return false;
    static const float meters[] = {1,1,1,.93f,.98f,.495f,.502f,.657f};
    static const float low[] = {.72f,.72f,.72f,.36f,.51f,.49f,.35f,.22f};
    static const float high[] = {1.f,1.f,1.f,.52f,.73f,.61f,.54f,.36f};
    float t = unit(seed+2);
    float height = low[type] + t*(high[type]-low[type]);
    float width = .86f + .28f*unit(seed+3);
    if (type <= BRIER_C) width *= .81f;
    if (type == FERN) width *= .90f;
    if (type == SEDGE) {
        if (unit(seed+4) < .63f) height = .65f+.18f*t;
        width *= 1.22f;
    }

    if (hiding) {
        // A few tufts emerge above the hiding grass instead of vanishing
        // below it. Actor clearance still uses the actual leaf height.
        height = 1.06f + .24f*t;
        if (type == SEDGE) width *= .66f;
    }
    // Keep the grass pressure response and soften the plants in front
    // of nearby actors. Low cover can stay below the line of sight.
    for (int i = 0; i < REMASTER_GRASS_BODIES && g->body[i][3] > 0; ++i) {
        const float *b = g->body[i];
        float a = x-b[0], h = y-b[1], c = z-b[2], gap = a*a + c*c;
        if (gap >= 25.f) continue;
        float r = b[3] + (type < FERN ? .38f : .05f);
        fade *= smooth(.12f*r*r,1.4f*r*r,gap+h*h);
        float rx = b[0]-g->eye[0], rz = b[2]-g->eye[2];
        float len2 = rx*rx + rz*rz;
        if (len2 < 1.f) continue;
        float t = fminf(1.f,fmaxf(0.f,(dx*rx+dz*rz)/len2));
        float u = dx - t*rx, v = dz - t*rz;
        float line = t*(b[1]+.36f-g->eye[1]) - dy;
        float span = type <= BRIER_C ? 1.f : .61f;
        float overlap = (1-smooth(.12f,1.f,(u*u+v*v)/(span*span))) *
                        (1-smooth(height*.68f,height+.14f,line)) * smooth(-.32f,0.f,line);
        fade *= 1-overlap*(1-smooth(12.f,25.f,gap));
    }
    if (fade < .002f) return false;
    *p = (Plant){x,y-.025f,z,height/meters[type],width,fade,-n[0]/n[1],-n[2]/n[1],seed,type};
    return true;
}

static void matrix(float *m, const Plant *p) {
    float angle = unit(p->seed+5) * 6.2831853f;
    float c = cosf(angle)*p->width*p->height, s = sinf(angle)*p->width*p->height;
    // Follow the slope but keep stems upright. Spare W components hold
    // visibility and tint.
    float world[16] = {c, c*p->nx+s*p->nz, s, p->fade,
                       0, p->height, 0, unit(p->seed+6),
                       -s, c*p->nz-s*p->nx, c, 0,
                       p->x, p->y, p->z, 1};
    memcpy(m,world,sizeof world);
}

// One bucket spans half the selected radius. Hash collisions only add
// distance checks, never holes in the grass. Index 0 ends a chain.
enum { TREE_LIMIT = 512, BUCKETS = 1024 };
typedef struct {
    uint16_t first[BUCKETS], next[TREE_LIMIT];
} TreeGrid;

static unsigned cell(int x, int z) {
    return ((unsigned)x & 31u) | (((unsigned)z & 31u) << 5);
}

static bool in_grove(const TreeGrid *grid, const RemasterTreeSource *trees,
                     float x, float z, float inner) {
    int u = (int)floorf(x / inner), v = (int)floorf(z / inner);
    for (int i = v-1; i <= v+1; ++i) {
        for (int j = u-1; j <= u+1; ++j) {
            for (unsigned k = grid->first[cell(j,i)]; k; k = grid->next[k-1]) {
                const float *root = trees[k-1].world + 12;
                float dx = x-root[0], dz = z-root[2];
                if (dx*dx + dz*dz <= inner*inner) return true;
            }
        }
    }
    return false;
}

// Most views fit in the draw buffer. On overflow, keep a max heap with
// the farthest root at the top so a nearby plant always takes precedence.
static float distance2(const Plant *p, const float *eye) {
    float x = p->x-eye[0], z = p->z-eye[2];
    return x*x + z*z;
}
static void sift(Plant *plants, unsigned i, const float *eye) {
    Plant p = plants[i];
    unsigned child;
    while ((child = i*2 + 1) < UNDERGROWTH_CAP) {
        if (child+1 < UNDERGROWTH_CAP &&
            distance2(plants+child,eye) < distance2(plants+child+1,eye)) ++child;
        if (distance2(&p,eye) >= distance2(plants+child,eye)) break;
        plants[i] = plants[child];
        i = child;
    }
    plants[i] = p;
}

static void offer(RemasterUndergrowth *out, Plant *plants, const RemasterGrass *g,
                  const float *vp, float x, float z, unsigned type, uint32_t seed) {
    Plant p;
    if (!place(&p,g,vp,x,z,type,seed)) return;
    if (out->count < UNDERGROWTH_CAP) {
        plants[out->count++] = p;
        if (out->count == UNDERGROWTH_CAP)
            for (unsigned i = UNDERGROWTH_CAP/2; i; --i) sift(plants,i-1,g->eye);
    } else {
        if (distance2(&p,g->eye) >= distance2(plants,g->eye)) return;
        --out->first[plants[0].type+1];
        plants[0] = p;
        sift(plants,0,g->eye);
    }
    ++out->first[p.type+1];
}

static void scatter(RemasterUndergrowth *out, Plant *plants, const RemasterGrass *g,
                    const float *vp, const TreeGrid *grid, const RemasterTreeSource *trees,
                    const float *origin, uint32_t key, int groups, int amount, float inner) {
    // Use squared radius for uniform area, then bias the group centres
    // toward the inner edge. The local density starts at about 38% and
    // falls to zero. A different seed leaves the existing roots alone.
    int samples = (int)(groups * 1.27f + unit(key+23));
    for (int j = 0; j < samples; ++j) {
        uint32_t group = mix_seed((key ^ 0x73a16b29u) + 131u*j);
        if (unit(group)*200 >= amount) continue;
        float angle = unit(group+1)*6.2831853f;
        float reach = inner*sqrtf(4.f-3.f*sqrtf(unit(group+2)));
        float x = origin[0]+reach*cosf(angle), z = origin[2]+reach*sinf(angle);
        if (!grass_at(x,z) && !terrain_at(x,z,PLANE)) continue;
        int members = 2 + (int)(3 * unit(group+3));
        for (int k = 0; k < members; ++k) {
            uint32_t seed = mix_seed(group+17u*k+4);
            float px = x, pz = z;
            if (k) {
                float a = unit(seed+7)*6.2831853f, r = .26f+.43f*unit(seed+8);
                px += r*cosf(a);
                pz += r*sinf(a);
                float dx = px-origin[0], dz = pz-origin[2];
                float d2 = dx*dx+dz*dz;
                if (d2 < inner*inner) {
                    float adjust = (2*inner-sqrtf(d2))/sqrtf(d2);
                    px = origin[0]+dx*adjust;
                    pz = origin[2]+dz*adjust;
                } else if (d2 >= 4*inner*inner) continue;
            }
            float dx = px-g->eye[0], dz = pz-g->eye[2];
            if (dx*dx + dz*dz >= g->shape[2]*g->shape[2] ||
                in_grove(grid,trees,px,pz,inner)) continue;
            unsigned type = !k && unit(seed) < .29f ? LOW : FERN+mix_seed(seed+13)%3;
            offer(out,plants,g,vp,px,pz,type,seed);
        }
    }
}


// Reject a whole stand against the two side planes before doing the
// scatter. Include the full height range of the field, so steep
// slopes cannot lose plants at screen edges.
static bool stand_visible(const float *vp, const float *o, float radius) {
    if (!vp) return true;
    float x = vp[0]*o[0]+vp[8]*o[2]+vp[12];
    float w = vp[3]*o[0]+vp[11]*o[2]+vp[15];
    float pad = 1.4f*(fabsf(vp[0])+fabsf(vp[4])+fabsf(vp[8])+1);
    for (int sign=-1; sign<=1; sign+=2) {
        float dx = vp[3]+sign*vp[0], dz = vp[11]+sign*vp[8];
        float h = height_extent*fabsf(vp[7]+sign*vp[4]);
        if (w + sign*x + pad + h + radius*sqrtf(dx*dx+dz*dz) < 0) return false;
    }
    return true;
}

void remaster_undergrowth(RemasterUndergrowth *out, const RemasterGrass *g,
                           const float vp[16], int amount, int radius) {
    static RemasterTreeSource trees[TREE_LIMIT];
    static Plant plants[UNDERGROWTH_CAP];
    out->count = 0;
    memset(out->first,0,sizeof out->first);
    if (!g->time[3] || amount <= 0 || radius < 2 || radius > 20 || g->shape[2] <= 0) return;
    int area = (int)g->time[2];
    if (area < 1 || area > 3) return;
    size_t count = remaster_tree_nearby(g->eye,g->shape[2]+radius,trees,TREE_LIMIT);
    if (!count) return;
    version = remaster_tree_grass(area,version,mask,&height_extent);
    if (!version) return;
    float inner = radius*.5f;
    TreeGrid grid = {0};
    for (size_t i = 0; i < count; ++i) {
        const float *root = trees[i].world + 12;
        unsigned slot = cell((int)floorf(root[0]/inner),(int)floorf(root[2]/inner));
        grid.next[i] = grid.first[slot];
        grid.first[slot] = (uint16_t)(i+1);
    }
    for (size_t i = 0; i < count; ++i) {
        const float *origin = trees[i].world + 12;
        if (!stand_visible(vp,origin,(float)radius)) continue;
        uint32_t key = mix_seed((uint32_t)trees[i].id ^ (uint32_t)(trees[i].id >> 32));
        // Nearly bare trees break up the rhythm. The first group hugs
        // the trunk. Other groups scatter outward with fewer companions.
        int groups = unit(key) < .16f ? 2 : 9 + (int)(unit(key+1)*6);
        int original = groups;
        // Preserve the first six metres. A larger inner area adds groups
        // in its extra annulus instead of stretching an unchanged count.
        groups = (int)fmaxf(1.f, groups * (inner*inner/36.f) + unit(key+21));
        float base = fminf(6.f,inner);
        for (int j = 0; j < groups; ++j) {
            uint32_t group = mix_seed(key + 101u*j);
            if (unit(group) * 200 >= amount && (j || amount < 100)) continue;
            float a = unit(group+1) * 6.2831853f, t = unit(group+2);
            float reach = j ? .91f + (base-1.25f)*t*t : .64f;
            if (j >= original) reach = sqrtf(36.f + (inner*inner-36.f)*t);
            float x = origin[0]+reach*cosf(a), z = origin[2]+reach*sinf(a);
            // A tree on the edge of a clearing may have grass on only one side.
            // Turn its first group toward that side without relaxing the mask.
            bool edge = !j && !grass_at(origin[0],origin[2]);
            if (!j && !grass_at(x,z)) {
                edge = true;
                for (int turn = 1; turn < 8; ++turn) {
                    float angle = a + turn*2.3999632f;
                    float u = origin[0]+reach*cosf(angle), v = origin[2]+reach*sinf(angle);
                    if (grass_at(u,v)) { x = u; z = v; break; }
                }
            }
            int members = j ? 7 - (int)(3*t) : 6;
            for (int k = 0; k < members; ++k) {
                uint32_t seed = mix_seed(group+13u*k+7);
                float theta = unit(seed+7)*6.2831853f;
                float offset = k ? .27f + .79f*unit(seed+8) : 0;
                float px = x+offset*cosf(theta), pz = z+offset*sinf(theta);
                float dx = px-origin[0], dz = pz-origin[2], dist2 = dx*dx+dz*dz;
                if (dist2 < .19f || dist2 > inner*inner) continue;
                if (inner > 6.f && (j < original) != (dist2 <= 36.f)) continue;
                unsigned type = k == 1 ? FERN : k == 2 ? SEDGE : FERN + mix_seed(seed)%3;
                if (!k && j && t < .80f)
                    type = unit(group+3)<.63f ? (key+(unsigned)j)%3 : LOW+(seed&1);
                if (!k && !j) type = !edge && unit(key+2) < .42f ? LOW : CANE;
                offer(out,plants,g,vp,px,pz,type,seed);
            }
        }
        scatter(out,plants,g,vp,&grid,trees,origin,key,groups,amount,inner);
    }
    unsigned cursor[UNDERGROWTH_TYPES];
    for (int i=0; i<UNDERGROWTH_TYPES; ++i) {
        cursor[i] = out->first[i];
        out->first[i+1] += out->first[i];
    }
    for (unsigned i=0; i<out->count; ++i)
        matrix(out->world[cursor[plants[i].type]++],plants+i);
}
