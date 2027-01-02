// Included by exec.c. All mutable state belongs to the rendering thread.
#include "../../remaster/remaster_tree_variety.h"
typedef struct {
    VkImage image;
    VkImageView view;
    VmaAllocation memory;
    VkSampler sampler;
    bool tried;
} VegAtlas;
typedef struct {
    RemasterMesh mesh;
    char name[80];
    void *bytes;
    int kind;
    int palette;
    float top;   // highest point in model metres (file models; a seeded tree has its own in TreegenResult)
    int seeded;  // 1 + the seeded kind that replaces this model, 0: the painted file of its name
    VkBuffer buffer[CVM_LEVELS];
    VmaAllocation memory[CVM_LEVELS];
    bool failed;
    RemasterWarmup warm;
} VegModel;
typedef struct {
    VegModel *model;
    RemasterPart part;
    uint32_t first, count;
    const uint8_t *detail;
} VegDraw;
static VegModel veg_models[128];
static size_t veg_count, veg_cpu_bytes, veg_gpu_bytes;
static VegAtlas veg_atlas[3], veg_normal;
static RemasterVegetation veg_frame[3];
static bool veg_active[3], veg_capture, veg_pink, veg_trace;
static RemasterBatch veg_batch;
static VkSpan veg_span[3];
static uint64_t veg_seq[3];

static void veg_destroy(VegAtlas *a) {
    if (a->sampler) vkDestroySampler(g_vk.dev, a->sampler, NULL);
    if (a->view) vkDestroyImageView(g_vk.dev, a->view, NULL);
    if (a->image) vmaDestroyImage(g_vk.vma, a->image, a->memory);
    *a = (VegAtlas){0};
}

static void seeded_shutdown(void);
static void veg_shutdown(void) {
    seeded_shutdown();
    veg_destroy(&veg_normal);
    for (int k = 1; k <= 2; ++k) veg_destroy(&veg_atlas[k]);
    for (size_t j = 0; j < veg_count; ++j) {
        VegModel *m = &veg_models[j];
        for (unsigned i = 0; i < m->mesh.count; ++i)
            if (m->buffer[i]) vmaDestroyBuffer(g_vk.vma,m->buffer[i],m->memory[i]);
        free(m->bytes);
    }
    veg_count = veg_cpu_bytes = veg_gpu_bytes = 0;
}

static bool veg_atlas_load(VegAtlas *a, int kind, const char *file) {
    if (a->tried) return a->view != VK_NULL_HANDLE;
    a->tried = true;
    size_t bytes;
    uint8_t *p = remaster_asset(kind, true, file,
                                 4096u * 4096 * 4 + 8, &bytes);
    if (!p || bytes < 8) goto fail;
    uint32_t w, h, levels = 1;
    memcpy(&w, p, 4);
    memcpy(&h, p + 4, 4);
    if (!w || !h || w > 4096 || h > 4096 || bytes != w*h*4 + 8) goto fail;
    for (uint32_t n = w > h ? w : h; n > 1; n /= 2) levels++;
    VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
        .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = {w,h,1}, .mipLevels = levels, .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT, .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    if (vmaCreateImage(g_vk.vma, &ci, &ai, &a->image, &a->memory, NULL) != VK_SUCCESS) goto fail;
    VkImageViewCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = a->image,
        .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = ci.format, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT,0,levels,0,1}};
    if (vkCreateImageView(g_vk.dev, &vi, NULL, &a->view) != VK_SUCCESS) goto fail;
    VkSamplerCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = VK_FILTER_LINEAR,
        .minFilter = VK_FILTER_LINEAR, .mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR, .maxLod = levels - 1,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
    if (vkCreateSampler(g_vk.dev, &si, NULL, &a->sampler) != VK_SUCCESS) goto fail;
    VkCommandBuffer cb = vk_upload_cmd();
    vk_image_init_layout(cb, a->image, VK_IMAGE_ASPECT_COLOR_BIT);
    uint8_t *tex = p + 8;
    for (unsigned l = 0; l < levels; ++l) {
        VkSpan s = vk_transient_copy(tex, 4*w*h, 16);
        VkBufferImageCopy c = {.bufferOffset = s.off, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT,l,0,1},
                               .imageExtent = {w,h,1}};
        rec_CmdCopyBufferToImage(cb, s.buf, a->image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
        if (l+1 == levels) break;
        uint32_t nw = w > 1 ? w/2 : 1, nh = h > 1 ? h/2 : 1;
        for (uint32_t y = 0; y < nh; ++y) for (uint32_t x = 0; x < nw; ++x) {
            unsigned sum[4] = {0};
            for (int i = 0; i < 4; ++i) {
                uint8_t *t = tex + 4*((2*y+(h > 1 ? i/2 : 0))*w + 2*x+(w > 1 ? i%2 : 0));
                for (int j = 0; j < 3; ++j) sum[j] += t[j] * t[3];
                sum[3] += t[3];
            }
            uint8_t *d = tex + 4*(y*nw+x);
            for (int j = 0; j < 3; ++j) d[j] = sum[3] ? (sum[j] + sum[3]/2) / sum[3] : 0;
            d[3] = (sum[3]+2)/4;
        }
        w = nw; h = nh;
    }
    free(p);
    return true;
