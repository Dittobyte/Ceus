// Included by exec.c. Self-contained procedural painted flower renderer.
// All mutable state belongs to the rendering thread.
#include "../../remaster/remaster_flowers.h"
#include "../../remaster/remaster_flower_mesh.h"

typedef struct {
    VkBuffer buffer;
    VmaAllocation memory;
    uint32_t index_offset;
    uint32_t index_count;
} FlowerGpuMesh;

typedef struct {
    Pipe *pipe;
    FlowerKind kind;
    uint32_t lod_count[FLOWER_LOD_COUNT];
    uint32_t lod_first[FLOWER_LOD_COUNT];
    uint32_t total;
    int pass;
} FlowerDraw;

static struct {
    bool active;
    bool initialized;
    bool atlas_tried;
    bool atlas_ok;
    bool mesh_failed;
    int area;
    const char *compare_path;
    bool compare_original;
    unsigned compare_poll;

    RemasterVegetation frame;
    VkSpan frame_span;

    VkImage atlas_img;
    VkImageView atlas_view;
    VmaAllocation atlas_mem;
    VkSampler atlas_sampler;

    FlowerGpuMesh gpu[FLOWER_KIND_COUNT][FLOWER_LOD_COUNT];
    FlowerInstance instances[CVM_MAX_DETAIL];
    size_t gpu_bytes;
} g_flowers;

static void flowers_shutdown(void) {
    if (g_flowers.atlas_sampler) vkDestroySampler(g_vk.dev, g_flowers.atlas_sampler, NULL);
    if (g_flowers.atlas_view) vkDestroyImageView(g_vk.dev, g_flowers.atlas_view, NULL);
    if (g_flowers.atlas_img) vmaDestroyImage(g_vk.vma, g_flowers.atlas_img, g_flowers.atlas_mem);
    for (int k = 0; k < FLOWER_KIND_COUNT; ++k) {
        for (unsigned lod = 0; lod < FLOWER_LOD_COUNT; ++lod) {
            if (g_flowers.gpu[k][lod].buffer)
                vmaDestroyBuffer(g_vk.vma, g_flowers.gpu[k][lod].buffer, g_flowers.gpu[k][lod].memory);
        }
    }
    remaster_flowers_spots_clear();
    memset(&g_flowers, 0, sizeof g_flowers);
}

static bool flowers_upload_atlas(void) {
    if (g_flowers.atlas_tried) return g_flowers.atlas_ok;
    g_flowers.atlas_tried = true;

    const uint32_t size = FLOWER_ATLAS_SIZE;
    uint8_t *tex = malloc((size_t)size * size * 4u);
    if (!tex) return false;
    remaster_flower_atlas_generate(tex, size);

    uint32_t levels = 1;
    for (uint32_t n = size; n > 1; n /= 2) levels++;

    VkImageCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = VK_FORMAT_R8G8B8A8_UNORM,
        .extent = {size, size, 1},
        .mipLevels = levels,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
    };
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    if (vmaCreateImage(g_vk.vma, &ci, &ai, &g_flowers.atlas_img, &g_flowers.atlas_mem, NULL) != VK_SUCCESS)
        goto fail;

    VkImageViewCreateInfo vi = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = g_flowers.atlas_img,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = ci.format,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, levels, 0, 1},
    };
    if (vkCreateImageView(g_vk.dev, &vi, NULL, &g_flowers.atlas_view) != VK_SUCCESS)
        goto fail;

    VkSamplerCreateInfo si = {
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = VK_FILTER_LINEAR,
        .minFilter = VK_FILTER_LINEAR,
        .mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR,
        .maxLod = (float)(levels - 1),
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
    };
    if (vkCreateSampler(g_vk.dev, &si, NULL, &g_flowers.atlas_sampler) != VK_SUCCESS)
        goto fail;

    VkCommandBuffer cb = vk_upload_cmd();
    vk_image_init_layout(cb, g_flowers.atlas_img, VK_IMAGE_ASPECT_COLOR_BIT);
    uint32_t w = size, h = size;
    for (uint32_t l = 0; l < levels; ++l) {
        VkSpan s = vk_transient_copy(tex, (size_t)w * h * 4u, 16);
        VkBufferImageCopy c = {
            .bufferOffset = s.off,
            .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, l, 0, 1},
            .imageExtent = {w, h, 1},
        };
        rec_CmdCopyBufferToImage(cb, s.buf, g_flowers.atlas_img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
        if (l + 1 == levels) break;
        uint32_t nw = w > 1 ? w / 2 : 1, nh = h > 1 ? h / 2 : 1;
        for (uint32_t y = 0; y < nh; ++y) {
            for (uint32_t x = 0; x < nw; ++x) {
                unsigned sum[4] = {0};
                for (int i = 0; i < 4; ++i) {
                    uint8_t *t = tex + 4u * ((2u * y + (h > 1 ? (uint32_t)(i / 2) : 0u)) * w +
                                             (2u * x + (w > 1 ? (uint32_t)(i % 2) : 0u)));
                    for (int j = 0; j < 3; ++j) sum[j] += t[j] * t[3];
                    sum[3] += t[3];
                }
                uint8_t *d = tex + 4u * (y * nw + x);
                for (int j = 0; j < 3; ++j) d[j] = sum[3] ? (uint8_t)((sum[j] + sum[3] / 2u) / sum[3]) : 0;
                d[3] = (uint8_t)((sum[3] + 2u) / 4u);
            }
        }
        w = nw; h = nh;
    }
    free(tex);
    g_flowers.atlas_ok = true;
    return true;

