#include "material_descriptors.hpp"

#include <array>
#include <limits>
#include <stdexcept>
#include <string>

namespace libresource::render {
namespace {
void check(VkResult result, const char* operation) {
    if (result != VK_SUCCESS)
        throw std::runtime_error(std::string(operation) + " failed with VkResult " + std::to_string(result));
}
} // namespace

void validate_lightmap(const bsp::LightmapAtlas& atlas, std::uint32_t max_dimension) {
    if (!atlas.width && !atlas.height && atlas.rgba.empty()) return;
    if (!atlas.width || !atlas.height || atlas.width > max_dimension || atlas.height > max_dimension ||
        atlas.rgba.size() % 4 || atlas.rgba.size() / 4 != std::uint64_t{atlas.width} * atlas.height)
        throw std::runtime_error("invalid or device-oversized lightmap atlas");
}

void create_material_descriptors(VkDevice device, std::span<const MaterialImages> materials,
                                 VkSampler atlas_sampler, VkImageView atlas,
                                 VkDescriptorSetLayout& layout, VkDescriptorPool& pool,
                                 std::vector<VkDescriptorSet>& sets) {
    constexpr std::uint32_t slots = 3;
    if (materials.empty() || materials.size() > std::numeric_limits<std::uint32_t>::max() / slots)
        throw std::runtime_error("material descriptor count exceeds Vulkan limits");
    const auto count = static_cast<std::uint32_t>(materials.size());
    std::array<VkDescriptorSetLayoutBinding, slots> bindings{};
    for (std::uint32_t i = 0; i < slots; ++i)
        bindings[i] = {i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo layout_info{};
    layout_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    layout_info.bindingCount = slots;
    layout_info.pBindings = bindings.data();
    check(vkCreateDescriptorSetLayout(device, &layout_info, nullptr, &layout), "vkCreateDescriptorSetLayout");

    VkDescriptorPoolSize pool_size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, count * slots};
    VkDescriptorPoolCreateInfo pool_info{};
    pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    pool_info.maxSets = count;
    pool_info.poolSizeCount = 1;
    pool_info.pPoolSizes = &pool_size;
    check(vkCreateDescriptorPool(device, &pool_info, nullptr, &pool), "vkCreateDescriptorPool");
    std::vector<VkDescriptorSetLayout> layouts(count, layout);
    sets.resize(count);
    VkDescriptorSetAllocateInfo allocate{};
    allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    allocate.descriptorPool = pool;
    allocate.descriptorSetCount = count;
    allocate.pSetLayouts = layouts.data();
    check(vkAllocateDescriptorSets(device, &allocate, sets.data()), "vkAllocateDescriptorSets");

    // Vulkan requires valid descriptors even when a particular face uses vertex lighting.
    constexpr auto read = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    std::vector<std::array<VkDescriptorImageInfo, slots>> images(count);
    std::vector<VkWriteDescriptorSet> writes(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto& material = materials[i];
        images[i][0] = {material.sampler, material.base, read};
        images[i][1] = {material.sampler, material.secondary ? material.secondary : material.base, read};
        images[i][2] = atlas ? VkDescriptorImageInfo{atlas_sampler, atlas, read} : images[i][0];
        // Consecutive bindings have identical types, stage flags and sampler policies.
        auto& write = writes[i];
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = sets[i];
        write.descriptorCount = slots;
        write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        write.pImageInfo = images[i].data();
    }
    vkUpdateDescriptorSets(device, count, writes.data(), 0, nullptr);
}

} // namespace libresource::render