fail:
    free(p);
    veg_destroy(a);
    a->tried = true;
    LOG("[remaster] vegetation atlas %s failed, keeping originals\n",file);
    return false;
}

static bool veg_texture(int kind) {
    if (kind == VEG_TREE && !veg_atlas_load(&veg_normal, kind, "trees/leaf_nrm.rgba")) return false;
    return veg_atlas_load(&veg_atlas[kind], kind, kind == VEG_TREE ? "trees/leaf.rgba" : "flowers/leaf.rgba");
}

// Ordinary trees grown from seeds (remaster_tree_variety.c). A kind appears with all its variants,
// shadow models and levels at once, between two frames, so trunk, crown and the three passes never
// mix. Until then, and for good if a kind fails, the game draws its own tree.
typedef struct {VegModel model, shadow; TreegenResult *source;} SeededTree;
static struct {
    SeededTree tree[TREE_VARIANTS];
    bool grown, ready, failed;
    unsigned next;  // upload progress: variant * 8 + level, shadow levels from 4
} seeded[TREEGEN_KINDS];
static int seeded_area=-1;
// Buffers of kinds the new area does not use. The GPU may still draw from them.
static struct {VkBuffer buffer; VmaAllocation memory; uint64_t seq;} seeded_dead[2*TREEGEN_KINDS*TREE_VARIANTS*CVM_LEVELS];
static unsigned seeded_ndead;

static bool veg_upload(VegModel *m, unsigned level);

