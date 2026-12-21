#pragma once

#include "libresource/model/scene.hpp"

#include <span>
#include <vector>
#include <vulkan/vulkan.h>

namespace libresource::render {

struct MaterialPushConstants {
    float alpha_test_enabled{};
    float alpha_test_reference{};
    float translucent_enabled{};
    model::MaterialLighting lighting{model::MaterialLighting::scene};
};
static_assert(sizeof(MaterialPushConstants) == 16);

struct MaterialImages {
    VkSampler sampler;
    VkImageView base;
    VkImageView secondary{VK_NULL_HANDLE};
};

void validate_lightmap(const bsp::LightmapAtlas& atlas, std::uint32_t max_dimension);

// The renderer owns all output handles, including those created before a failure.
void create_material_descriptors(VkDevice device, std::span<const MaterialImages> materials,
                                 VkSampler atlas_sampler, VkImageView atlas,
                                 VkDescriptorSetLayout& layout, VkDescriptorPool& pool,
                                 std::vector<VkDescriptorSet>& sets);

} // namespace libresource::render
