// GPU compute ASTC LDR texture decoder (CEUS_VK_ASTC=auto|gpu|cpu|check).
// Decodes linear 16-byte ASTC blocks in a transient staging buffer into a bounded 32 MiB
// device-local RGBA8 scratch buffer via astc_decode_spv.h, then copies into the destination
// VkImage mip/layer via rec_CmdCopyBufferToImage. Because the compute shader writes to a
// storage buffer rather than a storage image, both R8G8B8A8_SRGB and R8G8B8A8_UNORM images
// work universally without requiring storage-image or mutable-format usage.
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "vk.h"
#include "record.h"
#include "vk_astc.h"
#include "astc_decode_spv.h"

// Unquantization tables matching astc_decode_spv.h (and runtime/nvn/astc.c):
// 12 weight row offsets + 16 colour row offsets (uint32 byte offsets), followed by the tables.
static const uint8_t wunq_data[] = {
    0,64,
    0,32,64,
    0,21,43,64,
    0,16,32,48,64,
    0,64,12,52,25,39,
    0,9,18,27,37,46,55,64,
    0,64,7,57,14,50,21,43,28,36,
    0,64,17,47,5,59,23,41,11,53,28,36,
    0,4,8,12,17,21,25,29,35,39,43,47,52,56,60,64,
    0,64,16,48,3,61,19,45,6,58,23,41,9,55,26,38,13,51,29,35,
    0,64,8,56,16,48,24,40,2,62,11,53,19,45,27,37,5,59,13,51,22,42,30,34,
    0,2,4,6,8,10,12,14,16,18,20,22,24,26,28,30,34,36,38,40,42,44,46,48,50,52,54,56,58,60,62,64,
};
static const uint16_t wunq_off[12] = {0,2,5,9,14,20,28,38,50,66,86,110};
static const uint8_t cunq_data[] = {
    0,255,51,204,102,153,
    0,36,73,109,146,182,219,255,
    0,255,28,227,56,199,84,171,113,142,
    0,255,69,186,23,232,92,163,46,209,116,139,
    0,17,34,51,68,85,102,119,136,153,170,187,204,221,238,255,
    0,255,67,188,13,242,80,175,27,228,94,161,40,215,107,148,54,201,121,134,
    0,255,33,222,66,189,99,156,11,244,44,211,77,178,110,145,22,233,55,200,88,167,121,134,
    0,8,16,24,33,41,49,57,66,74,82,90,99,107,115,123,132,140,148,156,165,173,181,189,198,206,214,222,
    231,239,247,255,
    0,255,32,223,65,190,97,158,6,249,39,216,71,184,104,151,13,242,45,210,78,177,110,145,19,236,52,203,
    84,171,117,138,26,229,58,197,91,164,123,132,
    0,255,16,239,32,223,48,207,65,190,81,174,97,158,113,142,5,250,21,234,38,217,54,201,70,185,86,169,
    103,152,119,136,11,244,27,228,43,212,59,196,76,179,92,163,108,147,124,131,
    0,4,8,12,16,20,24,28,32,36,40,44,48,52,56,60,65,69,73,77,81,85,89,93,97,101,105,109,113,117,121,125,
    130,134,138,142,146,150,154,158,162,166,170,174,178,182,186,190,195,199,203,207,211,215,219,223,227,
    231,235,239,243,247,251,255,
    0,255,16,239,32,223,48,207,64,191,80,175,96,159,112,143,3,252,19,236,35,220,51,204,67,188,83,172,
    100,155,116,139,6,249,22,233,38,217,54,201,71,184,87,168,103,152,119,136,9,246,25,230,42,213,58,197,
    74,181,90,165,106,149,122,133,13,242,29,226,45,210,61,194,77,178,93,162,109,146,125,130,
    0,255,8,247,16,239,24,231,32,223,40,215,48,207,56,199,64,191,72,183,80,175,88,167,96,159,104,151,
    112,143,120,135,2,253,10,245,18,237,26,229,35,220,43,212,51,204,59,196,67,188,75,180,83,172,91,164,
    99,156,107,148,115,140,123,132,5,250,13,242,21,234,29,226,37,218,45,210,53,202,61,194,70,185,78,177,
    86,169,94,161,102,153,110,145,118,137,126,129,
    0,2,4,6,8,10,12,14,16,18,20,22,24,26,28,30,32,34,36,38,40,42,44,46,48,50,52,54,56,58,60,62,64,66,68,
    70,72,74,76,78,80,82,84,86,88,90,92,94,96,98,100,102,104,106,108,110,112,114,116,118,120,122,124,
    126,129,131,133,135,137,139,141,143,145,147,149,151,153,155,157,159,161,163,165,167,169,171,173,175,
    177,179,181,183,185,187,189,191,193,195,197,199,201,203,205,207,209,211,213,215,217,219,221,223,225,
    227,229,231,233,235,237,239,241,243,245,247,249,251,253,255,
    0,255,8,247,16,239,24,231,32,223,40,215,48,207,56,199,64,191,72,183,80,175,88,167,96,159,104,151,
    112,143,120,135,1,254,9,246,17,238,25,230,33,222,41,214,49,206,57,198,65,190,73,182,81,174,89,166,
    97,158,105,150,113,142,121,134,3,252,11,244,19,236,27,228,35,220,43,212,51,204,59,196,67,188,75,180,
    83,172,91,164,99,156,107,148,115,140,123,132,4,251,12,243,20,235,28,227,36,219,44,211,52,203,60,195,
    68,187,76,179,84,171,92,163,100,155,108,147,116,139,124,131,6,249,14,241,22,233,30,225,38,217,46,
    209,54,201,62,193,70,185,78,177,86,169,94,161,102,153,110,145,118,137,126,129,
    0,255,4,251,8,247,12,243,16,239,20,235,24,231,28,227,32,223,36,219,40,215,44,211,48,207,52,203,56,
    199,60,195,64,191,68,187,72,183,76,179,80,175,84,171,88,167,92,163,96,159,100,155,104,151,108,147,
    112,143,116,139,120,135,124,131,1,254,5,250,9,246,13,242,17,238,21,234,25,230,29,226,33,222,37,218,
    41,214,45,210,49,206,53,202,57,198,61,194,65,190,69,186,73,182,77,178,81,174,85,170,89,166,93,162,
    97,158,101,154,105,150,109,146,113,142,117,138,121,134,125,130,2,253,6,249,10,245,14,241,18,237,22,
    233,26,229,30,225,34,221,38,217,42,213,46,209,50,205,54,201,58,197,62,193,66,189,70,185,74,181,78,
    177,82,173,86,169,90,165,94,161,98,157,102,153,106,149,110,145,114,141,118,137,122,133,126,129,
};
static const uint16_t cunq_off[16] = {0,6,14,24,36,52,72,96,128,168,216,280,360,456,584,744};
_Static_assert(sizeof wunq_data == 142 && sizeof cunq_data == 936, "ASTC unquantization table size");