static void seeded_bury(bool all) {
    uint64_t done=vk_completed_seq();
    unsigned left=0;
    for(unsigned i=0;i<seeded_ndead;++i){
        if(all || seeded_dead[i].seq<=done) vmaDestroyBuffer(g_vk.vma,seeded_dead[i].buffer,seeded_dead[i].memory);
        else seeded_dead[left++]=seeded_dead[i];
    }
    seeded_ndead=left;
}
static void seeded_drop(int kind) {
    for(int v=0;v<TREE_VARIANTS;++v) for(int s=0;s<2;++s){
        VegModel *m=s ? &seeded[kind].tree[v].shadow : &seeded[kind].tree[v].model;
        for(unsigned k=0;k<CVM_LEVELS;++k) if(m->buffer[k]){
            const RemasterLevel *l=&m->mesh.lod[k];
            veg_gpu_bytes-=((size_t)l->vertices*CVM_STRIDE+(l->wood+l->core+l->spray)*2+3)&~(size_t)3;
            seeded_dead[seeded_ndead].buffer=m->buffer[k];
            seeded_dead[seeded_ndead].memory=m->memory[k];
            seeded_dead[seeded_ndead++].seq=vk_pending_seq();
        }
    }
    memset(&seeded[kind],0,sizeof seeded[kind]);
    remaster_variety_forget(kind);
}
static void seeded_take(int kind) {
    bool failed;
    TreegenResult *r=remaster_variety_take(kind,&failed);
    seeded[kind].failed|=failed;
    if(!r) return;
    for(int v=0;v<TREE_VARIANTS;++v){
        SeededTree *t=&seeded[kind].tree[v];
        *t=(SeededTree){.model={.kind=VEG_TREE},.shadow={.kind=VEG_TREE},.source=r+v};
        snprintf(t->model.name,sizeof t->model.name,"%s %d",treegen_names[kind],v);
        snprintf(t->shadow.name,sizeof t->shadow.name,"%s %d shadow",treegen_names[kind],v);
        if(!remaster_mesh_read(&t->model.mesh,r[v].model,r[v].model_size) ||
           !remaster_mesh_read(&t->shadow.mesh,r[v].shadow,r[v].shadow_size)) seeded[kind].failed=true;
    }
    seeded[kind].grown=!seeded[kind].failed;
}
// Spread the uploads over frames. The meshes leave the main memory as soon as the GPU has them.
static size_t seeded_upload(int kind, size_t budget) {
    size_t used=0;
    while(used<budget && seeded[kind].next<TREE_VARIANTS*8){
        unsigned v=seeded[kind].next/8, k=seeded[kind].next%8;
        SeededTree *t=&seeded[kind].tree[v];
        VegModel *m=k<CVM_LEVELS ? &t->model : &t->shadow;
        if(k%CVM_LEVELS<m->mesh.count){
            if(!veg_upload(m,k%CVM_LEVELS)){
                seeded_drop(kind);
                seeded[kind].failed=true;
                return used;
            }
            used+=(size_t)m->mesh.lod[k%CVM_LEVELS].vertices*CVM_STRIDE;
        }
        if(++seeded[kind].next%8) continue;
        free(t->source->model);
        free(t->source->shadow);
        t->source->model=t->source->shadow=NULL;
    }
    if(seeded[kind].next==TREE_VARIANTS*8){
        seeded[kind].ready=true;
        LOG("[trees] %s ready, GPU=%zu MB\n",treegen_names[kind],veg_gpu_bytes>>20);
    }
    return used;
}
// Once per frame, also while an area loads. area is 0 to 5, or -1 outside the field.
static void seeded_begin(int area) {
    seeded_bury(false);
    if(area>=0 && area!=seeded_area){
        unsigned kinds=remaster_variety_kinds(area);
        for(int k=0;k<TREEGEN_KINDS;++k)
            if(kinds && seeded[k].ready && !(kinds>>k&1)) seeded_drop(k);
        for(int k=0;k<TREEGEN_KINDS;++k) if(seeded[k].failed) kinds&=~(1u<<k);
        remaster_variety_want(kinds);
        seeded_area=area;
    }
    size_t budget=8u<<20;
    for(int k=0;k<TREEGEN_KINDS;++k){
        if(!seeded[k].grown && !seeded[k].failed) seeded_take(k);
        if(!seeded[k].grown || seeded[k].ready || seeded[k].failed || !budget) continue;
        size_t used=seeded_upload(k,budget);
        budget=used<budget ? budget-used : 0;
    }
}
// A kind that no area list announced (story maps) is asked for by its first draw.
static bool seeded_ready(int kind) {
    if(!seeded[kind].ready && !seeded[kind].failed) remaster_variety_want(1u<<kind);
    return seeded[kind].ready;
}
static void seeded_shutdown(void) {
    for(int k=0;k<TREEGEN_KINDS;++k) if(seeded[k].grown) seeded_drop(k);
    seeded_bury(true);
    seeded_area=-1;
}
// The tree at a place and its matrix, for everything that is not a draw (leaves, particles).
static const TreegenResult *seeded_at(const char *name, float *world) {
    int kind=remaster_variety_kind(name);
    if(kind<0 || !seeded[kind].ready) return NULL;
    RemasterTreePick pick;
    remaster_variety_pick(seeded_area,kind,(const float (*)[16])world,1,&pick);
    remaster_variety_move(world,pick);
    return seeded[kind].tree[pick.variant].source;
}
// Own distances in metres. The shadow model is a separate, much lighter mesh with three levels.
static const float *veg_steps(const VegModel *m, bool shadow) {
    static const float picture[4]={25,55,110,.10f}, cast[4]={30,70,1000,0};
    return m->seeded ? (shadow ? cast : picture) : veg_frame[VEG_TREE].look[29];
}
static unsigned veg_levels(const VegModel *m, bool shadow) {
    return m->seeded ? (shadow ? 3 : CVM_LEVELS) : m->mesh.count;
}

