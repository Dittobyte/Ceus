// Shader compilation and reflection for the Vulkan backend (shaders.c).
#pragma once
#include <stddef.h>

#include "vk.h"

typedef struct { uint32_t set, binding; VkDescriptorType type; } VkBindingInfo;

void vk_shaders_init(void);
uint32_t *vk_glsl_to_spirv(const char *src, int stage, const char *name, size_t *nwords);  // malloc'd, NULL on error
uint32_t *vk_glsl_to_spirv_hash(const char *src, int stage, const char *name, uint64_t program_hash, size_t *nwords);
uint64_t vk_glsl_cache_hash(const char *src, int stage, uint64_t cache_tag);
// Optional hook registered by shader_replace.c (decoupled so standalone tools can link shaders.c alone).
typedef bool (*VkShaderReplaceHook)(const char *src, int stage, uint64_t program_hash,
                                    char **out_glsl, uint64_t *out_tag, char *out_label, size_t label_cap);
void vk_shaders_set_replace_hook(VkShaderReplaceHook hook);
VkShaderModule vk_module(const uint32_t *spv, size_t nwords);
// Descriptor bindings declared by a SPIR-V module.
int vk_reflect(const uint32_t *spv, size_t nwords, VkBindingInfo *out, int max);
// Reject unsupported replacement interfaces before asking the driver for a pipeline.
typedef struct {
    bool grass, mesh, leaf, ground, rock, lawn;
    int vegetation;
    uint8_t varying[32];  // component count and interpolation of the paired vertex outputs
} VkRemasterInterface;
int vk_reflect_replacement(const uint32_t *spv, size_t nwords, VkBindingInfo *out, int max,
                           const ShaderInfo *stage, const ShaderKey *key, VkRemasterInterface *io);
VkDescriptorSetLayout vk_set_layout_ex(const VkBindingInfo *b, int n, uint32_t set, VkShaderStageFlags stages, bool optional);
static inline VkDescriptorSetLayout vk_set_layout(const VkBindingInfo *b, int n, uint32_t set, VkShaderStageFlags stages) {
    return vk_set_layout_ex(b, n, set, stages, false);
}