enum { TAB_BYTES = 28 * 4, TAB_WUNQ = TAB_BYTES, TAB_CUNQ = TAB_BYTES + 144, TAB_SIZE = TAB_CUNQ + 936 };

typedef struct {
    uint32_t in_base, out_base, width, height, bw, bh, bx, bslice, srgb;
} VkAstcPush;
_Static_assert(sizeof(VkAstcPush) == 36, "VkAstcPush size must match astc_decode_spv.h");

static struct {
    VkDevice dev;
    int mode;
    bool inited;
    bool failed;
    bool tab_uploaded;
    VkDescriptorSetLayout dsl;
    VkPipelineLayout layout;
    VkPipeline pipe;
    VkBuffer tab;
    VmaAllocation tab_mem;
    VkBuffer scratch;
    VmaAllocation scratch_mem;
    uint64_t scratch_used;
    uint64_t stat_dispatches;
    uint64_t stat_texels;
    uint64_t stat_wraps;
} G = {.mode = -1};

static void fill_tables(uint8_t *p) {
    uint32_t off[28];
    for (int i = 0; i < 12; i++) off[i] = TAB_WUNQ + wunq_off[i];
    for (int i = 0; i < 16; i++) off[12 + i] = TAB_CUNQ + cunq_off[i];
    memset(p, 0, TAB_SIZE);
    memcpy(p, off, sizeof off);
    memcpy(p + TAB_WUNQ, wunq_data, sizeof wunq_data);
    memcpy(p + TAB_CUNQ, cunq_data, sizeof cunq_data);
}