static VegModel *veg_model(int kind, const char *name) {
    for (size_t i = 0; i < veg_count; ++i) {
        VegModel *m = &veg_models[i];
        if (m->kind != kind || strcmp(m->name, name)) continue;
        if (m->seeded) {
            return seeded_ready(m->seeded-1) ? m : NULL;
        }
        return m->mesh.count ? m : NULL;
    }
    if (veg_count == sizeof veg_models / sizeof *veg_models || strlen(name) >= sizeof veg_models[0].name) return NULL;
    VegModel *m = &veg_models[veg_count++];
    *m = (VegModel){.kind=kind};
    strcpy(m->name,name);
    if (kind == VEG_TREE) {
        if (!strncmp(name,"ground_",7)) m->palette = -1;
        if (!strcmp(name, "plants_area01_tree02")) m->palette = 1;
        if (!strcmp(name, "plants_area04_shrub02")) m->palette = 2;
        if (!strcmp(name, "plants_shrub03")) m->palette = 3;
        if (!strcmp(name, "plants_area02_tree01")) m->palette = 4;
        if (!strcmp(name, "plants_area02_tree09")) m->palette = 5;
        if (!strcmp(name, "plants_area02_tree02")) m->palette = 12;
        if (!strcmp(name, "plants_tree02")) m->palette = 6;
        if (!strcmp(name, "plants_tree03")) m->palette = 7;
        if (!strncmp(name, "plants_area04_tree", 18)) m->palette = 14;
        if (!strcmp(name, "plants_area05_tree01") || !strcmp(name, "plants_area05_tree03")) m->palette = 15;
        if (!strncmp(name, "plants_area03_tree", 18)) m->palette = 10;
        if (!strncmp(name, "plants_area05_shrub", 19) || !strcmp(name,"plants_area05_tree04")) m->palette = 11;
    }
    if (kind == VEG_TREE && remaster_variety_kind(name) >= 0) {
        m->seeded = 1+remaster_variety_kind(name);
        return seeded_ready(m->seeded-1) ? m : NULL;
    }
    char file[128];
    snprintf(file,sizeof file,"%s/%s.cvm",kind == VEG_TREE ? "trees" : "flowers",name);
    size_t n = 0;
    m->bytes = remaster_asset(kind,true,file,32u*1024*1024,&n);
    if (!remaster_mesh_read(&m->mesh,m->bytes,n)) {
        free(m->bytes);
        m->bytes = NULL;
        LOG("[remaster] invalid or missing %s, keeping original\n",file);
        return NULL;
    }
    for (uint32_t i = 0; i < m->mesh.lod[0].vertices; ++i) {
        float y;
        memcpy(&y,m->mesh.lod[0].vertex + CVM_STRIDE*i + 4,4);
        m->top = fmaxf(m->top,y);
    }
    veg_cpu_bytes += n;
    if (veg_trace) LOG("[remaster] loaded %s levels=%u CPU=%zu bytes\n",file,m->mesh.count,veg_cpu_bytes);
    return m;
}

// A single lighting snapshot for every pass. Take the previous complete
// field frame to avoid changing colour or wind between submission groups.
static struct {
    int area;
    bool valid;
    float sun[4], sky[4], dir[4], night;
} veg_light;

static bool veg_relative(float out[4], const float v[3]) {
    for (int i = 0; i < 3; ++i)
        if (!isfinite(v[i]) || v[i] < 0 || v[i] > 12) return false;
    float power = fmaxf(v[0], fmaxf(v[1], v[2]));
    out[3] = power;
    for (int i = 0; i < 3; ++i) out[i] = v[i] / fmaxf(power, .0001f);
    return true;
}

