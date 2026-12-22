#pragma once

#include "libresource/texture/vtf.hpp"

#include <vulkan/vulkan.h>

namespace libresource::render {

void validate_texture(const texture::RgbaTexture& image, std::uint32_t max_dimension);
void stage_rgba(void* destination, const texture::RgbaTexture& image);

// The input buffer contains consecutive RGBA8 levels, with all layers of each level together.
void upload_rgba(VkCommandBuffer command, VkBuffer buffer, VkDeviceSize offset, VkImage image,
                 VkExtent3D extent, std::uint32_t levels, std::uint32_t layers = 1);

[[nodiscard]] VkSamplerCreateInfo material_sampler(bool linear, float anisotropy);
[[nodiscard]] VkSamplerCreateInfo clamp_sampler_info(bool linear);

} // namespace libresource::render