fail:
    free(tex);
    if (g_flowers.atlas_sampler) vkDestroySampler(g_vk.dev, g_flowers.atlas_sampler, NULL);
    if (g_flowers.atlas_view) vkDestroyImageView(g_vk.dev, g_flowers.atlas_view, NULL);
    if (g_flowers.atlas_img) vmaDestroyImage(g_vk.vma, g_flowers.atlas_img, g_flowers.atlas_mem);
    g_flowers.atlas_sampler = VK_NULL_HANDLE;
    g_flowers.atlas_view = VK_NULL_HANDLE;
    g_flowers.atlas_img = VK_NULL_HANDLE;
    g_flowers.atlas_ok = false;
    LOG("[remaster] procedural flower atlas upload failed, keeping originals\n");
    return false;
}

static bool flowers_upload_kind(FlowerKind kind) {
    if (g_flowers.mesh_failed) return false;
    if (g_flowers.gpu[kind][0].buffer) return true;

    for (unsigned lod = 0; lod < FLOWER_LOD_COUNT; ++lod) {
        const FlowerMesh *m = remaster_flower_mesh_get(kind, lod);
        if (!m || !m->vertex_count || !m->index_count) {
            g_flowers.mesh_failed = true;
            return false;
        }
        VkDeviceSize vbytes = (VkDeviceSize)m->vertex_count * sizeof(FlowerVertex);
        VkDeviceSize ibytes = (VkDeviceSize)m->index_count * sizeof(uint16_t);
        VkDeviceSize padded = (vbytes + ibytes + 3u) & ~(VkDeviceSize)3u;

        VkBufferCreateInfo bi = {
            .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
            .size = padded,
            .usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                     VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        };
        VmaAllocationCreateInfo ai = {
            .usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE,
            .requiredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
        };
        FlowerGpuMesh *gm = &g_flowers.gpu[kind][lod];
        if (vmaCreateBuffer(g_vk.vma, &bi, &ai, &gm->buffer, &gm->memory, NULL) != VK_SUCCESS) {
            g_flowers.mesh_failed = true;
            return false;
        }
        VkSpan staging = vk_transient(padded, 16);
        memcpy(staging.ptr, m->vertices, (size_t)vbytes);
        memcpy((uint8_t *)staging.ptr + vbytes, m->indices, (size_t)ibytes);
        if (padded > vbytes + ibytes)
            memset((uint8_t *)staging.ptr + vbytes + ibytes, 0, (size_t)(padded - vbytes - ibytes));
        VkBufferCopy cp = {staging.off, 0, padded};
        rec_CmdCopyBuffer(vk_upload_cmd(), staging.buf, gm->buffer, 1, &cp);
        gm->index_offset = (uint32_t)vbytes;
        gm->index_count = m->index_count;
        g_flowers.gpu_bytes += (size_t)padded;
    }
    return true;
}

static VtxLayout flowers_vertex_layout(void) {
    VtxLayout v = {0};
    const uint32_t offsets[9] = {0, 12, 24, 40, 52, 0, 16, 32, 48};
    v.stride[0] = sizeof(FlowerVertex);
    v.stride[1] = sizeof(FlowerInstance);
    v.divisor[1] = 1;
    for (int i = 0; i < 9; ++i) {
        v.attr_mask |= 1u << i;
        v.attr_fmt[i] = (i == 2 || i >= 5) ? VK_FORMAT_R32G32B32A32_SFLOAT : VK_FORMAT_R32G32B32_SFLOAT;
        v.attr_off[i] = offsets[i];
        v.attr_bind[i] = (i >= 5) ? 1u : 0u;
        v.used_streams |= 1u << v.attr_bind[i];
    }
    return v;
}

