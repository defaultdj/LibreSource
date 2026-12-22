#include "libresource/render/vulkan_context.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <string_view>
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

bool has_device_extension(VkPhysicalDevice device, const char* extension) {
    std::uint32_t count = 0;
    if (vkEnumerateDeviceExtensionProperties(device, nullptr, &count, nullptr) != VK_SUCCESS) return false;
    std::vector<VkExtensionProperties> extensions(count);
    if (vkEnumerateDeviceExtensionProperties(device, nullptr, &count, extensions.data()) != VK_SUCCESS) return false;
    return std::any_of(extensions.begin(), extensions.end(), [extension](const auto& item) {
        return std::strcmp(item.extensionName, extension) == 0;
    });
}

bool supports_instance_extension(const char* extension) {
    std::uint32_t count = 0;
    if (vkEnumerateInstanceExtensionProperties(nullptr, &count, nullptr) != VK_SUCCESS) return false;
    std::vector<VkExtensionProperties> extensions(count);
    if (vkEnumerateInstanceExtensionProperties(nullptr, &count, extensions.data()) != VK_SUCCESS) return false;
    return std::any_of(extensions.begin(), extensions.end(), [extension](const auto& item) {
        return std::strcmp(item.extensionName, extension) == 0;
    });
}

struct Candidate {
    VkPhysicalDevice device{VK_NULL_HANDLE};
    VkPhysicalDeviceProperties properties{};
    std::uint32_t graphics_family{};
    std::uint32_t present_family{};
    int score{};
};
} // namespace

VulkanContext::VulkanContext() {
    initialize({}, {});
}

VulkanContext::VulkanContext(std::span<const char* const> instance_extensions, SurfaceFactory create_surface) {
    if (!create_surface) throw std::invalid_argument("presentation Vulkan context requires a surface factory");
    initialize(instance_extensions, create_surface);
}

