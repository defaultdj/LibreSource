#include "texture_upload.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <stdexcept>

namespace libresource::render {

void validate_texture(const texture::RgbaTexture& image, std::uint32_t max_dimension) {
    auto w = image.width, h = image.height;
    if (!w || !h || w > max_dimension || h > max_dimension ||
        image.lower_mips.size() >= static_cast<std::size_t>(std::bit_width(std::max(w, h))))
        throw std::runtime_error("invalid material texture dimensions or mip count");
    const auto check_size = [&](std::size_t size) {
        if (size % 4 || size / 4 != std::uint64_t{w} * h)
            throw std::runtime_error("invalid RGBA8 mip payload size");
        w = std::max(w / 2, 1U);
        h = std::max(h / 2, 1U);
    };
    check_size(image.pixels.size());
    for (const auto& level : image.lower_mips) check_size(level.size());
}

void stage_rgba(void* destination, const texture::RgbaTexture& image) {
    auto* next = static_cast<std::uint8_t*>(destination);
    const auto copy = [&](const auto& pixels) {
        std::memcpy(next, pixels.data(), pixels.size());
        next += pixels.size();
    };
    copy(image.pixels);
    for (const auto& level : image.lower_mips) copy(level);
}

void upload_rgba(VkCommandBuffer command, VkBuffer buffer, VkDeviceSize offset, VkImage image,
                 VkExtent3D extent, std::uint32_t levels, std::uint32_t layers) {
    std::array<VkBufferImageCopy, 32> regions{};
    if (!levels || levels > regions.size()) throw std::runtime_error("invalid upload mip count");
    for (std::uint32_t i = 0; i < levels; ++i) {
        regions[i].bufferOffset = offset;
        regions[i].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, i, 0, layers};
        regions[i].imageExtent = extent;
        offset += VkDeviceSize{extent.width} * extent.height * layers * 4;
        extent.width = std::max(extent.width / 2, 1U);
        extent.height = std::max(extent.height / 2, 1U);
    }

    VkImageMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, levels, 0, layers};
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 0, nullptr, 0, nullptr, 1, &barrier);
    vkCmdCopyBufferToImage(command, buffer, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, levels, regions.data());
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                         0, 0, nullptr, 0, nullptr, 1, &barrier);
}

VkSamplerCreateInfo material_sampler(bool linear, float anisotropy) {
    VkSamplerCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    info.magFilter = info.minFilter = linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    info.mipmapMode = linear ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    info.addressModeU = info.addressModeV = info.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    info.maxAnisotropy = linear ? anisotropy : 1.0F;
    info.anisotropyEnable = info.maxAnisotropy > 1.0F;
    info.maxLod = VK_LOD_CLAMP_NONE; // Each view limits sampling to its own uploaded levels.
    return info;
}

VkSamplerCreateInfo clamp_sampler_info(bool linear) {
    auto info = material_sampler(linear, 1.0F);
    info.addressModeU = info.addressModeV = info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    info.maxLod = 0.0F;
    info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    return info;
}
} // namespace libresource::render
