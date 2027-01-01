// Included by exec.c. Universal painted grass blades across all grass-textured terrain.
// Injects once per main camera pass (G-buffer color + main depth prepass, never shadow cascades)
// on the first outdoor terrain or painted grass draw.
#include "../../remaster/remaster_lawn.h"

static struct {
    RemasterLawn data;
    unsigned passes;
    bool enabled;
    bool trace;
    bool trace_init;
} g_lawn;

static VtxLayout lawn_layout(void) {
    VtxLayout v = {0};
    v.stride[0] = sizeof(RemasterLawnInstance);
    v.divisor[0] = 1;
    v.attr_mask = 3u;
    v.used_streams = 1u;
    v.attr_fmt[0] = VK_FORMAT_R32G32B32A32_SFLOAT;
    v.attr_fmt[1] = VK_FORMAT_R32G32B32A32_SFLOAT;
    v.attr_off[0] = 0;
    v.attr_off[1] = 16;
    v.attr_bind[0] = 0;
    v.attr_bind[1] = 0;
    return v;
}

static void lawn_begin(void) {
    g_lawn.passes = 0;
    g_lawn.data.near_count = 0;
    g_lawn.data.far_count = 0;
    if (!g_lawn.trace_init) {
        g_lawn.trace = getenv("CEUS_LAWN_TRACE") != NULL;
        g_lawn.trace_init = true;
    }
    g_lawn.enabled = grass_active && remaster_lawn_enabled() && grass_data.time[3] > 0.5f &&
                     grass_data.debug[0] != 1.0f;
}

static Pipe *lawn_prepare(Pipe *base, const Prog *base_pr, bool shadow_pass) {
    if (!g_lawn.enabled || shadow_pass) return NULL;
    bool color = (base->k.write_mask[0] | base->k.write_mask[1] | base->k.write_mask[2] |
                  base->k.write_mask[3] | base->k.write_mask[4]) != 0;
    // Match only the 5-target deferred G-buffer pass or the main depth-only prepass.
    if (color && (!base_pr->fi || (base_pr->fi->out_mask & 0xFFFFFu) != 0xFFFFFu)) return NULL;
    if (!color && (!base_pr->fi || base_pr->fi->out_mask != 0u)) return NULL;
    unsigned pass = color ? 1u : 2u;
    if (g_lawn.passes & pass) return NULL;
    Range view = st.ubuf[0][1];
    if (!view.addr || view.size < 64) return NULL;
    if (!g_lawn.passes) {
        float vp[16];
        memcpy(vp, (const void *)(uintptr_t)view.addr, sizeof vp);
        uint64_t t0 = g_lawn.trace ? SDL_GetTicksNS() : 0;
        remaster_lawn_build(&g_lawn.data, &grass_data, vp);
        if (g_lawn.trace && remaster_frame_id % 30 == 0)
            LOG("[remaster] universal lawn near=%u far=%u %.3f ms CPU\n",
                g_lawn.data.near_count, g_lawn.data.far_count, (SDL_GetTicksNS() - t0) * 1e-6);
    }
    g_lawn.passes |= pass;
    if (g_lawn.data.near_count + g_lawn.data.far_count == 0) return NULL;
    Pipe *pipe = remaster_pipeline_ex(base, NULL, NULL, 0, 0, false, true);
    return pipe == base ? NULL : pipe;
}

static void lawn_draw(VkCommandBuffer cb, Pipe *pipe, Pipe *resume, const VtxLayout *layout,
                      VkCullModeFlags old_cull, VkPrimitiveTopology old_topo, VkBool32 old_pre) {
    uint32_t total = g_lawn.data.near_count + g_lawn.data.far_count;
    if (!total) return;

    if (tuft_seq != vk_pending_seq()) {
        tuft_seq = vk_pending_seq();
        memset(tuft_span, 0, sizeof tuft_span);
    }
    if (g_lawn.data.near_count && !tuft_span[0].buf)
        tuft_span[0] = vk_transient_copy(grass_indices, sizeof grass_indices, 4);
    if (g_lawn.data.far_count && !tuft_span[1].buf)
        tuft_span[1] = vk_transient_copy(grass_indices_low, sizeof grass_indices_low, 4);

    VkSpan instances = vk_transient_copy(g_lawn.data.inst, (size_t)total * sizeof(RemasterLawnInstance), 16);
    if (g_gpuprof_frame && gp_n)
        gp_mark(cb, "universal lawn near=%u far=%u", g_lawn.data.near_count, g_lawn.data.far_count);

    Prog *p = pipe->k.prog;
    uint32_t offsets[2 * MAX_BIND], n = 0;
    VkDescriptorSet sets[2];
    sets[0] = stage_set(p, p->set_layout[0], 0, 0, p->vi, NULL, NULL, 0, 0, 0, NULL, offsets, &n, 0);
    sets[1] = stage_set(p, p->set_layout[1], 1, 1, p->fi, NULL, NULL, 0, 0, 0, NULL, offsets, &n, 0);

    rec_CmdBindPipelineObj(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    VtxLayout v = lawn_layout();
    if (g_vk.vids) set_vertex_input(cb, &v);
    if (!g_vkc.no_eds1) {
        rec_CmdSetCullMode(cb, VK_CULL_MODE_NONE);
        rec_CmdSetPrimitiveTopology(cb, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
        if (!g_vkc.no_eds2) rec_CmdSetPrimitiveRestartEnable(cb, VK_FALSE);
    }
    rec_CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p->layout, 0, 2, sets, n, n ? offsets : NULL);
    rec_CmdBindVertexBuffers(cb, 0, 1, &instances.buf, &instances.off);

    // 3 tufts per instance: 432 indices (24 blades * 6 * 3) near, 234 indices (13 blades * 6 * 3) far.
    if (g_lawn.data.near_count) {
        rec_CmdBindIndexBuffer(cb, tuft_span[0].buf, tuft_span[0].off, VK_INDEX_TYPE_UINT16);
        rec_CmdDrawIndexed(cb, (uint32_t)(sizeof grass_indices / sizeof(uint16_t) / 4) * 3u,
                           g_lawn.data.near_count, 0, 0, 0);
    }
    if (g_lawn.data.far_count) {
        rec_CmdBindIndexBuffer(cb, tuft_span[1].buf, tuft_span[1].off, VK_INDEX_TYPE_UINT16);
        rec_CmdDrawIndexed(cb, (uint32_t)(sizeof grass_indices_low / sizeof(uint16_t) / 4) * 3u,
                           g_lawn.data.far_count, 0, 0, g_lawn.data.near_count);
    }

    if (g_gpuprof_frame && gp_n) gp_mark(cb, "resume after universal lawn");
    ss.known &= ~SS_IB;
    ss.vb_known &= ~1u;
    rec_CmdBindPipelineObj(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, resume);
    if (g_vk.vids) set_vertex_input(cb, layout);
    if (!g_vkc.no_eds1) {
        rec_CmdSetCullMode(cb, old_cull);
        rec_CmdSetPrimitiveTopology(cb, old_topo);
        if (!g_vkc.no_eds2) rec_CmdSetPrimitiveRestartEnable(cb, old_pre);
    }
}