static void veg_sample_light(const Prog *p, int area) {
    if (veg_light.valid || p->hash[0] != 0x9a262f3648cd6b9cull || p->hash[1] != 0x2573f697bd117593ull) return;
    Range r = st.ubuf[1][0];
    if (!r.addr || r.size < 153*16) return;
    float buf[153][4];
    memcpy(buf,(const void *)(uintptr_t)r.addr,sizeof buf);
    float *dir = buf[73];
    float n = sqrtf(dir[0]*dir[0] + dir[1]*dir[1] + dir[2]*dir[2]);
    if (!(n >= .95f && n <= 1.05f)) return;
    float sun[3], sky[3];
    for (int i = 0; i < 3; ++i) {
        veg_light.dir[i] = -dir[i]/n;
        sun[i] = buf[37][i]/2.8f;
        float tint = buf[150][i] + (buf[152][i]-buf[150][i])*buf[152][3];
        sky[i] = buf[149][i]*buf[149][3]*buf[62][0]*tint/(i==2 ? 1.3804f : 1.6f);
    }
    if (!veg_relative(veg_light.sun,sun) || !veg_relative(veg_light.sky,sky)) return;
    veg_light.dir[3] = 1;
    veg_light.night = fminf(1,fmaxf(0,(.55f-veg_light.sky[3])/.33f));
    veg_light.area = area;
    veg_light.valid = true;
}


static bool veg_begin(const RemasterFrame *scene) {
    bool trees_on = remaster_on("trees");
    remaster_variety_enable(trees_on);
    if (trees_on) seeded_begin(scene->time[3] && scene->time[2] > 0 ? (int)scene->time[2]%6 : -1);
    else seeded_bury(false);
    static bool initialized;
    static const char *compare;
    static unsigned poll;
    static bool original;
    if (!initialized) {
        const char *test = getenv("CEUS_VEG_TEST");
        veg_capture = test && !strcmp(test,"capture");
        compare = getenv("CEUS_TREE_COMPARE");
        veg_pink = test && !strcmp(test,"pink");
        veg_trace = veg_capture || getenv("CEUS_VEG_TRACE") != NULL;
        initialized = true;
    }
    // An optional file switch for matched captures without reloading a save.
    if (compare && *compare && (poll++ & 7u) == 0) {
        FILE *f = fopen(compare, "rb");
        bool next = f && fgetc(f) == '0';
        if (f) fclose(f);
        if (original != next) LOG("[remaster] tree comparison %s\n",next ? "original" : "painted");
        original = next;
    }
    memset(veg_span,0,sizeof veg_span);
    for (int k = 1; k <= 2; ++k) {
        static bool warned[3];
        bool enabled = remaster_on(k == VEG_TREE ? "trees" : "flowers") && scene->time[3] && scene->time[2] > 0;
        if (k == VEG_TREE && original) enabled = false;
        veg_active[k] = enabled && (veg_capture || remaster_veg_frame(&veg_frame[k], k, scene, grass_active ? &grass_data : NULL));
        if (enabled && !veg_active[k] && !warned[k]) {
            warned[k] = true;
            LOG("[remaster] missing or invalid vegetation look %d, keeping original\n",k);
        }
        if (veg_capture) continue;
        if (veg_active[k] && veg_light.valid && veg_light.area == (int)scene->time[2]) {
            memcpy(veg_frame[k].sunDir,veg_light.dir,16);
            memcpy(veg_frame[k].sun,veg_light.sun,16);
            memcpy(veg_frame[k].sky,veg_light.sky,16);
            veg_frame[k].eye[3] = veg_light.night;
        }
        if (veg_active[k] && veg_pink) veg_frame[k].debug[0] = 1;
        if (veg_active[k] && k == VEG_FLOWER) {
            remaster_flower_frame(&veg_frame[k]);
            remaster_flower_wind(&veg_frame[k], grass_active ? &grass_data : NULL);
        }
    }
    for (size_t i = 0; i < veg_count; ++i) {
        VegModel *m = &veg_models[i];
        remaster_warm_frame(&m->warm,veg_active[m->kind],m->kind == VEG_TREE);
    }
    veg_light.valid = false;
    return !veg_capture && (veg_active[1] || veg_active[2]);
}

