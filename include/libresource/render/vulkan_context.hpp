#pragma once

#include <cstdint>
#include <string>

#include <vulkan/vulkan.h>

namespace libresource::render {

// Minimal Vulkan bootstrap. It creates an instance, selects a physical device
// with a graphics-capable queue, and creates a logical device. No window or
// swapchain is created yet; those belong to the next renderer milestone.
class VulkanContext {
public:
    VulkanContext();
    ~VulkanContext();

    VulkanContext(const VulkanContext&) = delete;
    VulkanContext& operator=(const VulkanContext&) = delete;
    VulkanContext(VulkanContext&&) = delete;
    VulkanContext& operator=(VulkanContext&&) = delete;

    [[nodiscard]] const std::string& device_name() const noexcept { return device_name_; }
    [[nodiscard]] std::uint32_t api_version() const noexcept { return api_version_; }
    [[nodiscard]] std::uint32_t graphics_queue_family() const noexcept { return graphics_queue_family_; }
    [[nodiscard]] VkPhysicalDevice physical_device() const noexcept { return physical_device_; }
    [[nodiscard]] VkDevice device() const noexcept { return device_; }
    [[nodiscard]] VkQueue graphics_queue() const noexcept { return graphics_queue_; }

private:
    VkInstance instance_{VK_NULL_HANDLE};
    VkPhysicalDevice physical_device_{VK_NULL_HANDLE};
    VkDevice device_{VK_NULL_HANDLE};
    VkQueue graphics_queue_{VK_NULL_HANDLE};
    std::uint32_t graphics_queue_family_{};
    std::uint32_t api_version_{};
    std::string device_name_;
};

} // namespace libresource::render
