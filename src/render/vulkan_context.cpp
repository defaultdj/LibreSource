#include "libresource/render/vulkan_context.hpp"

#include <algorithm>
#include <array>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace libresource::render {
namespace {
void check(VkResult result, const char* operation) {
    if (result == VK_SUCCESS) return;
    std::ostringstream message;
    message << operation << " failed with VkResult " << static_cast<int>(result);
    throw std::runtime_error(message.str());
}

struct Candidate {
    VkPhysicalDevice device{VK_NULL_HANDLE};
    VkPhysicalDeviceProperties properties{};
    std::uint32_t graphics_family{};
    int score{};
};
} // namespace

VulkanContext::VulkanContext() {
    try {
        VkApplicationInfo application{};
        application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
        application.pApplicationName = "LibreSource";
        application.applicationVersion = VK_MAKE_VERSION(0, 1, 0);
        application.pEngineName = "LibreSource";
        application.engineVersion = VK_MAKE_VERSION(0, 1, 0);
        application.apiVersion = VK_API_VERSION_1_0;

        VkInstanceCreateInfo instance_info{};
        instance_info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
        instance_info.pApplicationInfo = &application;
        check(vkCreateInstance(&instance_info, nullptr, &instance_), "vkCreateInstance");

        std::uint32_t device_count = 0;
        check(vkEnumeratePhysicalDevices(instance_, &device_count, nullptr), "vkEnumeratePhysicalDevices");
        if (device_count == 0) throw std::runtime_error("Vulkan loader found no physical devices");
        std::vector<VkPhysicalDevice> devices(device_count);
        check(vkEnumeratePhysicalDevices(instance_, &device_count, devices.data()), "vkEnumeratePhysicalDevices");
        devices.resize(device_count);

        std::vector<Candidate> candidates;
        for (const auto physical_device : devices) {
            VkPhysicalDeviceProperties properties{};
            vkGetPhysicalDeviceProperties(physical_device, &properties);
            std::uint32_t family_count = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(physical_device, &family_count, nullptr);
            std::vector<VkQueueFamilyProperties> families(family_count);
            vkGetPhysicalDeviceQueueFamilyProperties(physical_device, &family_count, families.data());

            const auto family = std::find_if(families.begin(), families.end(), [](const auto& item) {
                return item.queueCount > 0 && (item.queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0;
            });
            if (family == families.end()) continue;

            int score = 0;
            switch (properties.deviceType) {
            case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU: score = 1000; break;
            case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: score = 500; break;
            case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU: score = 250; break;
            case VK_PHYSICAL_DEVICE_TYPE_CPU: score = 100; break;
            default: score = 10; break;
            }
            candidates.push_back({physical_device, properties,
                static_cast<std::uint32_t>(std::distance(families.begin(), family)), score});
        }
        if (candidates.empty()) throw std::runtime_error("no Vulkan device exposes a graphics queue");
        const auto selected = std::max_element(candidates.begin(), candidates.end(), [](const auto& lhs, const auto& rhs) {
            return lhs.score < rhs.score;
        });
        physical_device_ = selected->device;
        graphics_queue_family_ = selected->graphics_family;
        device_name_ = selected->properties.deviceName;
        api_version_ = selected->properties.apiVersion;

        constexpr float queue_priority = 1.0F;
        VkDeviceQueueCreateInfo queue_info{};
        queue_info.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        queue_info.queueFamilyIndex = graphics_queue_family_;
        queue_info.queueCount = 1;
        queue_info.pQueuePriorities = &queue_priority;

        VkDeviceCreateInfo device_info{};
        device_info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        device_info.queueCreateInfoCount = 1;
        device_info.pQueueCreateInfos = &queue_info;
        check(vkCreateDevice(physical_device_, &device_info, nullptr, &device_), "vkCreateDevice");
        vkGetDeviceQueue(device_, graphics_queue_family_, 0, &graphics_queue_);
        if (graphics_queue_ == VK_NULL_HANDLE) throw std::runtime_error("Vulkan returned a null graphics queue");
    } catch (...) {
        if (device_ != VK_NULL_HANDLE) vkDestroyDevice(device_, nullptr);
        if (instance_ != VK_NULL_HANDLE) vkDestroyInstance(instance_, nullptr);
        device_ = VK_NULL_HANDLE;
        instance_ = VK_NULL_HANDLE;
        throw;
    }
}

VulkanContext::~VulkanContext() {
    if (device_ != VK_NULL_HANDLE) vkDestroyDevice(device_, nullptr);
    if (instance_ != VK_NULL_HANDLE) vkDestroyInstance(instance_, nullptr);
}

} // namespace libresource::render