static bool flowers_env_enabled(void) {
    const char *env = getenv("CEUS_REMASTER_FLOWERS");
    if (env && *env) return strcmp(env, "0") != 0;
    return remaster_on("flowers");
}

static bool flowers_begin(const RemasterFrame *scene) {
    if (!g_flowers.initialized) {
        g_flowers.compare_path = getenv("CEUS_FLOWER_COMPARE");
        g_flowers.initialized = true;
    }
    if (g_flowers.compare_path && *g_flowers.compare_path && (g_flowers.compare_poll++ & 7u) == 0) {
        FILE *f = fopen(g_flowers.compare_path, "rb");
        bool next = f && fgetc(f) == '0';
        if (f) fclose(f);
        if (g_flowers.compare_original != next)
            LOG("[remaster] flower comparison %s\n", next ? "original" : "painted");
        g_flowers.compare_original = next;
    }

    int area = (scene && scene->time[3] && scene->time[2] > 0.f) ? (int)scene->time[2] : 0;
    g_flowers.area = area;
    g_flowers.frame_span = (VkSpan){0};
    remaster_flowers_spots_begin_frame(area, (uint32_t)remaster_frame_id);

    bool enabled = flowers_env_enabled() && !g_flowers.compare_original && area > 0;
    g_flowers.active = enabled;
    if (!enabled) return false;

    RemasterVegetation *f = &g_flowers.frame;
    memset(f, 0, sizeof *f);
    memcpy(f->time, scene->time, 16);
    memcpy(f->eye, scene->eye, 16);
    memcpy(f->sunDir, scene->sun_dir, 16);
    memcpy(f->sun, scene->sun, 16);
    memcpy(f->sky, scene->ambient, 16);
    f->debug[1] = 2046.f;

    // Harmonize stem greens with active painted grass palette when available.
    if (grass_active && grass_data.time[3]) {
        memcpy(f->deep[0], grass_data.shade, 12);
        memcpy(f->middle[0], grass_data.blade_shade, 12);
        memcpy(f->bright[0], grass_data.sunny, 12);
    }

    // Prefer the scene's normalized deferred light snapshot when valid.
    if (veg_light.valid && veg_light.area == area) {
        memcpy(f->sunDir, veg_light.dir, 16);
        memcpy(f->sun, veg_light.sun, 16);
        memcpy(f->sky, veg_light.sky, 16);
        f->eye[3] = veg_light.night;
    }

    // Match grass wind phase & foot contacts, respecting CEUS_REMASTER_STILL=1.
    remaster_flower_frame(f);
    remaster_flower_wind(f, grass_active ? &grass_data : NULL);
    return true;
}

static bool flowers_prepare_draw(Pipe *base, const char *model,
                                 const uint8_t *detail_records, uint32_t count,
                                 int pass, FlowerDraw *out) {
    if (!out) return false;
    *out = (FlowerDraw){0};
    if (!g_flowers.active || !model || !detail_records || !count || count > CVM_MAX_DETAIL)
        return false;
    if (!remaster_flower_is_decorative_model(model))
        return false;

    FlowerKind kind = remaster_flower_kind_for_model(model);
    if (!flowers_upload_atlas() || !flowers_upload_kind(kind))
        return false;

    Pipe *pipe = remaster_pipeline(base, NULL, NULL, VEG_FLOWER, pass);
    if (!pipe || pipe == base)
        return false;

    // Split instances into LOD 0 (< 14 m) and LOD 1 (>= 14 m), recording active
    // flower world spots for real-flower petal spawning in remaster_particles.c.
    static FlowerInstance lod_tmp[FLOWER_LOD_COUNT][CVM_MAX_DETAIL];
    uint32_t lod_n[FLOWER_LOD_COUNT] = {0, 0};
    const float *eye = g_flowers.frame.eye;
    const float lod1_d2 = 14.0f * 14.0f;
    const float max_d2 = 40.0f * 40.0f;

    for (uint32_t i = 0; i < count; ++i) {
        float rec[4];
        memcpy(rec, detail_records + (size_t)i * 16u, sizeof rec);
        float wx = rec[0], wz = rec[1], src_scale = fabsf(rec[2]);
        if (!isfinite(wx) || !isfinite(wz)) continue;
        float dx = wx - eye[0], dz = wz - eye[2];
        float d2 = dx * dx + dz * dz;
        if (d2 > max_d2) continue;

        float wy = eye[1] - 1.5f;
        float norm[3] = {0.f, 1.f, 0.f};
        remaster_tree_ground(wx, wz, &wy, norm);

        unsigned lod = (d2 >= lod1_d2) ? 1u : 0u;
        uint8_t pcol = 0;
        FlowerInstance *inst = &lod_tmp[lod][lod_n[lod]++];
        remaster_flower_pack_instance(kind, wx, wy, wz, src_scale, g_flowers.area, inst, &pcol);

        if (pass == 0) {
            remaster_flowers_record_spot(g_flowers.area, (uint32_t)remaster_frame_id,
                                         wx, wy, wz, pcol, (uint8_t)kind);
        }
    }

    uint32_t total = lod_n[0] + lod_n[1];
    if (!total) return false;

    uint32_t cursor = 0;
    for (unsigned lod = 0; lod < FLOWER_LOD_COUNT; ++lod) {
        out->lod_first[lod] = cursor;
        out->lod_count[lod] = lod_n[lod];
        if (lod_n[lod]) {
            memcpy(&g_flowers.instances[cursor], lod_tmp[lod],
                   (size_t)lod_n[lod] * sizeof(FlowerInstance));
            cursor += lod_n[lod];
        }
    }
    out->pipe = pipe;
    out->kind = kind;
    out->total = total;
    out->pass = pass;
    return true;
}

