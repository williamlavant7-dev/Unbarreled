// Shader compilation and reflection for the Vulkan backend (shaders.c).
#pragma once
#include <stddef.h>

#include "vk.h"

typedef struct { uint32_t set, binding; VkDescriptorType type; } VkBindingInfo;

void vk_shaders_init(void);
// The store of prepared programs (progstore.c), by content: SPIR-V, and pipelines' cache data (device.c)
void vk_store_start(void);  // opened, or with the setting off removed
bool vk_store_has(uint64_t key);
void vk_store_put(uint64_t key, const void *data, size_t n);
void vk_store_put_n(const uint64_t *keys, int nkeys, const void *data, size_t n, bool pack);
int64_t vk_store_place(uint64_t key);         // the entry's place (keys on one entry: the same), -1: not there
void *vk_store_get(uint64_t key, size_t *n);  // malloc'd, NULL: not there
// A group of pipelines built into one cache; the last user (the one who made it is the first) stores it
typedef struct VkStoreGroup VkStoreGroup;
VkStoreGroup *vk_store_group(void);
void vk_store_group_use(VkStoreGroup *g);
void vk_store_group_done(VkStoreGroup *g);
VkResult vk_store_graphics_pipeline(const VkGraphicsPipelineCreateInfo *ci, VkStoreGroup *g, uint64_t key, VkPipeline *out);
bool vk_stored_graphics_pipeline(const VkGraphicsPipelineCreateInfo *ci, uint64_t key, VkPipeline *out);  // false: not there
extern __thread VkStoreGroup *vk_to_store;  // this thread's new SPIR-V and pipelines go there, not into the other caches
uint32_t *vk_glsl_to_spirv(const char *src, int stage, const char *name, size_t *nwords);  // malloc'd, NULL on error
VkShaderModule vk_module(const uint32_t *spv, size_t nwords);
// Descriptor bindings declared by a SPIR-V module.
int vk_reflect(const uint32_t *spv, size_t nwords, VkBindingInfo *out, int max);
VkDescriptorSetLayout vk_set_layout(const VkBindingInfo *b, int n, uint32_t set, VkShaderStageFlags stages);
