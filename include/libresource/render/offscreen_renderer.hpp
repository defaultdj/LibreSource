#pragma once

#include "libresource/bsp/geometry.hpp"
#include "libresource/render/vulkan_context.hpp"
#include "libresource/texture/vtf.hpp"

#include <cstdint>
#include <span>
#include <vector>

namespace libresource::render {

struct RgbaImage {
    std::uint32_t width{};
    std::uint32_t height{};
    std::vector<std::uint8_t> pixels;
};

// Small offscreen Vulkan renderer used for BSP bring-up and regression images.
// The first pass uses a fixed neutral material and an isometric view; it does
// not yet implement Source materials, lightmaps, or displacement tessellation.
class OffscreenRenderer {
public:
    explicit OffscreenRenderer(const VulkanContext& context) : context_(context) {}
    [[nodiscard]] RgbaImage render(const bsp::TriangleMesh& mesh, std::span<const texture::RgbaTexture> textures,
                                   std::uint32_t width, std::uint32_t height,
                                   bool apply_vertex_lighting = true,
                                   float view_yaw_degrees = 45.0F) const;

private:
    const VulkanContext& context_;
};

} // namespace libresource::render