static bool flowers_ubo_span(VkSpan *out, size_t *bytes) {
    if (!g_flowers.active) return false;
    if (!g_flowers.frame_span.buf)
        g_flowers.frame_span = vk_transient_copy(&g_flowers.frame, sizeof g_flowers.frame, 256);
    *out = g_flowers.frame_span;
    *bytes = sizeof g_flowers.frame;
    return true;
}

static bool flowers_atlas_info(VkDescriptorImageInfo *out) {
    if (!g_flowers.atlas_ok || !g_flowers.atlas_view || !g_flowers.atlas_sampler) return false;
    *out = (VkDescriptorImageInfo){g_flowers.atlas_sampler, g_flowers.atlas_view, VK_IMAGE_LAYOUT_GENERAL};
    return true;
}

static void flowers_draw(VkCommandBuffer cb, const FlowerDraw *d, Pipe *resume, const VtxLayout *layout) {
    if (!d || !d->pipe || !d->total) return;
    if (!g_flowers.frame_span.buf)
        g_flowers.frame_span = vk_transient_copy(&g_flowers.frame, sizeof g_flowers.frame, 256);

    VkSpan instances = vk_transient_copy(g_flowers.instances, (size_t)d->total * sizeof(FlowerInstance), 16);
    Prog *p = d->pipe->k.prog;
    uint32_t offsets[2 * MAX_BIND], n = 0;
    VkDescriptorSet sets[2];
    sets[0] = stage_set(p, p->set_layout[0], 0, 0, p->vi, NULL, NULL, 0, 0, 0, NULL, offsets, &n, 0);
    sets[1] = stage_set(p, p->set_layout[1], 1, 1, p->fi, NULL, NULL, 0, 0, 0, NULL, offsets, &n, 0);

    rec_CmdBindPipelineObj(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, d->pipe);
    VtxLayout v = flowers_vertex_layout();
    if (g_vk.vids) set_vertex_input(cb, &v);
    rec_CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p->layout, 0, 2, sets, n, n ? offsets : NULL);
    rec_CmdBindVertexBuffers(cb, 1, 1, &instances.buf, &instances.off);

    ss.vb_known &= ~3u;
    ss.known &= ~SS_IB;
    for (unsigned lod = 0; lod < FLOWER_LOD_COUNT; ++lod) {
        if (!d->lod_count[lod]) continue;
        const FlowerGpuMesh *gm = &g_flowers.gpu[d->kind][lod];
        if (!gm->buffer || !gm->index_count) continue;
        VkDeviceSize zero = 0;
        rec_CmdBindVertexBuffers(cb, 0, 1, &gm->buffer, &zero);
        rec_CmdBindIndexBuffer(cb, gm->buffer, gm->index_offset, VK_INDEX_TYPE_UINT16);
        rec_CmdDrawIndexed(cb, gm->index_count, d->lod_count[lod], 0, 0, d->lod_first[lod]);
    }

    rec_CmdBindPipelineObj(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, resume);
    if (g_vk.vids) set_vertex_input(cb, layout);
}