static VtxLayout veg_layout(int kind) {
    (void)kind;
    VtxLayout v = {0};
    const uint32_t offsets[] = {0,12,24,40,52,0,16,32,48};
    v.stride[0] = v.stride[1] = 64;
    v.divisor[1] = 1;
    for (int i = 0; i < 9; ++i) {
        v.attr_mask |= 1u << i;
        v.attr_fmt[i] = i == 2 || i >= 5 ? VK_FORMAT_R32G32B32A32_SFLOAT : VK_FORMAT_R32G32B32_SFLOAT;
        v.attr_off[i] = offsets[i];
        v.attr_bind[i] = i >= 5;
        v.used_streams |= 1u << v.attr_bind[i];
    }
    return v;
}

// Upload before committing to the replacement pipeline. A failed allocation
// leaves the original draw intact. The upload command buffer runs first and
// vk_submit_extra ends it with a barrier for all subsequent vertex/index reads.
static bool veg_upload(VegModel *m, unsigned level) {
    if (m->failed) return false;
    if (m->buffer[level]) return true;
    const RemasterLevel *l = &m->mesh.lod[level];
    VkDeviceSize bytes = (VkDeviceSize)l->vertices*CVM_STRIDE + (l->wood+l->core+l->spray)*2;
    VkDeviceSize padded = (bytes+3) & ~(VkDeviceSize)3;
    VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = padded,
        .usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE,
                                  .requiredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT};
    VkBuffer buffer;
    VmaAllocation memory;
    if (vmaCreateBuffer(g_vk.vma,&bi,&ai,&buffer,&memory,NULL) != VK_SUCCESS) {
        m->failed = true;
        LOG("[remaster] cannot upload %s level %u, keeping original\n",m->name,level);
        return false;
    }
    // CVM vertices and indices are contiguous. A triangle may end on a
    // two-byte boundary, so zero the tail instead of reading past the file.
    VkSpan staging = vk_transient(padded,16);
    memcpy(staging.ptr,l->vertex,bytes);
    memset((uint8_t *)staging.ptr+bytes,0,padded-bytes);
    VkBufferCopy cp = {staging.off,0,padded};
    rec_CmdCopyBuffer(vk_upload_cmd(),staging.buf,buffer,1,&cp);
    m->buffer[level] = buffer;
    m->memory[level] = memory;
    veg_gpu_bytes += (size_t)padded;
    if (veg_trace) LOG("[remaster] uploaded %s level %u GPU=%zu bytes\n",m->name,level,veg_gpu_bytes);
    return true;
}

static bool veg_prepare(const VegDraw *d) {
    VegModel *m = d->model;
    if (m->failed) return false;
    if (m->seeded) return true;  // (every level is on the GPU)
    unsigned used = 0;
    if (m->kind == VEG_TREE) {
        for (unsigned k = 0; k < m->mesh.count; ++k)
            if (veg_batch.count[k]) used |= 1u << k;
    } else {
        const float *eye = veg_frame[VEG_FLOWER].eye;
        unsigned levels = veg_frame[VEG_FLOWER].debug[0] == 1 ? 1 : m->mesh.count;
        for (unsigned i = 0; i < d->count; ++i)
            used |= 1u << remaster_detail_lod(eye,d->detail+i*16,levels);
    }
    for (unsigned k = 0; k < m->mesh.count; ++k) {
        if ((used & (1u << k)) && !veg_upload(m,k)) return false;
    }
    return true;
}

