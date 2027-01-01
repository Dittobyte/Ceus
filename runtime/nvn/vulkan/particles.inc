// Included by exec.c. All mutable state belongs to the rendering thread.
#include "../../remaster/remaster_particles.h"

extern char *remaster_particles_source(bool vertex);
extern void remaster_particles_scene(ParticleView *view);
static TexBackend remaster_depth;

static struct {
    bool tried, ready, failed;
    VkShaderModule vs, fs;
    VkDescriptorSetLayout dsl;
    VkPipelineLayout layout;
    VkBuffer patch_buf;
    VmaAllocation patch_mem;
    uint64_t patch_serial;
    VkSampler depth_sampler;
    VkImage dummy_img;
    VmaAllocation dummy_mem;
    VkImageView dummy_view;
    VkSampler dummy_sampler;
    struct {
        uint32_t ncolor;
        VkFormat cfmt[8], dfmt, sfmt;
        VkCompareOp dop;
        VkPipeline pipe;
    } pipes[4];
    unsigned npipes;

    ParticleState state;
    bool drawn, saw_water, has_vp, has_light;
    VkCompareOp depth_op;
    NvnTexture *main_color, *main_depth;
    float vp[16];
    float fog[4], limits[4];
    float sun[4], sky[4], dir[4], night;
    int light_area;
    uint64_t revision;
    int last_area;
} g_part;

static void particles_shutdown(void) {
    for (unsigned i = 0; i < g_part.npipes; ++i)
        if (g_part.pipes[i].pipe) vkDestroyPipeline(g_vk.dev, g_part.pipes[i].pipe, NULL);
    if (g_part.layout) vkDestroyPipelineLayout(g_vk.dev, g_part.layout, NULL);
    if (g_part.dsl) vkDestroyDescriptorSetLayout(g_vk.dev, g_part.dsl, NULL);
    if (g_part.vs) vkDestroyShaderModule(g_vk.dev, g_part.vs, NULL);
    if (g_part.fs) vkDestroyShaderModule(g_vk.dev, g_part.fs, NULL);
    if (g_part.patch_buf) vmaDestroyBuffer(g_vk.vma, g_part.patch_buf, g_part.patch_mem);
    if (g_part.depth_sampler) vkDestroySampler(g_vk.dev, g_part.depth_sampler, NULL);
    if (g_part.dummy_sampler) vkDestroySampler(g_vk.dev, g_part.dummy_sampler, NULL);
    if (g_part.dummy_view) vkDestroyImageView(g_vk.dev, g_part.dummy_view, NULL);
    if (g_part.dummy_img) vmaDestroyImage(g_vk.vma, g_part.dummy_img, g_part.dummy_mem);
    memset(&g_part, 0, sizeof g_part);
}

