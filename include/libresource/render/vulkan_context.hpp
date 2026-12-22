#pragma once

#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <vector>

#include <vulkan/vulkan.h>

namespace libresource::render {

class VulkanContext {
public:
    using SurfaceFactory = std::function<VkSurfaceKHR(VkInstance)>;

    // Headless context used by Vulkan CLI/offscreen commands.
    VulkanContext();
    // Presentation context. The caller owns the native window and must keep it
    // alive until this context and its surface have been destroyed.
    VulkanContext(std::span<const char* const> instance_extensions, SurfaceFactory create_surface);
    ~VulkanContext();

    VulkanContext(const VulkanContext&) = delete;
    VulkanContext& operator=(const VulkanContext&) = delete;
    VulkanContext(VulkanContext&&) = delete;
    VulkanContext& operator=(VulkanContext&&) = delete;

    [[nodiscard]] const std::string& device_name() const noexcept { return device_name_; }
    [[nodiscard]] float material_anisotropy() const noexcept { return material_anisotropy_; }
    [[nodiscard]] std::uint32_t api_version() const noexcept { return api_version_; }
    [[nodiscard]] std::uint32_t graphics_queue_family() const noexcept { return graphics_queue_family_; }
    [[nodiscard]] std::uint32_t present_queue_family() const noexcept { return present_queue_family_; }
    [[nodiscard]] VkInstance instance() const noexcept { return instance_; }
    [[nodiscard]] VkSurfaceKHR surface() const noexcept { return surface_; }
    [[nodiscard]] bool has_surface() const noexcept { return surface_ != VK_NULL_HANDLE; }
    [[nodiscard]] VkPhysicalDevice physical_device() const noexcept { return physical_device_; }
    [[nodiscard]] VkDevice device() const noexcept { return device_; }
    [[nodiscard]] VkQueue graphics_queue() const noexcept { return graphics_queue_; }
    [[nodiscard]] VkQueue present_queue() const noexcept { return present_queue_; }

private:
    void initialize(std::span<const char* const> instance_extensions, const SurfaceFactory& create_surface);

    float material_anisotropy_{1.0F};
    VkInstance instance_{VK_NULL_HANDLE};
    VkSurfaceKHR surface_{VK_NULL_HANDLE};
    VkPhysicalDevice physical_device_{VK_NULL_HANDLE};
    VkDevice device_{VK_NULL_HANDLE};
    VkQueue graphics_queue_{VK_NULL_HANDLE};
    VkQueue present_queue_{VK_NULL_HANDLE};
    std::uint32_t graphics_queue_family_{};
    std::uint32_t present_queue_family_{};
    std::uint32_t api_version_{};
    std::string device_name_;
};

} // namespace libresource::render