static void veg_emit(VkCommandBuffer cb, const VegDraw *d, unsigned level, unsigned first, unsigned count) {
    VegModel *m = d->model;
    RemasterLevel *l = &m->mesh.lod[level];
    bool crown = d->part.part != TREE_TRUNK, wood = d->part.part != TREE_CROWN;
    bool shadow = m->kind == VEG_TREE && d->part.pass == 1;
    bool cards = crown && (!shadow || level == 0 || !l->core) && l->spray;
    bool filler = crown && !(shadow && cards) && l->core;
    uint32_t start = wood ? 0 : l->wood;
    uint32_t end = l->wood + (filler ? l->core : 0);
    // Only a one-part shrub with a skipped core needs two ranges.
    bool split = wood && l->wood && cards && l->core && !filler;
    if (cards && !split) {
        if (!filler) start = l->wood + l->core;
        if (wood && !l->core) start = 0;
        end = l->wood + l->core + l->spray;
    }
    if (end <= start || !count) return;
    VkDeviceSize offset = 0;
    rec_CmdBindVertexBuffers(cb,0,1,&m->buffer[level],&offset);
    ss.known &= ~SS_IB;
    rec_CmdBindIndexBuffer(cb,m->buffer[level],l->vertices*CVM_STRIDE,VK_INDEX_TYPE_UINT16);
    rec_CmdDrawIndexed(cb,end-start,count,start,0,first);
    if (split) rec_CmdDrawIndexed(cb,l->spray,count,l->wood+l->core,0,first);
}

// The tree's stiffness in the wind for the shader, by its height in the world: 1 + 0 (lively) to 1 (massive) in the
// last matrix cell, which is 1 for everything else (leaves on the ground, undergrowth, debris). From the whole model,
// not the level or the part, so wood, crown, shadow and both sides of a level change move as one.
static void veg_stiffen(float m[16], double top) {
    m[15] = 1 + remaster_tree_stiffness((float)top * sqrtf(m[4]*m[4] + m[5]*m[5] + m[6]*m[6]));
}

// One level of a seeded kind: sort the instances by variant, one draw for each.
static void seeded_draw(VkCommandBuffer cb, const VegDraw *d, unsigned level, float (*world)[16], unsigned n) {
    static float ordered[CVM_MAX_WORLD][16];
    static RemasterTreePick pick[CVM_MAX_WORLD];
    int kind = d->model->seeded-1;
    unsigned first[TREE_VARIANTS+1] = {0}, next[TREE_VARIANTS];
    remaster_variety_pick((int)veg_frame[VEG_TREE].time[2]%6,kind,(const float (*)[16])world,n,pick);
    for (unsigned i = 0; i < n; ++i) ++first[pick[i].variant+1];
    for (unsigned v = 0; v < TREE_VARIANTS; ++v) next[v] = first[v+1] += first[v];
    for (unsigned i = n; i--;) {
        float *m = ordered[--next[pick[i].variant]];
        memcpy(m,world[i],64);
        remaster_variety_move(m,pick[i]);
        m[11] = 2;  // marks a seeded tree for the shader: all its shadow cards cast, and it sways more
        veg_stiffen(m,seeded[kind].tree[pick[i].variant].source->top);
    }
    VkSpan s = vk_transient_copy(ordered,n*64,16);
    VkDeviceSize offset = s.off;
    rec_CmdBindVertexBuffers(cb,1,1,&s.buf,&offset);
    for (unsigned v = 0; v < TREE_VARIANTS; ++v) {
        if (first[v+1] == first[v]) continue;
        VegDraw draw = *d;
        draw.model = d->part.pass == 1 ? &seeded[kind].tree[v].shadow : &seeded[kind].tree[v].model;
        veg_emit(cb,&draw,level,first[v],first[v+1]-first[v]);
    }
}