static bool particles_init(void) {
    if (g_part.tried) return g_part.ready;
    g_part.tried = true;
    char *vsrc = remaster_particles_source(true);
    char *fsrc = remaster_particles_source(false);
    if (!vsrc || !fsrc) { free(vsrc); free(fsrc); g_part.failed = true; return false; }
    size_t nv = 0, nf = 0;
    uint32_t *sv = vk_glsl_to_spirv(vsrc, STAGE_VERTEX, "remaster_particles", &nv);
    uint32_t *sf = sv ? vk_glsl_to_spirv(fsrc, STAGE_FRAGMENT, "remaster_particles", &nf) : NULL;
    free(vsrc); free(fsrc);
    if (!sv || !sf) {
        free(sv); free(sf);
        LOG("[remaster] particles shader compile failed, skipping\n");
        g_part.failed = true;
        return false;
    }
    VkShaderModuleCreateInfo vmi = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = nv * 4, .pCode = sv};
    VkShaderModuleCreateInfo fmi = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = nf * 4, .pCode = sf};
    bool ok = vkCreateShaderModule(g_vk.dev, &vmi, NULL, &g_part.vs) == VK_SUCCESS &&
              vkCreateShaderModule(g_vk.dev, &fmi, NULL, &g_part.fs) == VK_SUCCESS;
    free(sv); free(sf);
    if (!ok) { g_part.failed = true; return false; }

    VkDescriptorSetLayoutBinding binds[5] = {
        {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, NULL},
        {1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, NULL},
        {2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL},
        {3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, NULL},
        {4, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL},
    };
    VkDescriptorSetLayoutCreateInfo dli = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                           .bindingCount = 5, .pBindings = binds};
    if (vkCreateDescriptorSetLayout(g_vk.dev, &dli, NULL, &g_part.dsl) != VK_SUCCESS) { g_part.failed = true; return false; }
    VkPipelineLayoutCreateInfo pli = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                      .setLayoutCount = 1, .pSetLayouts = &g_part.dsl};
    if (vkCreatePipelineLayout(g_vk.dev, &pli, NULL, &g_part.layout) != VK_SUCCESS) { g_part.failed = true; return false; }

    VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = sizeof g_part.state.patch,
        .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    if (vmaCreateBuffer(g_vk.vma, &bi, &ai, &g_part.patch_buf, &g_part.patch_mem, NULL) != VK_SUCCESS) {
        g_part.failed = true;
        return false;
    }

    VkSamplerCreateInfo dsi = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = VK_FILTER_NEAREST, .minFilter = VK_FILTER_NEAREST,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
    if (vkCreateSampler(g_vk.dev, &dsi, NULL, &g_part.depth_sampler) != VK_SUCCESS) { g_part.failed = true; return false; }

    // 1x1 white fallback texture (used if leaf atlas or depth snapshot is absent)
    VkImageCreateInfo ici = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
        .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = {1, 1, 1}, .mipLevels = 1, .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT, .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
    if (vmaCreateImage(g_vk.vma, &ici, &ai, &g_part.dummy_img, &g_part.dummy_mem, NULL) != VK_SUCCESS) {
        g_part.failed = true; return false;
    }
    VkImageViewCreateInfo ivi = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = g_part.dummy_img,
        .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = ici.format,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    if (vkCreateImageView(g_vk.dev, &ivi, NULL, &g_part.dummy_view) != VK_SUCCESS) { g_part.failed = true; return false; }
    if (vkCreateSampler(g_vk.dev, &dsi, NULL, &g_part.dummy_sampler) != VK_SUCCESS) { g_part.failed = true; return false; }
    uint32_t white = 0xFFFFFFFFu;
    VkSpan s = vk_transient_copy(&white, 4, 4);
    VkCommandBuffer ucb = vk_upload_cmd();
    vk_image_init_layout(ucb, g_part.dummy_img, VK_IMAGE_ASPECT_COLOR_BIT);
    VkBufferImageCopy cp = {.bufferOffset = s.off, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {1, 1, 1}};
    rec_CmdCopyBufferToImage(ucb, s.buf, g_part.dummy_img, VK_IMAGE_LAYOUT_GENERAL, 1, &cp);

    g_part.ready = true;
    LOG("[remaster] ambient particles pipeline ready\n");
    return true;
}