static void destroy_objects(void) {
    if (G.dev && G.dev == g_vk.dev) {
        if (G.pipe) vkDestroyPipeline(g_vk.dev, G.pipe, NULL);
        if (G.layout) vkDestroyPipelineLayout(g_vk.dev, G.layout, NULL);
        if (G.dsl) vkDestroyDescriptorSetLayout(g_vk.dev, G.dsl, NULL);
        if (G.tab && g_vk.vma) vmaDestroyBuffer(g_vk.vma, G.tab, G.tab_mem);
        if (G.scratch && g_vk.vma) vmaDestroyBuffer(g_vk.vma, G.scratch, G.scratch_mem);
    }
    G.pipe = VK_NULL_HANDLE;
    G.layout = VK_NULL_HANDLE;
    G.dsl = VK_NULL_HANDLE;
    G.tab = VK_NULL_HANDLE;
    G.tab_mem = VK_NULL_HANDLE;
    G.scratch = VK_NULL_HANDLE;
    G.scratch_mem = VK_NULL_HANDLE;
    G.tab_uploaded = false;
    G.scratch_used = 0;
    G.inited = false;
}

int vk_astc_mode(void) {
    if (G.mode < 0) {
        const char *e = ENV("CEUS_VK_ASTC");
        G.mode = vk_astc_parse_mode(e);
        if (e && *e && strcmp(e, "auto") && strcmp(e, "gpu") && strcmp(e, "cpu") && strcmp(e, "check"))
            LOG("[vk] CEUS_VK_ASTC=%s is not auto, gpu, cpu or check: using auto\n", e);
        LOG("[vk] ASTC decode mode: %s\n", vk_astc_mode_name(G.mode));
    }
    return G.mode;
}

static bool ensure_init(void) {
    if (!g_vk.dev || !g_vk.vma) return false;
    int m = vk_astc_mode();
    if (m == VK_ASTC_MODE_CPU) return false;
    if (G.dev && G.dev != g_vk.dev) {
        memset(&G, 0, sizeof G);
        G.mode = m;
    }
    if (G.inited) return true;
    if (G.failed) return false;

    G.dev = g_vk.dev;
    VkDescriptorSetLayoutBinding b[3];
    for (int i = 0; i < 3; i++) {
        b[i] = (VkDescriptorSetLayoutBinding){
            .binding = (uint32_t)i,
            .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            .descriptorCount = 1,
            .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
        };
    }
    VkDescriptorSetLayoutCreateInfo dci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 3,
        .pBindings = b,
    };
    if (vkCreateDescriptorSetLayout(g_vk.dev, &dci, NULL, &G.dsl) != VK_SUCCESS) goto fail;

    VkPushConstantRange pr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(VkAstcPush)};
    VkPipelineLayoutCreateInfo li = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1,
        .pSetLayouts = &G.dsl,
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &pr,
    };
    if (vkCreatePipelineLayout(g_vk.dev, &li, NULL, &G.layout) != VK_SUCCESS) goto fail;

    VkShaderModuleCreateInfo mi = {
        .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize = sizeof astc_decode_spv,
        .pCode = astc_decode_spv,
    };
    VkShaderModule sm = VK_NULL_HANDLE;
    if (vkCreateShaderModule(g_vk.dev, &mi, NULL, &sm) != VK_SUCCESS) goto fail;
    VkComputePipelineCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_COMPUTE_BIT,
            .module = sm,
            .pName = "main",
        },
        .layout = G.layout,
    };
    VkResult pr_res = vkCreateComputePipelines(g_vk.dev, g_vk.pcache, 1, &ci, NULL, &G.pipe);
    vkDestroyShaderModule(g_vk.dev, sm, NULL);
    if (pr_res != VK_SUCCESS) goto fail;

    VkBufferCreateInfo tbi = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = TAB_SIZE,
        .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
    };
    VmaAllocationCreateInfo tai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    if (vmaCreateBuffer(g_vk.vma, &tbi, &tai, &G.tab, &G.tab_mem, NULL) != VK_SUCCESS) goto fail;

    VkBufferCreateInfo sbi = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = VK_ASTC_SCRATCH_BYTES,
        .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
    };
    VmaAllocationCreateInfo sai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    if (vmaCreateBuffer(g_vk.vma, &sbi, &sai, &G.scratch, &G.scratch_mem, NULL) != VK_SUCCESS) goto fail;

    G.inited = true;
    LOG("[vk] ASTC compute decoder ready (%llu MiB device-local scratch)\n",
        (unsigned long long)(VK_ASTC_SCRATCH_BYTES >> 20));
    return true;