static void veg_draw(VkCommandBuffer cb, const VegDraw *d) {
    // Snow and layered crowns can cover two source draws. Only suppress
    // the second draw after its replacement pipeline is ready.
    if (d->part.secondary) return;
    ss.vb_known &= ~3u;
    if (d->model->kind == VEG_FLOWER) {
        const float *eye = veg_frame[VEG_FLOWER].eye;
        unsigned levels = veg_frame[VEG_FLOWER].debug[0] == 1 ? 1 : d->model->mesh.count;
        for (uint32_t start = 0, i; start < d->count; start = i) {
            unsigned k = remaster_detail_lod(eye,d->detail + start*16,levels);
            for (i = start+1; i < d->count && remaster_detail_lod(eye,d->detail + i*16,levels) == k; ++i) {}
            veg_emit(cb,d,k,d->first+start,i-start);
        }
    } else {
        // The second affine column has a zero W. Keep the camera fade
        // in the first column and pass the pigment variant in the second.
        bool shadow = d->part.pass == 1;
        for (unsigned k = 0; k < veg_levels(d->model,shadow); ++k) {
            unsigned n = veg_batch.count[k];
            if (!n) continue;
            float (*world)[16] = &veg_batch.world[veg_batch.first[k]];
            if (d->model->palette)
                for (unsigned i = 0; i < n; ++i) world[i][7] = (float)d->model->palette;
            if (d->model->seeded) { seeded_draw(cb,d,k,world,n); continue; }
            for (unsigned i = 0; i < n; ++i) veg_stiffen(world[i],d->model->top);
            VkSpan s = vk_transient_copy(world,n*64,16);
            VkDeviceSize offset = s.off;
            rec_CmdBindVertexBuffers(cb,1,1,&s.buf,&offset);
            veg_emit(cb,d,k,0,n);
        }
    }
}

const RemasterMesh *remaster_tree_mesh(const char *name) {
    VegModel *m = name && *name ? veg_model(VEG_TREE,name) : NULL;
    return m && !m->seeded ? &m->mesh : NULL;
}
const TreegenResult *remaster_tree_seeded(const char *name, float world[16]) { return seeded_at(name,world); }

// Capture the small set of candidate lighting rows once per second. Both
// stage slots are checked separately until a live trace confirms the source.
static void veg_trace_light(uint64_t frame, const Prog *p) {
    static uint64_t next[4];
    if (frame < next[0] && frame < next[1] && frame < next[2] && frame < next[3]) return;
    bool known = p->hash[0] == 0xc9f226cead03c106ull || p->hash[0] == 0x9a262f3648cd6b9cull;
    switch (p->hash[1]) {
        case 0x6c6c09bef447880dull: case 0x15ee6e4857b85604ull: case 0xd072f083a59d8e6bull:
        case 0x3c8edff180bb8b01ull: case 0x3386cff3e716f8c9ull: case 0x6ec8fe7b3ffaefadull:
        case 0x9d20f6ec71837694ull: case 0xfa690ee422e8505full: case 0x8be564cd92b22678ull:
        case 0x9d6abab9f578d725ull: case 0x1a0548fe9491dcadull: known = true; break;
    }
    if (!known) return;
    for (int stage = 0; stage < 2; ++stage) {
        Range r = st.ubuf[stage][0], mat = st.ubuf[1][7-3];
        int slot = stage + (r.size >= 153*16 ? 2 : 0);
        if (frame < next[slot] || !r.addr || r.size < 74*16) continue;
        unsigned category = 0;
        if (mat.addr && mat.size >= 24*16) {
            float c;
            memcpy(&c,(const uint8_t *)(uintptr_t)mat.addr + 23*16+8,4);
            if (c >= 0 && c < 8) category = (unsigned)c;
        }
        const unsigned rows[] = {36+category,62,73,149,150,152};
        char line[640] = {0};
        size_t off = 0;
        for (unsigned i = 0; i < sizeof rows/sizeof *rows; ++i) {
            if (r.size < 16*(rows[i]+1)) break;
            float t[4];
            memcpy(t,(const uint8_t *)(uintptr_t)r.addr+16*rows[i],16);
            int n = snprintf(line+off,sizeof line-off," %u=(%.5g %.5g %.5g %.5g)",rows[i],t[0],t[1],t[2],t[3]);
            if (n < 0 || (size_t)n >= sizeof line-off) break;
            off += n;
        }
        LOG("[remaster] light frame=%llu fs=%016llx stage=%d bytes=%llu%s\n",
            (unsigned long long)frame,(unsigned long long)p->hash[1],stage,(unsigned long long)r.size,line);
        next[slot] = frame+60;
    }
}
