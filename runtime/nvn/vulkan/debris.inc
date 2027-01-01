#include "remaster/remaster_tree_density.h"

int remaster_debris_amount(void);
bool remaster_cliff_sculpt_enabled(void);
size_t remaster_debris_nearby(const float eye[3], float radius, RemasterTreeSource *out,
                              size_t capacity, int percent);

// Feed only the low, walk-through models into the camera passes.
// The placement snapshot supplies whole transforms, already grounded.
enum { DEBRIS_LIMIT = 512, DEBRIS_TYPES = 15, DEBRIS_BOULDER_FIRST = 12 };
static const char *const debris_names[DEBRIS_TYPES] = {
    "log_short_0","log_short_1","log_short_2","branches_0","branches_1","branches_2",
    "rock_flat_0","rock_flat_1","rock_flat_2","stones_0","stones_1","stones_2",
    "boulder_moss_0","boulder_moss_1","boulder_moss_2"
};

static struct {
    unsigned passes, count, first[DEBRIS_TYPES+1];
    int amount;
    float world[DEBRIS_LIMIT][16];
} debris;

#include "falling.inc"

static void debris_begin(void) {
    fall.amount = veg_active[VEG_TREE] && !veg_capture ? remaster_falling_leaves() : 0;
    debris.passes = debris.count = 0;
    debris.amount = veg_active[VEG_TREE] && !veg_capture ? remaster_debris_amount() : 0;
}

static void debris_instances(void) {
    static RemasterTreeSource source[DEBRIS_LIMIT];
    const float *eye = veg_frame[VEG_TREE].eye;
    size_t n = remaster_debris_nearby(eye,40.f,source,DEBRIS_LIMIT,debris.amount);
    if (!n) return;
    // Bin by model, independent of the order of the supplied placements.
    unsigned type[DEBRIS_LIMIT];
    memset(debris.first,0,sizeof debris.first);
    for (size_t j=0; j<n; ++j) {
        type[j] = DEBRIS_TYPES;
        float *m = source[j].world;
        float dx = m[12]-eye[0], dy = m[13]-eye[1], dz = m[14]-eye[2];
        float d = sqrtf(dx*dx+dy*dy+dz*dz);
        if (!(d > .8f && d < 40)) continue;
        float t = fminf(1.f,fminf((d-.8f)/1.5f,(40-d)/8.f));
        m[3] = t >= 1 ? 0 : t*t*(3-2*t);
        m[7] = -1;
        for (unsigned i=0; i<DEBRIS_TYPES; ++i) {
            if (strcmp(source[j].model,debris_names[i])) continue;
            // Upgrade a deterministic ~25% subset of grounded low stone/rock sites
            // into faceted mossy boulder clusters when cliff sculpting is active
            // and the CVM1 asset is available (safe walk-through footprint <= 0.35 m).
            unsigned slot = i;
            if (i >= 6 && i < 12 && remaster_cliff_sculpt_enabled()) {
                uint64_t h = source[j].id * 2654435761ull;
                if (((h >> 30) & 3u) == 0u) {
                    unsigned alt = DEBRIS_BOULDER_FIRST + (unsigned)((h >> 24) % 3u);
                    if (veg_model(VEG_TREE,debris_names[alt])) slot = alt;
                }
            }
            type[j] = slot;
            ++debris.first[slot+1];
            break;
        }
    }
    unsigned cursor[DEBRIS_TYPES];
    for (unsigned i=0; i<DEBRIS_TYPES; ++i) {
        cursor[i] = debris.first[i];
        debris.first[i+1] += debris.first[i];
    }
    debris.count = debris.first[DEBRIS_TYPES];
    for (size_t j=0; j<n; ++j)
        if (type[j] < DEBRIS_TYPES)
            memcpy(debris.world[cursor[type[j]]++],source[j].world,64);
    if (veg_trace && remaster_frame_id % 30 == 0)
        LOG("[remaster] %u low scenery instances\n",debris.count);
}

static Pipe *debris_prepare(Pipe *base, Pipe *candidate) {
    bool color = (base->k.write_mask[0] | base->k.write_mask[1] | base->k.write_mask[2] |
                  base->k.write_mask[3] | base->k.write_mask[4]) != 0;
    unsigned pass = color ? 1 : 2;
    if (debris.passes & pass) return NULL;
    if (!debris.passes) {
        memset(debris.first,0,sizeof debris.first);
        if (debris.amount) debris_instances();
        fall_prepare();
    }
    debris.passes |= pass;
    if ((!debris.count && !fall.count[0] && !fall.count[1] && !fall.count[2]) || !veg_texture(VEG_TREE)) return NULL;
    // The first grass draw also works in meadows without a tree draw.
    Pipe *pipe = candidate->k.prog->vegetation == VEG_TREE ? candidate :
                 remaster_pipeline(base,NULL,NULL,VEG_TREE,0);
    if (pipe == base) return NULL;
    for (int i=0; i<DEBRIS_TYPES; ++i) {
        if (debris.first[i]==debris.first[i+1]) continue;
        VegModel *m = veg_model(VEG_TREE,debris_names[i]);
        if (m) veg_upload(m,0);
    }
    return pipe;
}

static void debris_draw(VkCommandBuffer cb, Pipe *pipe, Pipe *resume, const VtxLayout *layout) {
    for(int j=0;j<3;j++) if(fall.count[j]) {
        VegDraw d={.model=veg_model(VEG_TREE,fall_names[j]),.part={.part=TREE_ALL}};
        VkSpan leaves=vk_transient_copy(fall.world[j],64*fall.count[j],16);
        scenery_bind(cb,pipe,leaves);
        veg_emit(cb,&d,0,0,fall.count[j]);
    }
    if(!debris.count) {
        scenery_resume(cb,resume,layout);
        return;
    }
    VkSpan instances = vk_transient_copy(debris.world,64*debris.count,16);
    if (g_gpuprof_frame && gp_n) gp_mark(cb,"low scenery %u",debris.count);
    scenery_bind(cb,pipe,instances);
    for (int i=0; i<DEBRIS_TYPES; ++i) {
        unsigned first = debris.first[i], count = debris.first[i+1]-first;
        if (!count) continue;
        VegModel *m = veg_model(VEG_TREE,debris_names[i]);
        if (!m || !m->buffer[0]) continue;
        VegDraw draw = {.model=m,.part={.part=TREE_ALL}};
        veg_emit(cb,&draw,0,first,count);
    }
    if (g_gpuprof_frame && gp_n) gp_mark(cb,"resume scenery");
    scenery_resume(cb,resume,layout);
}
