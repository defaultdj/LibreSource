#pragma once

#include "libresource/model/scene.hpp"
#include "libresource/render/camera.hpp"
#include "libresource/render/realtime_scene.hpp"
#include "libresource/render/vulkan_context.hpp"

#include <cstdint>
#include <memory>
#include <vector>

namespace libresource::render {

struct RealtimeRendererStats {
    VkFormat surface_format{VK_FORMAT_UNDEFINED};
    VkFormat depth_format{VK_FORMAT_UNDEFINED};
    VkPresentModeKHR present_mode{VK_PRESENT_MODE_FIFO_KHR};
    VkExtent2D extent{};
    std::uint32_t swapchain_images{};
    std::uint32_t frames_in_flight{};
    std::uint32_t material_count{};
    std::uint32_t texture_count{};
    std::uint32_t transparent_face_count{};
    std::uint64_t vertex_bytes{};
    std::uint64_t index_bytes{};
    std::uint64_t texture_bytes{};
    std::uint64_t lower_mip_bytes{};
    std::uint32_t mipmapped_textures{};
    float material_anisotropy{1.0F};
    std::uint32_t opaque_batch_count{};
};

class RealtimeRenderer {
public:
    RealtimeRenderer(const VulkanContext& context, const bsp::TriangleMesh& mesh,
                     const model::SceneMaterialTextures& textures,
                     std::uint32_t pixel_width, std::uint32_t pixel_height);
    ~RealtimeRenderer();
    RealtimeRenderer(const RealtimeRenderer&) = delete;
    RealtimeRenderer& operator=(const RealtimeRenderer&) = delete;

    // This scene owns a copy of the initial state. Changes affect the next draw.
    [[nodiscard]] runtime::EntityWorld& entities() noexcept;
    void show_brush_entities(bool show) noexcept;

    // Returns false when the drawable extent is zero/minimized or the frame was
    // skipped while recreating the swapchain.
    [[nodiscard]] bool draw(const OrbitCamera& camera, std::uint32_t pixel_width,
                            std::uint32_t pixel_height);
    [[nodiscard]] const RealtimeRendererStats& stats() const noexcept { return stats_; }

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    RealtimeRendererStats stats_;
};

} // namespace libresource::render