static VkPipeline particles_pipeline(void) {
    VkCompareOp dop = g_part.depth_op ? g_part.depth_op : VK_COMPARE_OP_GREATER_OR_EQUAL;
    for (unsigned i = 0; i < g_part.npipes; ++i) {
        if (g_part.pipes[i].ncolor == pass_ncolor && g_part.pipes[i].dfmt == pass_depth &&
            g_part.pipes[i].sfmt == pass_stencil && g_part.pipes[i].dop == dop &&
            !memcmp(g_part.pipes[i].cfmt, pass_color, pass_ncolor * sizeof(VkFormat)))
            return g_part.pipes[i].pipe;
    }
    if (g_part.npipes >= 4 || !pass_ncolor) return VK_NULL_HANDLE;
    VkPipelineShaderStageCreateInfo stages[2] = {
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT,
         .module = g_part.vs, .pName = "main"},
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
         .module = g_part.fs, .pName = "main"},
    };
    VkPipelineVertexInputStateCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP};
    VkPipelineViewportStateCreateInfo vs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1, .scissorCount = 1};
    VkPipelineRasterizationStateCreateInfo rs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE, .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE,
        .lineWidth = 1.0f};
    VkPipelineMultisampleStateCreateInfo ms = {.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    VkPipelineDepthStencilStateCreateInfo ds = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
        .depthTestEnable = VK_TRUE, .depthWriteEnable = VK_FALSE, .depthCompareOp = dop};
    VkPipelineColorBlendAttachmentState cba[8] = {0};
    cba[0] = (VkPipelineColorBlendAttachmentState){
        .blendEnable = VK_TRUE,
        .srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA,
        .dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
        .colorBlendOp = VK_BLEND_OP_ADD,
        .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE,
        .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
        .alphaBlendOp = VK_BLEND_OP_ADD,
        .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT,
    };
    VkPipelineColorBlendStateCreateInfo cb = {.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = pass_ncolor, .pAttachments = cba};
    VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dy = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .dynamicStateCount = 2, .pDynamicStates = dyn};
    VkPipelineRenderingCreateInfo ri = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
        .colorAttachmentCount = pass_ncolor, .pColorAttachmentFormats = pass_color,
        .depthAttachmentFormat = pass_depth, .stencilAttachmentFormat = pass_stencil};
    VkGraphicsPipelineCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &ri,
        .stageCount = 2, .pStages = stages, .pVertexInputState = &vi, .pInputAssemblyState = &ia,
        .pViewportState = &vs, .pRasterizationState = &rs, .pMultisampleState = &ms,
        .pDepthStencilState = &ds, .pColorBlendState = &cb, .pDynamicState = &dy, .layout = g_part.layout};
    VkPipeline p = VK_NULL_HANDLE;
    if (vkCreateGraphicsPipelines(g_vk.dev, g_vk.pcache, 1, &pi, NULL, &p) != VK_SUCCESS) {
        LOG("[remaster] particles pipeline creation failed\n");
        return VK_NULL_HANDLE;
    }
    unsigned slot = g_part.npipes++;
    g_part.pipes[slot].ncolor = pass_ncolor;
    memcpy(g_part.pipes[slot].cfmt, pass_color, pass_ncolor * sizeof(VkFormat));
    g_part.pipes[slot].dfmt = pass_depth;
    g_part.pipes[slot].sfmt = pass_stencil;
    g_part.pipes[slot].dop = dop;
    g_part.pipes[slot].pipe = p;
    return p;
}

static void particles_begin(void) {
    g_part.drawn = false;
    g_part.saw_water = false;
    g_part.has_vp = false;
    g_part.main_color = NULL;
    g_part.main_depth = NULL;
}