fail:
    destroy_objects();
    G.failed = true;
    LOG("[vk] ASTC compute decoder unavailable on %s: falling back to CPU\n", g_vk.props.deviceName);
    return false;
}

bool vk_astc_can_decode(uint32_t w, uint32_t h, uint8_t bw, uint8_t bh) {
    if (vk_astc_mode() == VK_ASTC_MODE_CPU || G.failed) return false;
    return vk_astc_valid_block(bw, bh) && vk_astc_fits_scratch(w, h, VK_ASTC_SCRATCH_BYTES);
}

uint64_t vk_astc_input_align(void) {
    uint64_t al = g_vk.props.limits.minStorageBufferOffsetAlignment;
    return al > 16ull ? al : 16ull;
}

static void buf_barrier(VkCommandBuffer cb, VkBuffer buf, uint64_t off, uint64_t size,
                        VkPipelineStageFlags2 src_stage, VkAccessFlags2 src_access,
                        VkPipelineStageFlags2 dst_stage, VkAccessFlags2 dst_access) {
    VkBufferMemoryBarrier2 bb = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2,
        .srcStageMask = src_stage,
        .srcAccessMask = src_access,
        .dstStageMask = dst_stage,
        .dstAccessMask = dst_access,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .buffer = buf,
        .offset = off,
        .size = size,
    };
    VkDependencyInfo di = {
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .bufferMemoryBarrierCount = 1,
        .pBufferMemoryBarriers = &bb,
    };
    rec_CmdPipelineBarrier2(cb, &di);
}

