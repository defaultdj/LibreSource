#pragma once

#include "libresource/bsp/geometry.hpp"
#include "libresource/render/vulkan_context.hpp"
#include "libresource/texture/vtf.hpp"

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <vector>

namespace libresource::render {

struct RgbaImage {
    std::uint32_t width{};
    std::uint32_t height{};
    std::vector<std::uint8_t> pixels;
};

struct OrbitCamera {
    float yaw_degrees{45.0F};
    float elevation_degrees{35.26439F};
    float zoom{1.0F};
};

// Small offscreen Vulkan renderer used for BSP bring-up and regression images.
// The renderer uses a fixed neutral material and an inspection view. BSP
// displacement grids are reconstructed and can blend a secondary texture via
// vertex alpha, but full Source materials/lightmaps and displacement LOD/neighbor
// stitching are not implemented. Vulkan pipeline compilation data is retained for
// the lifetime of this renderer so repeated camera previews can reuse it.
class OffscreenRenderer {
public:
    explicit OffscreenRenderer(const VulkanContext& context);
    ~OffscreenRenderer();
    OffscreenRenderer(const OffscreenRenderer&) = delete;
    OffscreenRenderer& operator=(const OffscreenRenderer&) = delete;
    [[nodiscard]] RgbaImage render(const bsp::TriangleMesh& mesh, std::span<const texture::RgbaTexture> textures,
                                   std::uint32_t width, std::uint32_t height,
                                   bool apply_vertex_lighting = true,
                                   float view_yaw_degrees = 45.0F) const;
    [[nodiscard]] RgbaImage render(const bsp::TriangleMesh& mesh, std::span<const texture::RgbaTexture> textures,
                                   std::span<const std::optional<texture::RgbaTexture>> secondary_textures,
                                   std::span<const std::uint8_t> alpha_test,
                                   std::span<const float> alpha_test_reference,
                                   std::span<const std::uint8_t> translucent,
                                   std::uint32_t width, std::uint32_t height,
                                   bool apply_vertex_lighting = true,
                                   float view_yaw_degrees = 45.0F) const;
    [[nodiscard]] RgbaImage render(const bsp::TriangleMesh& mesh, std::span<const texture::RgbaTexture> textures,
                                   std::span<const std::optional<texture::RgbaTexture>> secondary_textures,
                                   std::span<const std::uint8_t> alpha_test,
                                   std::span<const float> alpha_test_reference,
                                   std::span<const std::uint8_t> translucent,
                                   std::uint32_t width, std::uint32_t height,
                                   bool apply_vertex_lighting, const OrbitCamera& camera) const;
    // Reuses GPU mesh/material resources across camera frames, retaining up to two
    // output sizes for draft/final rendering. The mesh and material data must remain
    // unchanged for the lifetime of each cached scene; use render() for mutable scenes.
    [[nodiscard]] RgbaImage render_interactive(
        const bsp::TriangleMesh& mesh, std::span<const texture::RgbaTexture> textures,
        std::span<const std::optional<texture::RgbaTexture>> secondary_textures,
        std::span<const std::uint8_t> alpha_test, std::span<const float> alpha_test_reference,
        std::span<const std::uint8_t> translucent, std::uint32_t width, std::uint32_t height,
        bool apply_vertex_lighting, const OrbitCamera& camera) const;

private:
    struct InteractiveCache;
    [[nodiscard]] RgbaImage render_impl(
        const bsp::TriangleMesh& mesh, std::span<const texture::RgbaTexture> textures,
        std::span<const std::optional<texture::RgbaTexture>> secondary_textures,
        std::span<const std::uint8_t> alpha_test, std::span<const float> alpha_test_reference,
        std::span<const std::uint8_t> translucent, std::uint32_t width, std::uint32_t height,
        bool apply_vertex_lighting, const OrbitCamera& camera, bool reuse_resources) const;
    const VulkanContext& context_;
    mutable std::mutex pipeline_cache_mutex_;
    mutable std::mutex interactive_cache_mutex_;
    mutable std::unique_ptr<InteractiveCache> interactive_cache_;
    mutable VkPipelineCache pipeline_cache_{VK_NULL_HANDLE};
};

} // namespace libresource::render
