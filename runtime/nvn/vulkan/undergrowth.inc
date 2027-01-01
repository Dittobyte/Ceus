// The first painted-grass or terrain/tree camera draw of each camera pass supplies
// the game's view, pressure map, light category and depth state. No shadow-map draws.
static RemasterUndergrowth understory;
static unsigned understory_passes;
static bool understory_built;
static int understory_amount, understory_radius;

static void understory_begin(void) {
    static const char *compare;
    static bool initialized;
    static int test_amount = -1, test_radius, test_bushes = -1;
    static unsigned poll;
    understory.count = understory_passes = understory_amount = 0;
    understory_built = false;
    int amount = remaster_undergrowth_amount(), radius = remaster_undergrowth_distance();
    if (!grass_active || !veg_active[VEG_TREE] || veg_capture || grass_data.debug[0] != 0) return;
    if (!initialized) {
        compare = getenv("CEUS_UNDERGROWTH_COMPARE");
        initialized = true;
    }
    if (compare && *compare && !(poll++ & 7)) {
        FILE *f = fopen(compare,"rb");
        int a, r, b = -1;
        int n = f ? fscanf(f,"%d %d %d",&a,&r,&b) : 0;
        if (n >= 2 && a >= 0 && a <= 200 && r >= 2 && r <= 20) {
            test_amount = a;
            test_radius = r;
            test_bushes = (n == 3 && (b == 0 || b == 1)) ? b : -1;
        } else {
            test_amount = -1;
            test_bushes = -1;
        }
        if (f) fclose(f);
    }
    remaster_undergrowth_bushes_override(test_bushes);
    if (test_amount >= 0) {
        amount = test_amount;
        radius = test_radius;
    }
    understory_amount = amount;
    understory_radius = radius;
}

static Pipe *understory_prepare(Pipe *base) {
    // Never draw undergrowth into a shadow-map depth array.
    NvnTexture *z = st.rt.depth;
    if (z && z->target == 4 && z->depth >= 2 && z->depth <= 4 && z->width == z->height)
        return NULL;
    bool color = (base->k.write_mask[0] | base->k.write_mask[1] | base->k.write_mask[2] |
                  base->k.write_mask[3] | base->k.write_mask[4]) != 0;
    const ShaderInfo *fs = base->k.prog->fi;
    if (!fs || (color ? (fs->out_mask & 0xfffffu) != 0xfffffu : fs->out_mask != 0)) return NULL;
    unsigned pass = color ? 1 : 2;
    if (!understory_amount || (understory_passes & pass)) return NULL;
    if (!understory_built) {
        Range view = st.ubuf[0][1];
        float vp[16];
        if (!view.addr || view.size < sizeof vp) return NULL;
        memcpy(vp,(const void *)(uintptr_t)view.addr,sizeof vp);
        uint64_t start = veg_trace ? SDL_GetTicksNS() : 0;
        remaster_undergrowth(&understory,&grass_data,vp,understory_amount,understory_radius);
        understory_built = true;
        if (veg_trace && remaster_frame_id % 30 == 0) {
            unsigned bushes = understory.first[UNDERGROWTH_TYPES] - understory.first[UNDERGROWTH_BUSH_FIRST];
            LOG("[remaster] undergrowth %u plants (%u bushes), %.3f ms CPU\n",
                understory.count,bushes,(SDL_GetTicksNS()-start)*1e-6);
        }
    }
    if (!understory.count || !veg_texture(VEG_TREE)) {
        understory_passes |= pass;
        return NULL;
    }
    Pipe *pipe = remaster_pipeline(base,NULL,NULL,VEG_TREE,UNDERGROWTH_PASS);
    if (pipe == base) return NULL;
    understory_passes |= pass;
    for (int i = 0; i < UNDERGROWTH_TYPES; i++) {
        if (understory.first[i+1] == understory.first[i]) continue;
        VegModel *m = veg_model(VEG_TREE,remaster_plant_models[i]);
        if (m) veg_upload(m,0);
    }
    return pipe;
}

static void scenery_bind(VkCommandBuffer cb, Pipe *pipe, VkSpan instances) {
    Prog *p = pipe->k.prog;
    uint32_t offsets[2 * MAX_BIND], n = 0;
    VkDescriptorSet sets[2];
    sets[0] = stage_set(p,p->set_layout[0],0,0,p->vi,NULL,NULL,0,0,0,NULL,offsets,&n,0);
    sets[1] = stage_set(p,p->set_layout[1],1,1,p->fi,NULL,NULL,0,0,0,NULL,offsets,&n,0);
    rec_CmdBindPipelineObj(cb,VK_PIPELINE_BIND_POINT_GRAPHICS,pipe);
    VtxLayout v = veg_layout(VEG_TREE);
    if (g_vk.vids) set_vertex_input(cb,&v);
    rec_CmdBindDescriptorSets(cb,VK_PIPELINE_BIND_POINT_GRAPHICS,p->layout,0,2,sets,n,n ? offsets : NULL);
    rec_CmdBindVertexBuffers(cb,1,1,&instances.buf,&instances.off);
}

static void scenery_resume(VkCommandBuffer cb, Pipe *resume, const VtxLayout *layout) {
    // The caller binds the original descriptor sets and index buffer next.
    ss.vb_known &= ~3u;
    rec_CmdBindPipelineObj(cb,VK_PIPELINE_BIND_POINT_GRAPHICS,resume);
    if (g_vk.vids) set_vertex_input(cb,layout);
}

static void understory_draw(VkCommandBuffer cb, Pipe *pipe, Pipe *grass, const VtxLayout *layout,
                            VkCullModeFlags old_cull, VkPrimitiveTopology old_topo, VkBool32 old_pre) {
    VkSpan instances = vk_transient_copy(understory.world,64*understory.count,16);
    if (g_gpuprof_frame && gp_n) gp_mark(cb,"undergrowth %u plants",understory.count);
    scenery_bind(cb,pipe,instances);
    if (!g_vkc.no_eds1) {
        rec_CmdSetCullMode(cb,VK_CULL_MODE_NONE);
        rec_CmdSetPrimitiveTopology(cb,VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
        if (!g_vkc.no_eds2) rec_CmdSetPrimitiveRestartEnable(cb,VK_FALSE);
    }
    for (int i = 0; i < UNDERGROWTH_TYPES; ++i) {
        unsigned first = understory.first[i], count = understory.first[i+1]-first;
        if (!count) continue;
        VegModel *m = veg_model(VEG_TREE,remaster_plant_models[i]);
        if (!m || !m->buffer[0]) continue;
        VegDraw draw = {.model=m,.part={.part=TREE_ALL}};
        veg_emit(cb,&draw,0,first,count);
    }
    if (g_gpuprof_frame && gp_n) gp_mark(cb,"resume grass");
    scenery_resume(cb,grass,layout);
    if (!g_vkc.no_eds1) {
        rec_CmdSetCullMode(cb,old_cull);
        rec_CmdSetPrimitiveTopology(cb,old_topo);
        if (!g_vkc.no_eds2) rec_CmdSetPrimitiveRestartEnable(cb,old_pre);
    }
}
