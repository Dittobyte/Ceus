// Shader compilation and reflection for the Vulkan backend (shaders.c).
#pragma once
#include <stddef.h>

#include "vk.h"

typedef struct { uint32_t set, binding; VkDescriptorType type; } VkBindingInfo;

void vk_shaders_init(void);
uint32_t *vk_glsl_to_spirv(const char *src, int stage, const char *name, size_t *nwords);  // malloc'd, NULL on error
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