bool vk_astc_record_decode(VkCommandBuffer cb, VkBuffer src_buf, uint64_t src_off, uint64_t src_size,
                           VkImage dst_img, uint32_t dst_mip, uint32_t dst_layer,
                           uint32_t w, uint32_t h, uint32_t copy_w, uint32_t copy_h,
                           uint8_t bw, uint8_t bh, bool srgb,
                           VkBuffer readback_buf, uint64_t readback_off) {
    if (!ensure_init()) return false;
    uint64_t out_sz = 0;
    uint32_t gx = 0, gy = 0;
    if (!vk_astc_rgba_bytes(w, h, &out_sz) || out_sz > VK_ASTC_SCRATCH_BYTES) return false;
    if (!vk_astc_dispatch_dims(w, h, bw, bh, &gx, &gy)) return false;
    if (!src_size || !copy_w || !copy_h) return false;

    if (!G.tab_uploaded) {
        VkSpan ts = vk_transient(TAB_SIZE, 16);
        fill_tables((uint8_t *)ts.ptr);
        VkBufferCopy cp = {ts.off, 0, TAB_SIZE};
        rec_CmdCopyBuffer(cb, ts.buf, G.tab, 1, &cp);
        buf_barrier(cb, G.tab, 0, TAB_SIZE,
                    VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                    VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT);
        G.tab_uploaded = true;
    }

    uint64_t out_off = 0;
    bool wrapped = false;
    if (!vk_astc_scratch_alloc(&G.scratch_used, out_sz, VK_ASTC_SCRATCH_BYTES, 16, &out_off, &wrapped))
        return false;
    if (wrapped) {
        buf_barrier(cb, G.scratch, 0, VK_ASTC_SCRATCH_BYTES,
                    VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT,
                    VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
        G.stat_wraps++;
    }

    VkDescriptorSet set = vk_alloc_set(G.dsl);
    VkDescriptorBufferInfo dbi[3] = {
        {src_buf, src_off, src_size},
        {G.scratch, 0, VK_ASTC_SCRATCH_BYTES},
        {G.tab, 0, TAB_SIZE},
    };
    VkWriteDescriptorSet wr[3];
    for (int i = 0; i < 3; i++) {
        wr[i] = (VkWriteDescriptorSet){
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet = set,
            .dstBinding = (uint32_t)i,
            .descriptorCount = 1,
            .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            .pBufferInfo = &dbi[i],
        };
    }
    rec_UpdateDescriptorSets(3, wr);

    uint32_t bx = (w + bw - 1u) / bw;
    uint32_t by = (h + bh - 1u) / bh;
    VkAstcPush pc = {
        .in_base = 0,
        .out_base = (uint32_t)(out_off / 4ull),
        .width = w,
        .height = h,
        .bw = bw,
        .bh = bh,
        .bx = bx,
        .bslice = bx * by,
        .srgb = srgb ? 1u : 0u,
    };
    rec_CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, G.pipe);
    rec_CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, G.layout, 0, 1, &set, 0, NULL);
    rec_CmdPushConstants(cb, G.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
    rec_CmdDispatch(cb, gx, gy, 1);

    buf_barrier(cb, G.scratch, out_off, out_sz,
                VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);

    VkBufferImageCopy rg = {
        .bufferOffset = out_off,
        .bufferRowLength = w,
        .bufferImageHeight = h,
        .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, dst_mip, dst_layer, 1},
        .imageExtent = {copy_w, copy_h, 1},
    };
    rec_CmdCopyBufferToImage(cb, G.scratch, dst_img, VK_IMAGE_LAYOUT_GENERAL, 1, &rg);

    if (readback_buf != VK_NULL_HANDLE) {
        VkBufferCopy rc = {out_off, readback_off, out_sz};
        rec_CmdCopyBuffer(cb, G.scratch, readback_buf, 1, &rc);
        VkMemoryBarrier2 mb = {
            .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
            .srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT,
            .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
            .dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT,
            .dstAccessMask = VK_ACCESS_2_HOST_READ_BIT,
        };
        VkDependencyInfo di = {
            .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
            .memoryBarrierCount = 1,
            .pMemoryBarriers = &mb,
        };
        rec_CmdPipelineBarrier2(cb, &di);
    }

    G.stat_dispatches++;
    G.stat_texels += (uint64_t)w * (uint64_t)h;
    if (G.stat_dispatches == 1 || (G.stat_dispatches & 1023u) == 0) {
        LOG("[vk] ASTC GPU compute: %llu dispatches, %.1f M texels (%llu scratch wraps)\n",
            (unsigned long long)G.stat_dispatches, (double)G.stat_texels / 1e6,
            (unsigned long long)G.stat_wraps);
    }
    return true;
}

void vk_astc_reset_batch(void) {
    G.scratch_used = 0;
}

void vk_astc_shutdown(void) {
    destroy_objects();
    G.dev = VK_NULL_HANDLE;
    G.failed = false;
}