static void particles_note_light(const Prog *p, int area) {
    if (p->hash[0] != 0x9a262f3648cd6b9cull || p->hash[1] != 0x2573f697bd117593ull) return;
    if (st.rt.ncolor >= 1 && st.rt.color[0]) g_part.main_color = st.rt.color[0];
    Range r = st.ubuf[1][0];
    if (!r.addr || r.size < 153 * 16) return;
    float buf[153][4];
    memcpy(buf, (const void *)(uintptr_t)r.addr, sizeof buf);
    memcpy(g_part.fog, buf[63], 16);
    memcpy(g_part.limits, buf[64], 16);
    float *dir = buf[73];
    float n = sqrtf(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
    if (!(n >= .95f && n <= 1.05f)) return;
    float sun[3], sky[3];
    for (int i = 0; i < 3; ++i) {
        g_part.dir[i] = -dir[i] / n;
        sun[i] = buf[37][i] / 2.8f;
        float tint = buf[150][i] + (buf[152][i] - buf[150][i]) * buf[152][3];
        sky[i] = buf[149][i] * buf[149][3] * buf[62][0] * tint / (i == 2 ? 1.3804f : 1.6f);
    }
    if (!veg_relative(g_part.sun, sun) || !veg_relative(g_part.sky, sky)) return;
    g_part.dir[3] = 1.f;
    g_part.night = fminf(1.f, fmaxf(0.f, (.55f - g_part.sky[3]) / .33f));
    g_part.light_area = area;
    g_part.has_light = true;
}

static bool particles_is_water_fs(uint64_t fs) {
    return fs == 0x15ee6e4857b85604ull || fs == 0xfa690ee422e8505full || fs == 0x9d20f6ec71837694ull ||
           fs == 0x3386cff3e716f8c9ull || fs == 0xd072f083a59d8e6bull || fs == 0x6ec8fe7b3ffaefadull ||
           fs == 0x1a0548fe9491dcadull || fs == 0x3c8edff180bb8b01ull || fs == 0x8be564cd92b22678ull ||
           fs == 0x9d6abab9f578d725ull;
}

static void particles_note_draw(const Prog *pr) {
    if (!remaster_particles_amount()) return;
    bool is_water = particles_is_water_fs(pr->hash[1]);
    bool is_world = is_water || remaster_plant(pr->hash[0], pr->hash[1]) != NULL;
    if (st.rt.depth && st.rt.depth->width >= 1280) {
        if (!g_part.main_depth) g_part.main_depth = st.rt.depth;
        // ha_water always binds RT_MainColor (M+490) at color[0] and MainDepth (M+4a0) at depth.
        if (is_water && st.rt.ncolor >= 1 && st.rt.color[0]) {
            g_part.main_color = st.rt.color[0];
            g_part.main_depth = st.rt.depth;
        }
        if (is_world && st.ds[0]) {
            VkCompareOp op = compare_fn(st.ds[2]);
            if (op == VK_COMPARE_OP_GREATER || op == VK_COMPARE_OP_GREATER_OR_EQUAL ||
                op == VK_COMPARE_OP_LESS || op == VK_COMPARE_OP_LESS_OR_EQUAL)
                g_part.depth_op = op;
        }
        if (is_world && st.ubuf[0][1].addr && st.ubuf[0][1].size >= 64) {
            float m[16];
            memcpy(m, (const void *)(uintptr_t)st.ubuf[0][1].addr, 64);
            if (isfinite(m[0]) && isfinite(m[15]) && fabsf(m[0]) > 0.01f && fabsf(m[5]) > 0.01f) {
                if (pr->vkey.flip_x) for (int c = 0; c < 4; ++c) m[c * 4 + 0] = -m[c * 4 + 0];
                // Our viewport uses positive height (0..pass_h, Y-down), so world +Y up requires m[5] < 0.
                if (m[5] > 0.0f) for (int c = 0; c < 4; ++c) m[c * 4 + 1] = -m[c * 4 + 1];
                if (pr->vkey.depth_minus_one) for (int c = 0; c < 4; ++c) m[c * 4 + 2] = 0.5f * (m[c * 4 + 2] + m[c * 4 + 3]);
                memcpy(g_part.vp, m, 64);
                g_part.has_vp = true;
            }
        }
    }
    if (is_water) g_part.saw_water = true;
}

static void particles_emit(VkCommandBuffer cb) {
    if (!particles_init()) return;

    int area = (int)remaster_data.time[2];
    if (area != g_part.last_area) {
        g_part.last_area = area;
        g_part.revision++;
    }

    RemasterVegetation v = {0};
    if (veg_active[VEG_TREE]) {
        v = veg_frame[VEG_TREE];
    } else {
        memcpy(v.time, remaster_data.time, 16);
        memcpy(v.eye, remaster_data.eye, 12);
        if (grass_active) {
            memcpy(v.look[30], grass_data.wind, 16);
            v.look[31][0] = grass_data.blade_shade[3];
        }
    }
    if (g_part.light_area == area) {
        memcpy(v.sunDir, g_part.dir, 16);
        memcpy(v.sun, g_part.sun, 16);
        memcpy(v.sky, g_part.sky, 16);
        v.eye[3] = g_part.night;
    }

    ParticleView view = {0};
    remaster_particles_scene(&view);
    view.revision = g_part.revision;
    memcpy(view.vp, g_part.vp, 64);
    memcpy(view.fog, g_part.fog, 16);
    memcpy(view.limits, g_part.limits, 16);

    VkImageView depth_view = g_part.dummy_view;
    VkSampler depth_samp = g_part.dummy_sampler;
    if (remaster_depth.image && remaster_depth.width && remaster_depth.height) {
        depth_view = vk_image_view(&remaster_depth, VK_IMAGE_VIEW_TYPE_2D, remaster_depth.format,
                                   0, 1, 0, 1, (VkComponentMapping){0}, VK_IMAGE_ASPECT_DEPTH_BIT);
        depth_samp = g_part.depth_sampler;
        view.depth_params[0] = 0.1f;
        view.depth_params[1] = 5000.0f;
        view.depth_params[2] = 1.0f / (float)remaster_depth.width;
        view.depth_params[3] = 1.0f / (float)remaster_depth.height;
    }

    uint64_t cpu_t0 = g_gpuprof_frame ? SDL_GetTicksNS() : 0;
    unsigned count = remaster_particles_prepare(&g_part.state, &v, &view);
    if (!count) return;
    if (g_gpuprof_frame) {
        uint64_t cpu_ns = SDL_GetTicksNS() - cpu_t0;
        LOG("[remaster] particles cpu_prepare=%.4f ms count=%u\n", cpu_ns / 1e6, count);
    }

    VkPipeline pipe = particles_pipeline();
    if (!pipe) return;

    if (g_part.state.patch_serial != g_part.patch_serial) {
        VkSpan ps = vk_transient_copy(g_part.state.patch, sizeof g_part.state.patch, 16);
        VkBufferCopy bc = {ps.off, 0, sizeof g_part.state.patch};
        rec_CmdCopyBuffer(vk_upload_cmd(), ps.buf, g_part.patch_buf, 1, &bc);
        g_part.patch_serial = g_part.state.patch_serial;
    }

    VkSpan fs = vk_transient_copy(&g_part.state.frame, sizeof g_part.state.frame, 256);
    VkSpan ss = vk_transient_copy(&g_part.state.sources, sizeof g_part.state.sources, 256);
    VkDescriptorBufferInfo bi0 = {fs.buf, fs.off, sizeof g_part.state.frame};
    VkDescriptorBufferInfo bi1 = {ss.buf, ss.off, sizeof g_part.state.sources};
    VkDescriptorBufferInfo bi3 = {g_part.patch_buf, 0, sizeof g_part.state.patch};

    bool has_leaf = veg_atlas[VEG_TREE].view != VK_NULL_HANDLE;
    VkDescriptorImageInfo ii2 = {has_leaf ? veg_atlas[VEG_TREE].sampler : g_part.dummy_sampler,
                                 has_leaf ? veg_atlas[VEG_TREE].view : g_part.dummy_view,
                                 VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorImageInfo ii4 = {depth_samp, depth_view, VK_IMAGE_LAYOUT_GENERAL};

    VkDescriptorSet ds = vk_alloc_set(g_part.dsl);
    VkWriteDescriptorSet w[5] = {
        {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = 0, .descriptorCount = 1,
         .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &bi0},
        {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = 1, .descriptorCount = 1,
         .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &bi1},
        {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = 2, .descriptorCount = 1,
         .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii2},
        {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = 3, .descriptorCount = 1,
         .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi3},
        {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = 4, .descriptorCount = 1,
         .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii4},
    };
    rec_UpdateDescriptorSets(5, w);

    if (g_gpuprof_frame && gp_n) gp_mark(cb, "remaster particles %u", count);
    rec_CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    rec_CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_part.layout, 0, 1, &ds, 0, NULL);
    VkViewport vp = {0.0f, 0.0f, (float)pass_w, (float)pass_h, 0.0f, 1.0f};
    VkRect2D sc = {{0, 0}, {pass_w, pass_h}};
    rec_CmdSetViewport(cb, 0, 1, &vp);
    rec_CmdSetScissor(cb, 0, 1, &sc);
    rec_CmdDraw(cb, 4, count, 0, 0);
    if (g_gpuprof_frame && gp_n) gp_mark(cb, "after remaster particles");
    ss_forget();
}

static void particles_flush_leaving(void) {
    if (g_part.drawn || !remaster_particles_amount() || !remaster_data.time[3] ||
        !g_part.has_vp || !g_part.has_light || !g_part.main_color || !g_part.main_depth || !g_part.saw_water)
        return;
    // Trigger when leaving RT_MainColor after Water/WaterTransparent into VfxWithFog/post.
    if (st.rt.ncolor >= 1 && st.rt.color[0] == g_part.main_color) return;
    g_part.drawn = true;
    vk_end_pass();
    TexBackend *cb_tex = vk_tex(g_part.main_color, true);
    TexBackend *db_tex = vk_tex(g_part.main_depth, true);
    if (!cb_tex || !db_tex || !cb_tex->image || !db_tex->image) return;
    VkImageView cv = vk_image_view(cb_tex, VK_IMAGE_VIEW_TYPE_2D, cb_tex->format, 0, 1, 0, 1,
                                   (VkComponentMapping){0}, VK_IMAGE_ASPECT_COLOR_BIT);
    VkImageView dv = vk_image_view(db_tex, VK_IMAGE_VIEW_TYPE_2D, db_tex->format, 0, 1, 0, 1,
                                   (VkComponentMapping){0}, VK_IMAGE_ASPECT_DEPTH_BIT);
    if (!cv || !dv) return;
    uint32_t old_nc = pass_ncolor, old_w = pass_w, old_h = pass_h;
    VkFormat old_c0 = pass_color[0], old_d = pass_depth, old_s = pass_stencil;
    pass_ncolor = 1;
    pass_color[0] = cb_tex->format;
    pass_depth = db_tex->format;
    pass_stencil = (db_tex->format == VK_FORMAT_D32_SFLOAT_S8_UINT || db_tex->format == VK_FORMAT_D24_UNORM_S8_UINT) ? db_tex->format : VK_FORMAT_UNDEFINED;
    pass_w = cb_tex->width;
    pass_h = cb_tex->height;
    VkRenderingAttachmentInfo ca = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
        .imageView = cv, .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
        .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingAttachmentInfo da = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
        .imageView = dv, .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
        .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_NONE};
    VkRenderingInfo ri = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
        .renderArea = {{0, 0}, {pass_w, pass_h}}, .layerCount = 1,
        .colorAttachmentCount = 1, .pColorAttachments = &ca, .pDepthAttachment = &da};
    VkCommandBuffer cb = vk_cmd();
    rec_CmdBeginRendering(cb, &ri);
    particles_emit(cb);
    rec_CmdEndRendering(cb);
    pass_ncolor = old_nc; pass_color[0] = old_c0; pass_depth = old_d; pass_stencil = old_s;
    pass_w = old_w; pass_h = old_h;
}

static void particles_maybe_draw(VkCommandBuffer cb, const Prog *pr) {
    if (g_part.drawn || !remaster_particles_amount() || !remaster_data.time[3] || !g_part.has_vp || !g_part.has_light)
        return;
    if (!g_part.main_color || !g_part.main_depth) return;
    if (st.rt.ncolor < 1 || st.rt.color[0] != g_part.main_color || st.rt.depth != g_part.main_depth) return;
    if (particles_is_water_fs(pr->hash[1])) return;
    bool is_transparent = st.blend[0][0] && !st.ds[1];
    if (!is_transparent && !g_part.saw_water) return;
    g_part.drawn = true;
    particles_emit(cb);
}
