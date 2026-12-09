#pragma once
#include <vulkan/vulkan.h>

void vk_specialize_start(VkDevice device);
void vk_specialize_stop(void);
void vk_specialize_poll(void);
unsigned vk_specialize_vertex(void);
VkShaderModule vk_specialize_module(unsigned handle);