void VulkanContext::initialize(std::span<const char* const> instance_extensions,
                               const SurfaceFactory& create_surface) {
    try {
        for (const auto* extension : instance_extensions) {
            if (!extension || !supports_instance_extension(extension))
                throw std::runtime_error(std::string("required Vulkan instance extension is unavailable: ") +
                                         (extension ? extension : "<null>"));
        }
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
        instance_info.enabledExtensionCount = static_cast<std::uint32_t>(instance_extensions.size());
        instance_info.ppEnabledExtensionNames = instance_extensions.data();
        check(vkCreateInstance(&instance_info, nullptr, &instance_), "vkCreateInstance");

        if (create_surface) {
            surface_ = create_surface(instance_);
            if (surface_ == VK_NULL_HANDLE) throw std::runtime_error("SDL3 returned a null Vulkan surface");
        }

        std::uint32_t device_count = 0;
        check(vkEnumeratePhysicalDevices(instance_, &device_count, nullptr), "vkEnumeratePhysicalDevices");
        if (device_count == 0) throw std::runtime_error("Vulkan loader found no physical devices");
        std::vector<VkPhysicalDevice> devices(device_count);
        check(vkEnumeratePhysicalDevices(instance_, &device_count, devices.data()), "vkEnumeratePhysicalDevices");
        devices.resize(device_count);

        std::vector<Candidate> candidates;
        for (const auto physical_device : devices) {
            if (surface_ != VK_NULL_HANDLE && !has_device_extension(physical_device, VK_KHR_SWAPCHAIN_EXTENSION_NAME))
                continue;
            VkPhysicalDeviceProperties properties{};
            vkGetPhysicalDeviceProperties(physical_device, &properties);
            std::uint32_t family_count = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(physical_device, &family_count, nullptr);
            std::vector<VkQueueFamilyProperties> families(family_count);
            vkGetPhysicalDeviceQueueFamilyProperties(physical_device, &family_count, families.data());

            std::uint32_t graphics_family = UINT32_MAX;
            std::uint32_t present_family = UINT32_MAX;
            for (std::uint32_t i = 0; i < family_count; ++i) {
                if (families[i].queueCount == 0) continue;
                if (graphics_family == UINT32_MAX && (families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0)
                    graphics_family = i;
                if (surface_ != VK_NULL_HANDLE) {
                    VkBool32 supported = VK_FALSE;
                    check(vkGetPhysicalDeviceSurfaceSupportKHR(physical_device, i, surface_, &supported),
                          "vkGetPhysicalDeviceSurfaceSupportKHR");
                    if (supported && present_family == UINT32_MAX) present_family = i;
                }
            }
            if (graphics_family == UINT32_MAX) continue;
            if (surface_ != VK_NULL_HANDLE) {
                if (present_family == UINT32_MAX) continue;
                std::uint32_t format_count = 0;
                std::uint32_t mode_count = 0;
                check(vkGetPhysicalDeviceSurfaceFormatsKHR(physical_device, surface_, &format_count, nullptr),
                      "vkGetPhysicalDeviceSurfaceFormatsKHR");
                check(vkGetPhysicalDeviceSurfacePresentModesKHR(physical_device, surface_, &mode_count, nullptr),
                      "vkGetPhysicalDeviceSurfacePresentModesKHR");
                if (format_count == 0 || mode_count == 0) continue;
            } else {
                present_family = graphics_family;
            }

            int score = 0;
            switch (properties.deviceType) {
            case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU: score = 1000; break;
            case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: score = 500; break;
            case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU: score = 250; break;
            case VK_PHYSICAL_DEVICE_TYPE_CPU: score = 100; break;
            default: score = 10; break;
            }
            candidates.push_back({physical_device, properties, graphics_family, present_family, score});
        }
        if (candidates.empty())
            throw std::runtime_error(surface_ != VK_NULL_HANDLE
                ? "no Vulkan device supports graphics, presentation, VK_KHR_swapchain, surface formats, and present modes"
                : "no Vulkan device exposes a graphics queue");
        const auto selected = std::max_element(candidates.begin(), candidates.end(), [](const auto& lhs, const auto& rhs) {
            return lhs.score < rhs.score;
        });
        physical_device_ = selected->device;
        graphics_queue_family_ = selected->graphics_family;
        present_queue_family_ = selected->present_family;
        device_name_ = selected->properties.deviceName;
        api_version_ = selected->properties.apiVersion;

        const float queue_priority = 1.0F;
        std::vector<VkDeviceQueueCreateInfo> queue_infos;
        VkDeviceQueueCreateInfo graphics_queue_info{};
        graphics_queue_info.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        graphics_queue_info.queueFamilyIndex = graphics_queue_family_;
        graphics_queue_info.queueCount = 1;
        graphics_queue_info.pQueuePriorities = &queue_priority;
        queue_infos.push_back(graphics_queue_info);
        if (present_queue_family_ != graphics_queue_family_) {
            VkDeviceQueueCreateInfo present_queue_info{};
            present_queue_info.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
            present_queue_info.queueFamilyIndex = present_queue_family_;
            present_queue_info.queueCount = 1;
            present_queue_info.pQueuePriorities = &queue_priority;
            queue_infos.push_back(present_queue_info);
        }

        VkPhysicalDeviceFeatures supported{}, enabled{};
        vkGetPhysicalDeviceFeatures(physical_device_, &supported);
        if (supported.samplerAnisotropy) {
            float requested = 8.0F;
            if (const char* value = std::getenv("LIBRESOURCE_ANISOTROPY")) {
                const std::string_view setting(value);
                if (setting == "0" || setting == "1") requested = 1.0F;
                else if (setting == "2") requested = 2.0F;
                else if (setting == "4") requested = 4.0F;
                else if (setting == "16") requested = 16.0F;
            }
            material_anisotropy_ = std::min(requested, selected->properties.limits.maxSamplerAnisotropy);
            enabled.samplerAnisotropy = material_anisotropy_ > 1.0F;
        }

        const char* swapchain_extension = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
        VkDeviceCreateInfo device_info{};
        device_info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        device_info.pEnabledFeatures = &enabled;
        device_info.queueCreateInfoCount = static_cast<std::uint32_t>(queue_infos.size());
        device_info.pQueueCreateInfos = queue_infos.data();
        if (surface_ != VK_NULL_HANDLE) {
            device_info.enabledExtensionCount = 1;
            device_info.ppEnabledExtensionNames = &swapchain_extension;
        }
        check(vkCreateDevice(physical_device_, &device_info, nullptr, &device_), "vkCreateDevice");
        vkGetDeviceQueue(device_, graphics_queue_family_, 0, &graphics_queue_);
        vkGetDeviceQueue(device_, present_queue_family_, 0, &present_queue_);
        if (graphics_queue_ == VK_NULL_HANDLE || present_queue_ == VK_NULL_HANDLE)
            throw std::runtime_error("Vulkan returned a null graphics or presentation queue");
    } catch (...) {
        if (device_ != VK_NULL_HANDLE) vkDestroyDevice(device_, nullptr);
        if (surface_ != VK_NULL_HANDLE && instance_ != VK_NULL_HANDLE)
            vkDestroySurfaceKHR(instance_, surface_, nullptr);
        if (instance_ != VK_NULL_HANDLE) vkDestroyInstance(instance_, nullptr);
        device_ = VK_NULL_HANDLE;
        surface_ = VK_NULL_HANDLE;
        instance_ = VK_NULL_HANDLE;
        throw;
    }
}

VulkanContext::~VulkanContext() {
    if (device_ != VK_NULL_HANDLE) vkDestroyDevice(device_, nullptr);
    if (surface_ != VK_NULL_HANDLE && instance_ != VK_NULL_HANDLE)
        vkDestroySurfaceKHR(instance_, surface_, nullptr);
    if (instance_ != VK_NULL_HANDLE) vkDestroyInstance(instance_, nullptr);
}

} // namespace libresource::render
