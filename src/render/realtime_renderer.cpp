#include "libresource/render/realtime_renderer.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>
#include <span>

namespace libresource::render {
namespace {
constexpr std::uint32_t kFramesInFlight = 2;
constexpr VkFormat kTextureFormat = VK_FORMAT_R8G8B8A8_UNORM;

void check(VkResult result, const char* operation) {
    if (result == VK_SUCCESS) return;
    throw std::runtime_error(std::string(operation) + " failed with VkResult " +
                             std::to_string(static_cast<int>(result)));
}

struct BufferResource {
    VkBuffer buffer{VK_NULL_HANDLE};
    VkDeviceMemory memory{VK_NULL_HANDLE};
};

struct ImageResource {
    VkImage image{VK_NULL_HANDLE};
    VkDeviceMemory memory{VK_NULL_HANDLE};
    VkImageView view{VK_NULL_HANDLE};
};

struct MaterialPushConstants {
    float alpha_test_enabled{};
    float alpha_test_reference{};
    float translucent_enabled{};
};
static_assert(sizeof(MaterialPushConstants) == 12);
static_assert(sizeof(CameraMatrix) == 64);
static_assert(std::is_standard_layout_v<bsp::MeshVertex>);
static_assert(offsetof(bsp::MeshVertex, position) == 0);
static_assert(offsetof(bsp::MeshVertex, uv) == sizeof(float) * 3);
static_assert(offsetof(bsp::MeshVertex, light) == sizeof(float) * 5);
static_assert(offsetof(bsp::MeshVertex, blend_alpha) == sizeof(float) * 8);
static_assert(sizeof(bsp::MeshVertex) == sizeof(float) * 9);

std::vector<std::uint32_t> read_spirv(const std::string& path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) throw std::runtime_error("cannot open compiled shader: " + path);
    const auto end = input.tellg();
    if (end <= 0 || end % 4 != 0) throw std::runtime_error("invalid SPIR-V file size: " + path);
    std::vector<std::uint32_t> code(static_cast<std::size_t>(end) / sizeof(std::uint32_t));
    input.seekg(0);
    if (!input.read(reinterpret_cast<char*>(code.data()), end))
        throw std::runtime_error("cannot read compiled shader: " + path);
    return code;
}

VkShaderModule make_shader(VkDevice device, const std::string& path) {
    const auto code = read_spirv(path);
    VkShaderModuleCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    info.codeSize = code.size() * sizeof(std::uint32_t);
    info.pCode = code.data();
    VkShaderModule module = VK_NULL_HANDLE;
    check(vkCreateShaderModule(device, &info, nullptr, &module), "vkCreateShaderModule");
    return module;
}

bool is_srgb_format(VkFormat format) {
    return format == VK_FORMAT_B8G8R8A8_SRGB || format == VK_FORMAT_R8G8B8A8_SRGB;
}

const char* present_mode_name(VkPresentModeKHR mode) {
    switch (mode) {
    case VK_PRESENT_MODE_FIFO_KHR: return "FIFO";
    case VK_PRESENT_MODE_MAILBOX_KHR: return "MAILBOX";
    case VK_PRESENT_MODE_IMMEDIATE_KHR: return "IMMEDIATE";
    case VK_PRESENT_MODE_FIFO_RELAXED_KHR: return "FIFO_RELAXED";
    default: return "UNKNOWN";
    }
}

VkCompositeAlphaFlagBitsKHR choose_composite_alpha(VkCompositeAlphaFlagsKHR supported) {
    constexpr std::array<VkCompositeAlphaFlagBitsKHR, 4> choices{
        VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
        VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR,
        VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR,
        VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR};
    for (const auto choice : choices) if ((supported & choice) != 0) return choice;
    throw std::runtime_error("surface exposes no supported composite-alpha mode");
}

} // namespace

struct RealtimeRenderer::Impl {
    struct Frame {
        VkCommandPool command_pool{VK_NULL_HANDLE};
        VkCommandBuffer command_buffer{VK_NULL_HANDLE};
        VkSemaphore image_available{VK_NULL_HANDLE};
        VkFence fence{VK_NULL_HANDLE};
    };

    explicit Impl(const VulkanContext& owner) : context(owner), device(owner.device()) {
        const char* debug = std::getenv("LIBRESOURCE_DEBUG_WINDOW");
        window_debug = debug && std::strcmp(debug, "0") != 0 && std::strcmp(debug, "false") != 0;
    }
    ~Impl() { cleanup(); }

    const VulkanContext& context;
    VkDevice device{VK_NULL_HANDLE};
    PreparedRealtimeScene prepared;
    RealtimeRendererStats stats;
    std::vector<std::uint8_t> alpha_test;
    std::vector<float> alpha_reference;
    std::vector<std::uint8_t> translucent;
    std::vector<std::size_t> transparent_order;

    BufferResource vertex_buffer;
    BufferResource index_buffer;
    std::vector<ImageResource> base_textures;
    std::vector<ImageResource> secondary_textures;
    ImageResource sky_texture;
    VkSampler sky_sampler{VK_NULL_HANDLE};
    VkPipeline sky_pipeline{VK_NULL_HANDLE};
    VkPipeline water_pipeline{VK_NULL_HANDLE};
    std::vector<model::WaterSide> water;
    const std::chrono::steady_clock::time_point start_time = std::chrono::steady_clock::now();
    VkDeviceSize sky_vertex_offset{};
    std::uint32_t sky_vertex_count{};
    VkSampler sampler{VK_NULL_HANDLE};
    VkDescriptorSetLayout descriptor_layout{VK_NULL_HANDLE};
    VkDescriptorPool descriptor_pool{VK_NULL_HANDLE};
    std::vector<VkDescriptorSet> descriptor_sets;
    VkPipelineLayout pipeline_layout{VK_NULL_HANDLE};
    VkPipeline opaque_pipeline{VK_NULL_HANDLE};
    VkPipeline transparent_pipeline{VK_NULL_HANDLE};

    VkSwapchainKHR swapchain{VK_NULL_HANDLE};
    std::vector<VkImage> swapchain_images;
    std::vector<VkImageView> swapchain_views;
    std::vector<ImageResource> depth_images;
    std::vector<VkFramebuffer> framebuffers;
    std::vector<VkSemaphore> render_finished;
    std::vector<VkFence> images_in_flight;
    std::array<Frame, kFramesInFlight> frames{};
    std::uint32_t current_frame{};
    VkRenderPass render_pass{VK_NULL_HANDLE};
    VkFormat depth_format{VK_FORMAT_UNDEFINED};
    std::uint32_t last_requested_width{};
    std::uint32_t last_requested_height{};
    bool window_debug{};
    bool has_created_swapchain{};
    bool initialized{};

    void initialize(const bsp::TriangleMesh& mesh, const model::SceneMaterialTextures& textures,
                    std::uint32_t width, std::uint32_t height) {
        if (!context.has_surface()) throw std::runtime_error("realtime renderer requires a presentation surface");
        if (mesh.vertices.empty() || mesh.indices.empty())
            throw std::runtime_error("cannot start realtime renderer with an empty scene mesh");
        if (textures.base.size() != mesh.materials.size() && !mesh.materials.empty())
            throw std::runtime_error("one decoded base texture is required for each scene material");
        const auto material_count = std::max<std::size_t>(mesh.materials.size(), 1);
        if (!textures.secondary.empty() && textures.secondary.size() != material_count)
            throw std::runtime_error("secondary texture slots do not match scene materials");
        if (!textures.alpha_test.empty() && textures.alpha_test.size() != material_count)
            throw std::runtime_error("alpha-test flags do not match scene materials");
        if (!textures.alpha_test_reference.empty() && textures.alpha_test_reference.size() != material_count)
            throw std::runtime_error("alpha-test references do not match scene materials");
        if (!textures.translucent.empty() && textures.translucent.size() != material_count)
            throw std::runtime_error("translucency flags do not match scene materials");

        if (!textures.water.empty() && textures.water.size() != material_count)
            throw std::runtime_error("water slots do not match scene materials");
        water = textures.water;
        alpha_test = textures.alpha_test;
        alpha_reference = textures.alpha_test_reference;
        translucent = textures.translucent;
        prepared = prepare_realtime_scene(mesh, alpha_test, translucent);
        transparent_order.resize(prepared.transparent_faces.size());
        std::iota(transparent_order.begin(), transparent_order.end(), 0U);

        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(context.physical_device(), &properties);
        stats.frames_in_flight = kFramesInFlight;
        stats.material_count = static_cast<std::uint32_t>(material_count);
        stats.opaque_batch_count = static_cast<std::uint32_t>(prepared.opaque_batches.size());
        stats.transparent_face_count = static_cast<std::uint32_t>(prepared.transparent_faces.size());
        stats.vertex_bytes = static_cast<std::uint64_t>(mesh.vertices.size()) * sizeof(bsp::MeshVertex);
        stats.index_bytes = static_cast<std::uint64_t>(prepared.indices.size()) * sizeof(std::uint32_t);
        if (stats.vertex_bytes == 0 || stats.index_bytes == 0)
            throw std::runtime_error("realtime scene buffers must not be empty");
        if (mesh.vertices.size() > std::numeric_limits<std::uint32_t>::max() ||
            prepared.indices.size() > std::numeric_limits<std::uint32_t>::max())
            throw std::runtime_error("realtime scene exceeds 32-bit Vulkan draw limits");

        std::vector<texture::RgbaTexture> fallback;
        if (textures.base.empty()) fallback.push_back({1, 1, 0, {255, 255, 255, 255}});
        const auto base = textures.base.empty() ? std::span<const texture::RgbaTexture>(fallback)
                                                : std::span<const texture::RgbaTexture>(textures.base);
        if (base.size() != material_count)
            throw std::runtime_error("base texture slot count does not match scene material count");
        const std::uint32_t max_dimension = properties.limits.maxImageDimension2D;
        const auto validate_texture = [max_dimension](const texture::RgbaTexture& image) {
            const auto expected = static_cast<std::uint64_t>(image.width) * image.height * 4;
            if (image.width == 0 || image.height == 0 || image.width > max_dimension || image.height > max_dimension ||
                expected != image.pixels.size())
                throw std::runtime_error("scene contains an invalid or device-oversized texture");
        };
        for (const auto& image : base) validate_texture(image);
        for (const auto& image : textures.secondary) if (image) validate_texture(*image);
        const auto secondary_count = static_cast<std::size_t>(std::count_if(textures.secondary.begin(), textures.secondary.end(),
            [](const auto& item) { return item.has_value(); }));
        if (textures.sky) {
            const auto size = textures.sky->size;
            if (!size || size > properties.limits.maxImageDimensionCube ||
                textures.sky->pixels.size() / 24 != std::uint64_t{size} * size ||
                textures.sky->pixels.size() % 24 != 0)
                throw std::runtime_error("invalid sky cubemap dimensions");
            if (mesh.sky.positions.empty() || mesh.sky.positions.size() % 3 ||
                mesh.sky.positions.size() > std::numeric_limits<std::uint32_t>::max())
                throw std::runtime_error("invalid sky triangle list");
            sky_vertex_count = static_cast<std::uint32_t>(mesh.sky.positions.size());
            sky_vertex_offset = stats.vertex_bytes;
            stats.vertex_bytes += VkDeviceSize{sky_vertex_count} * sizeof(mesh.sky.positions.front());
        }
        const auto image_count = base.size() + secondary_count + textures.sky.has_value();
        if (image_count > std::numeric_limits<std::uint32_t>::max())
            throw std::runtime_error("scene has too many GPU texture images");
        stats.texture_count = static_cast<std::uint32_t>(image_count);
        stats.texture_bytes = textures.sky ? textures.sky->pixels.size() : 0;
        for (const auto& image : base) stats.texture_bytes += image.pixels.size();
        for (const auto& image : textures.secondary) if (image) stats.texture_bytes += image->pixels.size();
        for (const float reference : alpha_reference)
            if (!std::isfinite(reference) || reference < 0.0F || reference > 1.0F)
                throw std::runtime_error("alpha-test reference must be finite and between zero and one");

        select_depth_format();
        create_scene_resources(mesh, base, textures);
        if (width == 0 || height == 0) throw std::runtime_error("initial Vulkan drawable extent is zero");
        if (!recreate_swapchain(width, height, "initial", true))
            throw std::runtime_error("Vulkan surface has a zero drawable extent during initialization");
        create_frames();
        initialized = true;
    }

    std::uint32_t find_memory_type(std::uint32_t filter, VkMemoryPropertyFlags flags) const {
        VkPhysicalDeviceMemoryProperties properties{};
        vkGetPhysicalDeviceMemoryProperties(context.physical_device(), &properties);
        for (std::uint32_t i = 0; i < properties.memoryTypeCount; ++i)
            if ((filter & (1U << i)) != 0 && (properties.memoryTypes[i].propertyFlags & flags) == flags) return i;
        throw std::runtime_error("Vulkan device has no compatible memory type");
    }

    void create_buffer(VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags memory_flags,
                       BufferResource& output) {
        VkBufferCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        info.size = size;
        info.usage = usage;
        info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        check(vkCreateBuffer(device, &info, nullptr, &output.buffer), "vkCreateBuffer");
        try {
            VkMemoryRequirements requirements{};
            vkGetBufferMemoryRequirements(device, output.buffer, &requirements);
            VkMemoryAllocateInfo allocation{};
            allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
            allocation.allocationSize = requirements.size;
            allocation.memoryTypeIndex = find_memory_type(requirements.memoryTypeBits, memory_flags);
            check(vkAllocateMemory(device, &allocation, nullptr, &output.memory), "vkAllocateMemory(buffer)");
            check(vkBindBufferMemory(device, output.buffer, output.memory, 0), "vkBindBufferMemory");
        } catch (...) {
            destroy_buffer(output);
            throw;
        }
    }

    void create_image(std::uint32_t width, std::uint32_t height, VkFormat format,
                      VkImageUsageFlags usage, VkImageAspectFlags aspect, ImageResource& output, bool cube = false) {
        VkImageCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        info.imageType = VK_IMAGE_TYPE_2D;
        info.format = format;
        info.extent = {width, height, 1};
        info.mipLevels = 1;
        info.arrayLayers = cube ? 6U : 1U;
        if (cube) info.flags = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
        info.samples = VK_SAMPLE_COUNT_1_BIT;
        info.tiling = VK_IMAGE_TILING_OPTIMAL;
        info.usage = usage;
        info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        check(vkCreateImage(device, &info, nullptr, &output.image), "vkCreateImage");
        VkMemoryRequirements requirements{};
        vkGetImageMemoryRequirements(device, output.image, &requirements);
        VkMemoryAllocateInfo allocation{};
        allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        allocation.allocationSize = requirements.size;
        allocation.memoryTypeIndex = find_memory_type(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        check(vkAllocateMemory(device, &allocation, nullptr, &output.memory), "vkAllocateMemory(image)");
        check(vkBindImageMemory(device, output.image, output.memory, 0), "vkBindImageMemory");
        VkImageViewCreateInfo view{};
        view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        view.image = output.image;
        view.viewType = cube ? VK_IMAGE_VIEW_TYPE_CUBE : VK_IMAGE_VIEW_TYPE_2D;
        view.format = format;
        view.subresourceRange = {aspect, 0, 1, 0, info.arrayLayers};
        check(vkCreateImageView(device, &view, nullptr, &output.view), "vkCreateImageView");
    }

    void destroy_buffer(BufferResource& buffer) noexcept {
        if (buffer.buffer != VK_NULL_HANDLE) vkDestroyBuffer(device, buffer.buffer, nullptr);
        if (buffer.memory != VK_NULL_HANDLE) vkFreeMemory(device, buffer.memory, nullptr);
        buffer = {};
    }

    void destroy_image(ImageResource& image) noexcept {
        if (image.view != VK_NULL_HANDLE) vkDestroyImageView(device, image.view, nullptr);
        if (image.image != VK_NULL_HANDLE) vkDestroyImage(device, image.image, nullptr);
        if (image.memory != VK_NULL_HANDLE) vkFreeMemory(device, image.memory, nullptr);
        image = {};
    }

    void select_depth_format() {
        constexpr std::array<VkFormat, 3> candidates{
            VK_FORMAT_D32_SFLOAT, VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D16_UNORM};
        for (const auto format : candidates) {
            VkFormatProperties properties{};
            vkGetPhysicalDeviceFormatProperties(context.physical_device(), format, &properties);
            if ((properties.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0) {
                depth_format = format;
                return;
            }
        }
        throw std::runtime_error("Vulkan device has no supported depth attachment format");
    }

    void create_scene_resources(const bsp::TriangleMesh& mesh, std::span<const texture::RgbaTexture> base,
                                const model::SceneMaterialTextures& textures) {
        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(context.physical_device(), &properties);
        VkFormatProperties texture_properties{};
        vkGetPhysicalDeviceFormatProperties(context.physical_device(), kTextureFormat, &texture_properties);
        if ((texture_properties.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) == 0)
            throw std::runtime_error("device cannot sample RGBA8 material textures");

        const auto swap_support = query_swapchain_support();
        auto expected_swap_images = std::max(2U, swap_support.capabilities.minImageCount + 1U);
        if (swap_support.capabilities.maxImageCount != 0)
            expected_swap_images = std::min(expected_swap_images, swap_support.capabilities.maxImageCount);
        const auto secondary_image_count = static_cast<std::uint64_t>(std::count_if(
            textures.secondary.begin(), textures.secondary.end(), [](const auto& item) { return item.has_value(); }));
        const auto estimated_allocations = 3ULL + base.size() + secondary_image_count + textures.sky.has_value() + expected_swap_images;
        if (estimated_allocations > properties.limits.maxMemoryAllocationCount)
            throw std::runtime_error("scene and swapchain would exceed VkPhysicalDeviceLimits::maxMemoryAllocationCount");

        constexpr auto host_size_max = std::numeric_limits<std::size_t>::max();
        if (stats.vertex_bytes > host_size_max || stats.index_bytes > host_size_max - static_cast<std::size_t>(stats.vertex_bytes))
            throw std::runtime_error("scene buffer sizes overflow host address space");
        std::size_t upload_bytes = static_cast<std::size_t>(stats.vertex_bytes + stats.index_bytes);
        const auto align4 = [host_size_max](std::size_t value) {
            if (value > host_size_max - 3U)
                throw std::runtime_error("scene upload size overflows host address space");
            return (value + 3U) & ~std::size_t{3U};
        };
        upload_bytes = align4(upload_bytes);
        const auto reserve_payload = [&](std::size_t size) {
            if (size > host_size_max - upload_bytes)
                throw std::runtime_error("scene texture staging size overflows host address space");
            const auto offset = upload_bytes;
            upload_bytes = align4(upload_bytes + size);
            return static_cast<VkDeviceSize>(offset);
        };
        std::vector<VkDeviceSize> base_offsets(base.size());
        std::vector<VkDeviceSize> secondary_offsets(textures.secondary.size(), 0);
        for (std::size_t i = 0; i < base.size(); ++i) base_offsets[i] = reserve_payload(base[i].pixels.size());
        for (std::size_t i = 0; i < textures.secondary.size(); ++i)
            if (textures.secondary[i]) secondary_offsets[i] = reserve_payload(textures.secondary[i]->pixels.size());
        const auto sky_offset = textures.sky ? reserve_payload(textures.sky->pixels.size()) : 0;
        if (upload_bytes == 0) throw std::runtime_error("realtime scene upload buffer is empty");
        if constexpr (sizeof(std::size_t) > sizeof(VkDeviceSize)) {
            if (upload_bytes > static_cast<std::size_t>(std::numeric_limits<VkDeviceSize>::max()))
                throw std::runtime_error("scene staging data size overflows VkDeviceSize");
        }

        BufferResource staging;
        create_buffer(upload_bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, staging);
        void* mapped = nullptr;
        check(vkMapMemory(device, staging.memory, 0, upload_bytes, 0, &mapped), "vkMapMemory(scene staging)");
        auto* destination = static_cast<std::uint8_t*>(mapped);
        std::memcpy(destination, mesh.vertices.data(), mesh.vertices.size() * sizeof(bsp::MeshVertex));
        if (textures.sky) {
            std::memcpy(destination + sky_vertex_offset, mesh.sky.positions.data(),
                        mesh.sky.positions.size() * sizeof(mesh.sky.positions.front()));
            std::memcpy(destination + sky_offset, textures.sky->pixels.data(), textures.sky->pixels.size());
        }
        std::memcpy(destination + stats.vertex_bytes, prepared.indices.data(), static_cast<std::size_t>(stats.index_bytes));
        for (std::size_t i = 0; i < base.size(); ++i)
            std::memcpy(destination + base_offsets[i], base[i].pixels.data(), base[i].pixels.size());
        for (std::size_t i = 0; i < textures.secondary.size(); ++i)
            if (textures.secondary[i])
                std::memcpy(destination + secondary_offsets[i], textures.secondary[i]->pixels.data(),
                            textures.secondary[i]->pixels.size());
        vkUnmapMemory(device, staging.memory);

        create_buffer(stats.vertex_bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                      VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, vertex_buffer);
        create_buffer(stats.index_bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
                      VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, index_buffer);
        base_textures.resize(base.size());
        for (std::size_t i = 0; i < base.size(); ++i)
            create_image(base[i].width, base[i].height, kTextureFormat,
                         VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                         VK_IMAGE_ASPECT_COLOR_BIT, base_textures[i]);
        if (!textures.secondary.empty()) {
            secondary_textures.resize(textures.secondary.size());
            for (std::size_t i = 0; i < textures.secondary.size(); ++i)
                if (textures.secondary[i])
                    create_image(textures.secondary[i]->width, textures.secondary[i]->height, kTextureFormat,
                                 VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                                 VK_IMAGE_ASPECT_COLOR_BIT, secondary_textures[i]);
        }

        VkFormatProperties filter_properties{};
        vkGetPhysicalDeviceFormatProperties(context.physical_device(), kTextureFormat, &filter_properties);
        VkSamplerCreateInfo sampler_info{};
        sampler_info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        const bool linear = (filter_properties.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) != 0;
        sampler_info.magFilter = linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        sampler_info.minFilter = linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        sampler_info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        sampler_info.addressModeU = VK_SAMPLER_ADDRESS_MODE_REPEAT;
        sampler_info.addressModeV = VK_SAMPLER_ADDRESS_MODE_REPEAT;
        sampler_info.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
        sampler_info.maxAnisotropy = 1.0F;
        sampler_info.minLod = 0.0F;
        sampler_info.maxLod = 0.0F;
        check(vkCreateSampler(device, &sampler_info, nullptr, &sampler), "vkCreateSampler");

        if (textures.sky) {
            create_image(textures.sky->size, textures.sky->size, kTextureFormat,
                         VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                         VK_IMAGE_ASPECT_COLOR_BIT, sky_texture, true);
            sampler_info.addressModeU = sampler_info.addressModeV = sampler_info.addressModeW =
                VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            check(vkCreateSampler(device, &sampler_info, nullptr, &sky_sampler), "vkCreateSampler(sky)");
        }

        VkCommandPool upload_pool = VK_NULL_HANDLE;
        VkCommandBuffer command = VK_NULL_HANDLE;
        VkFence upload_fence = VK_NULL_HANDLE;
        try {
            VkCommandPoolCreateInfo pool_info{};
            pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
            pool_info.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
            pool_info.queueFamilyIndex = context.graphics_queue_family();
            check(vkCreateCommandPool(device, &pool_info, nullptr, &upload_pool), "vkCreateCommandPool(upload)");
            VkCommandBufferAllocateInfo allocate{};
            allocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
            allocate.commandPool = upload_pool;
            allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            allocate.commandBufferCount = 1;
            check(vkAllocateCommandBuffers(device, &allocate, &command), "vkAllocateCommandBuffers(upload)");
            VkCommandBufferBeginInfo begin{};
            begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
            begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            check(vkBeginCommandBuffer(command, &begin), "vkBeginCommandBuffer(upload)");
            VkBufferCopy vertex_copy{0, 0, stats.vertex_bytes};
            vkCmdCopyBuffer(command, staging.buffer, vertex_buffer.buffer, 1, &vertex_copy);
            VkBufferCopy index_copy{stats.vertex_bytes, 0, stats.index_bytes};
            vkCmdCopyBuffer(command, staging.buffer, index_buffer.buffer, 1, &index_copy);
            const std::array<VkBufferMemoryBarrier, 2> buffer_barriers{{
                {VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER, nullptr, VK_ACCESS_TRANSFER_WRITE_BIT,
                 VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
                 vertex_buffer.buffer, 0, VK_WHOLE_SIZE},
                {VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER, nullptr, VK_ACCESS_TRANSFER_WRITE_BIT,
                 VK_ACCESS_INDEX_READ_BIT, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
                 index_buffer.buffer, 0, VK_WHOLE_SIZE}}};
            vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_VERTEX_INPUT_BIT,
                                 0, 0, nullptr, static_cast<std::uint32_t>(buffer_barriers.size()),
                                 buffer_barriers.data(), 0, nullptr);

            const auto upload_texture = [&](const ImageResource& image, VkExtent3D extent,
                                            VkDeviceSize source_offset, std::uint32_t layers = 1) {
                VkImageMemoryBarrier to_transfer{};
                to_transfer.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
                to_transfer.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                to_transfer.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
                to_transfer.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                to_transfer.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                to_transfer.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                to_transfer.image = image.image;
                to_transfer.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, layers};
                vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                     0, 0, nullptr, 0, nullptr, 1, &to_transfer);
                VkBufferImageCopy region{};
                region.bufferOffset = source_offset;
                region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, layers};
                region.imageExtent = extent;
                vkCmdCopyBufferToImage(command, staging.buffer, image.image,
                                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
                VkImageMemoryBarrier to_shader{};
                to_shader.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
                to_shader.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                to_shader.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
                to_shader.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                to_shader.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                to_shader.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                to_shader.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                to_shader.image = image.image;
                to_shader.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, layers};
                vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                                     0, 0, nullptr, 0, nullptr, 1, &to_shader);
            };
            if (textures.sky)
                upload_texture(sky_texture, {textures.sky->size, textures.sky->size, 1}, sky_offset, 6);
            for (std::size_t i = 0; i < base.size(); ++i)
                upload_texture(base_textures[i], {base[i].width, base[i].height, 1}, base_offsets[i]);
            for (std::size_t i = 0; i < textures.secondary.size(); ++i)
                if (textures.secondary[i])
                    upload_texture(secondary_textures[i], {textures.secondary[i]->width, textures.secondary[i]->height, 1},
                                   secondary_offsets[i]);
            check(vkEndCommandBuffer(command), "vkEndCommandBuffer(upload)");
            VkFenceCreateInfo fence_info{};
            fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
            check(vkCreateFence(device, &fence_info, nullptr, &upload_fence), "vkCreateFence(upload)");
            VkSubmitInfo submit{};
            submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            submit.commandBufferCount = 1;
            submit.pCommandBuffers = &command;
            check(vkQueueSubmit(context.graphics_queue(), 1, &submit, upload_fence), "vkQueueSubmit(upload)");
            check(vkWaitForFences(device, 1, &upload_fence, VK_TRUE, UINT64_MAX), "vkWaitForFences(upload)");
        } catch (...) {
            if (upload_fence != VK_NULL_HANDLE) vkDestroyFence(device, upload_fence, nullptr);
            if (upload_pool != VK_NULL_HANDLE) vkDestroyCommandPool(device, upload_pool, nullptr);
            destroy_buffer(staging);
            throw;
        }
        if (upload_fence != VK_NULL_HANDLE) vkDestroyFence(device, upload_fence, nullptr);
        if (upload_pool != VK_NULL_HANDLE) vkDestroyCommandPool(device, upload_pool, nullptr);
        destroy_buffer(staging);
        create_descriptors(base.size() + textures.sky.has_value());
    }

    struct SwapSupport {
        VkSurfaceCapabilitiesKHR capabilities{};
        std::vector<VkSurfaceFormatKHR> formats;
        std::vector<VkPresentModeKHR> modes;
    };

    SwapSupport query_swapchain_support() const {
        SwapSupport support;
        check(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(context.physical_device(), context.surface(),
                                                        &support.capabilities),
              "vkGetPhysicalDeviceSurfaceCapabilitiesKHR");
        std::uint32_t count = 0;
        check(vkGetPhysicalDeviceSurfaceFormatsKHR(context.physical_device(), context.surface(), &count, nullptr),
              "vkGetPhysicalDeviceSurfaceFormatsKHR");
        support.formats.resize(count);
        if (count != 0)
            check(vkGetPhysicalDeviceSurfaceFormatsKHR(context.physical_device(), context.surface(), &count,
                                                       support.formats.data()), "vkGetPhysicalDeviceSurfaceFormatsKHR");
        count = 0;
        check(vkGetPhysicalDeviceSurfacePresentModesKHR(context.physical_device(), context.surface(), &count, nullptr),
              "vkGetPhysicalDeviceSurfacePresentModesKHR");
        support.modes.resize(count);
        if (count != 0)
            check(vkGetPhysicalDeviceSurfacePresentModesKHR(context.physical_device(), context.surface(), &count,
                                                            support.modes.data()), "vkGetPhysicalDeviceSurfacePresentModesKHR");
        if (support.formats.empty() || support.modes.empty())
            throw std::runtime_error("Vulkan surface has no formats or presentation modes");
        return support;
    }

    VkSurfaceFormatKHR choose_surface_format(const std::vector<VkSurfaceFormatKHR>& formats) const {
        if (formats.size() == 1 && formats.front().format == VK_FORMAT_UNDEFINED)
            return {VK_FORMAT_B8G8R8A8_SRGB, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
        constexpr std::array<VkFormat, 4> preferred{
            VK_FORMAT_B8G8R8A8_SRGB, VK_FORMAT_R8G8B8A8_SRGB,
            VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM};
        for (const auto format : preferred) {
            const auto found = std::find_if(formats.begin(), formats.end(), [format](const auto& item) {
                return item.format == format && item.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
            });
            if (found != formats.end()) return *found;
        }
        return formats.front();
    }

    VkPresentModeKHR choose_present_mode(const std::vector<VkPresentModeKHR>& modes) const {
        const char* env = std::getenv("LIBRESOURCE_VSYNC");
        const bool vsync = !env || std::strcmp(env, "0") != 0;
        if (vsync) return VK_PRESENT_MODE_FIFO_KHR;
        if (std::find(modes.begin(), modes.end(), VK_PRESENT_MODE_MAILBOX_KHR) != modes.end())
            return VK_PRESENT_MODE_MAILBOX_KHR;
        if (std::find(modes.begin(), modes.end(), VK_PRESENT_MODE_IMMEDIATE_KHR) != modes.end())
            return VK_PRESENT_MODE_IMMEDIATE_KHR;
        return VK_PRESENT_MODE_FIFO_KHR;
    }

    VkExtent2D choose_extent(const VkSurfaceCapabilitiesKHR& capabilities, std::uint32_t width,
                             std::uint32_t height) const {
        if (capabilities.currentExtent.width != std::numeric_limits<std::uint32_t>::max())
            return capabilities.currentExtent;
        return {std::clamp(width, capabilities.minImageExtent.width, capabilities.maxImageExtent.width),
                std::clamp(height, capabilities.minImageExtent.height, capabilities.maxImageExtent.height)};
    }

    void create_descriptors(std::size_t count) {
        if (count == 0 || count > std::numeric_limits<std::uint32_t>::max() / 2U)
            throw std::runtime_error("material descriptor count exceeds Vulkan limits");
        std::array<VkDescriptorSetLayoutBinding, 2> bindings{};
        for (std::uint32_t i = 0; i < bindings.size(); ++i) {
            bindings[i].binding = i;
            bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            bindings[i].descriptorCount = 1;
            bindings[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        }
        VkDescriptorSetLayoutCreateInfo layout_info{};
        layout_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        layout_info.bindingCount = static_cast<std::uint32_t>(bindings.size());
        layout_info.pBindings = bindings.data();
        check(vkCreateDescriptorSetLayout(device, &layout_info, nullptr, &descriptor_layout),
              "vkCreateDescriptorSetLayout");
        VkDescriptorPoolSize pool_size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                       static_cast<std::uint32_t>(count * 2)};
        VkDescriptorPoolCreateInfo pool_info{};
        pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        pool_info.maxSets = static_cast<std::uint32_t>(count);
        pool_info.poolSizeCount = 1;
        pool_info.pPoolSizes = &pool_size;
        check(vkCreateDescriptorPool(device, &pool_info, nullptr, &descriptor_pool), "vkCreateDescriptorPool");
        std::vector<VkDescriptorSetLayout> layouts(count, descriptor_layout);
        descriptor_sets.resize(count);
        VkDescriptorSetAllocateInfo allocate{};
        allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        allocate.descriptorPool = descriptor_pool;
        allocate.descriptorSetCount = static_cast<std::uint32_t>(count);
        allocate.pSetLayouts = layouts.data();
        check(vkAllocateDescriptorSets(device, &allocate, descriptor_sets.data()), "vkAllocateDescriptorSets");
        std::vector<VkDescriptorImageInfo> image_infos(count * 2);
        std::vector<VkWriteDescriptorSet> writes(count * 2);
        for (std::uint32_t i = 0; i < count; ++i) {
            // The final optional set is reserved for the sky pipeline, which only reads binding zero.
            const bool sky = i == base_textures.size();
            const auto image_sampler = sky ? sky_sampler : sampler;
            const auto primary = sky ? sky_texture.view : base_textures[i].view;
            const auto secondary = i < secondary_textures.size() &&
                secondary_textures[i].view != VK_NULL_HANDLE ? secondary_textures[i].view : primary;
            image_infos[i * 2] = {image_sampler, primary, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            image_infos[i * 2 + 1] = {image_sampler, secondary, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            for (std::uint32_t slot = 0; slot < 2; ++slot) {
                auto& write = writes[i * 2 + slot];
                write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                write.dstSet = descriptor_sets[i];
                write.dstBinding = slot;
                write.descriptorCount = 1;
                write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                write.pImageInfo = &image_infos[i * 2 + slot];
            }
        }
        vkUpdateDescriptorSets(device, static_cast<std::uint32_t>(writes.size()), writes.data(), 0, nullptr);

        VkPushConstantRange ranges[2]{};
        ranges[0].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        ranges[0].offset = 0;
        ranges[0].size = sizeof(MaterialPushConstants);
        ranges[1].stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
        ranges[1].offset = 16;
        ranges[1].size = sizeof(CameraMatrix) + 4 * sizeof(float);
        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(context.physical_device(), &properties);
        if (properties.limits.maxPushConstantsSize < ranges[1].offset + ranges[1].size)
            throw std::runtime_error("device maxPushConstantsSize is below the required 96 bytes");
        VkPipelineLayoutCreateInfo pipeline_layout_info{};
        pipeline_layout_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        pipeline_layout_info.setLayoutCount = 1;
        pipeline_layout_info.pSetLayouts = &descriptor_layout;
        pipeline_layout_info.pushConstantRangeCount = 2;
        pipeline_layout_info.pPushConstantRanges = ranges;
        check(vkCreatePipelineLayout(device, &pipeline_layout_info, nullptr, &pipeline_layout),
              "vkCreatePipelineLayout");
    }

    void create_render_pass() {
        std::array<VkAttachmentDescription, 2> attachments{};
        attachments[0].format = stats.surface_format;
        attachments[0].samples = VK_SAMPLE_COUNT_1_BIT;
        attachments[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachments[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        attachments[0].finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        attachments[1].format = depth_format;
        attachments[1].samples = VK_SAMPLE_COUNT_1_BIT;
        attachments[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        attachments[1].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachments[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachments[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachments[1].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        attachments[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        VkAttachmentReference color_ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkAttachmentReference depth_ref{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
        VkSubpassDescription subpass{};
        subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpass.colorAttachmentCount = 1;
        subpass.pColorAttachments = &color_ref;
        subpass.pDepthStencilAttachment = &depth_ref;
        const std::array<VkSubpassDependency, 2> dependencies{{
            {VK_SUBPASS_EXTERNAL, 0, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT,
             VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT,
             0, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, 0},
            {0, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
             VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0, 0}}};
        VkRenderPassCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
        info.attachmentCount = static_cast<std::uint32_t>(attachments.size());
        info.pAttachments = attachments.data();
        info.subpassCount = 1;
        info.pSubpasses = &subpass;
        info.dependencyCount = static_cast<std::uint32_t>(dependencies.size());
        info.pDependencies = dependencies.data();
        check(vkCreateRenderPass(device, &info, nullptr, &render_pass), "vkCreateRenderPass");
    }

    void create_pipelines() {
        const std::string shader_root = LIBRESOURCE_SHADER_DIR;
        const auto vertex_shader = make_shader(device, shader_root + "/realtime.vert.spv");
        VkShaderModule fragment_shader = VK_NULL_HANDLE;
        VkShaderModule water_vertex = VK_NULL_HANDLE;
        VkShaderModule water_fragment = VK_NULL_HANDLE;
        VkShaderModule sky_vertex = VK_NULL_HANDLE;
        VkShaderModule sky_fragment = VK_NULL_HANDLE;
        try {
            fragment_shader = make_shader(device, shader_root + "/realtime.frag.spv");
        } catch (...) {
            vkDestroyShaderModule(device, vertex_shader, nullptr);
            throw;
        }
        try {
            std::array<VkPipelineShaderStageCreateInfo, 2> stages{};
            stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
            stages[0].module = vertex_shader;
            stages[0].pName = "main";
            stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
            stages[1].module = fragment_shader;
            stages[1].pName = "main";
            const VkBool32 surface_is_srgb = is_srgb_format(stats.surface_format) ? VK_TRUE : VK_FALSE;
            const VkSpecializationMapEntry color_space_entry{0, 0, sizeof(surface_is_srgb)};
            VkSpecializationInfo color_space_info{};
            color_space_info.mapEntryCount = 1;
            color_space_info.pMapEntries = &color_space_entry;
            color_space_info.dataSize = sizeof(surface_is_srgb);
            color_space_info.pData = &surface_is_srgb;
            stages[1].pSpecializationInfo = &color_space_info;
            VkVertexInputBindingDescription binding{0, sizeof(bsp::MeshVertex), VK_VERTEX_INPUT_RATE_VERTEX};
            const std::array<VkVertexInputAttributeDescription, 4> attributes{{
                {0, 0, VK_FORMAT_R32G32B32_SFLOAT, static_cast<std::uint32_t>(offsetof(bsp::MeshVertex, position))},
                {1, 0, VK_FORMAT_R32G32_SFLOAT, static_cast<std::uint32_t>(offsetof(bsp::MeshVertex, uv))},
                {2, 0, VK_FORMAT_R32G32B32_SFLOAT, static_cast<std::uint32_t>(offsetof(bsp::MeshVertex, light))},
                {3, 0, VK_FORMAT_R32_SFLOAT, static_cast<std::uint32_t>(offsetof(bsp::MeshVertex, blend_alpha))}}};
            VkPipelineVertexInputStateCreateInfo vertex_input{};
            vertex_input.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
            vertex_input.vertexBindingDescriptionCount = 1;
            vertex_input.pVertexBindingDescriptions = &binding;
            vertex_input.vertexAttributeDescriptionCount = static_cast<std::uint32_t>(attributes.size());
            vertex_input.pVertexAttributeDescriptions = attributes.data();
            VkPipelineInputAssemblyStateCreateInfo assembly{};
            assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
            assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
            VkPipelineViewportStateCreateInfo viewport{};
            viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
            viewport.viewportCount = 1;
            viewport.scissorCount = 1;
            VkPipelineRasterizationStateCreateInfo raster{};
            raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
            raster.polygonMode = VK_POLYGON_MODE_FILL;
            raster.cullMode = VK_CULL_MODE_NONE;
            raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
            raster.lineWidth = 1.0F;
            VkPipelineMultisampleStateCreateInfo multisample{};
            multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
            multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
            VkPipelineDepthStencilStateCreateInfo depth_state{};
            depth_state.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
            depth_state.depthTestEnable = VK_TRUE;
            depth_state.depthWriteEnable = VK_TRUE;
            depth_state.depthCompareOp = VK_COMPARE_OP_LESS;
            VkPipelineColorBlendAttachmentState blend_attachment{};
            blend_attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                              VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
            VkPipelineColorBlendStateCreateInfo blend{};
            blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
            blend.attachmentCount = 1;
            blend.pAttachments = &blend_attachment;
            const std::array<VkDynamicState, 2> dynamic_states{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
            VkPipelineDynamicStateCreateInfo dynamic_info{};
            dynamic_info.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
            dynamic_info.dynamicStateCount = static_cast<std::uint32_t>(dynamic_states.size());
            dynamic_info.pDynamicStates = dynamic_states.data();
            VkGraphicsPipelineCreateInfo pipeline_info{};
            pipeline_info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
            pipeline_info.stageCount = static_cast<std::uint32_t>(stages.size());
            pipeline_info.pStages = stages.data();
            pipeline_info.pVertexInputState = &vertex_input;
            pipeline_info.pInputAssemblyState = &assembly;
            pipeline_info.pViewportState = &viewport;
            pipeline_info.pRasterizationState = &raster;
            pipeline_info.pMultisampleState = &multisample;
            pipeline_info.pDepthStencilState = &depth_state;
            pipeline_info.pColorBlendState = &blend;
            pipeline_info.pDynamicState = &dynamic_info;
            pipeline_info.layout = pipeline_layout;
            pipeline_info.renderPass = render_pass;
            pipeline_info.subpass = 0;
            check(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &pipeline_info, nullptr, &opaque_pipeline),
                  "vkCreateGraphicsPipelines(opaque)");
            depth_state.depthWriteEnable = VK_FALSE;
            blend_attachment.blendEnable = VK_TRUE;
            blend_attachment.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
            blend_attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            blend_attachment.colorBlendOp = VK_BLEND_OP_ADD;
            blend_attachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            blend_attachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            blend_attachment.alphaBlendOp = VK_BLEND_OP_ADD;
            check(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &pipeline_info, nullptr,
                                            &transparent_pipeline), "vkCreateGraphicsPipelines(transparent)");
            if (std::any_of(water.begin(), water.end(), [](auto side) { return side != model::WaterSide::none; })) {
                water_vertex = make_shader(device, shader_root + "/water.vert.spv");
                water_fragment = make_shader(device, shader_root + "/water.frag.spv");
                stages[0].module = water_vertex;
                stages[1].module = water_fragment;
                vertex_input.vertexAttributeDescriptionCount = 2;
                // Paired BSP surfaces have opposite winding and separate materials.
                raster.cullMode = VK_CULL_MODE_BACK_BIT;
                check(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &pipeline_info, nullptr,
                                                &water_pipeline), "vkCreateGraphicsPipelines(water)");
                raster.cullMode = VK_CULL_MODE_NONE;
            }
            if (sky_vertex_count) {
                sky_vertex = make_shader(device, shader_root + "/sky.vert.spv");
                sky_fragment = make_shader(device, shader_root + "/sky.frag.spv");
                stages[0].module = sky_vertex;
                stages[1].module = sky_fragment;
                binding.stride = sizeof(std::array<float, 3>);
                vertex_input.vertexAttributeDescriptionCount = 1;
                depth_state.depthWriteEnable = VK_TRUE;
                blend_attachment.blendEnable = VK_FALSE;
                check(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &pipeline_info, nullptr, &sky_pipeline),
                      "vkCreateGraphicsPipelines(sky)");
            }
        } catch (...) {
            vkDestroyShaderModule(device, water_fragment, nullptr);
            vkDestroyShaderModule(device, water_vertex, nullptr);
            vkDestroyShaderModule(device, sky_fragment, nullptr);
            vkDestroyShaderModule(device, sky_vertex, nullptr);
            vkDestroyShaderModule(device, fragment_shader, nullptr);
            vkDestroyShaderModule(device, vertex_shader, nullptr);
            throw;
        }
        vkDestroyShaderModule(device, water_fragment, nullptr);
        vkDestroyShaderModule(device, water_vertex, nullptr);
        vkDestroyShaderModule(device, sky_fragment, nullptr);
        vkDestroyShaderModule(device, sky_vertex, nullptr);
        vkDestroyShaderModule(device, fragment_shader, nullptr);
        vkDestroyShaderModule(device, vertex_shader, nullptr);
    }

    void create_frames() {
        for (auto& frame : frames) {
            VkCommandPoolCreateInfo pool{};
            pool.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
            pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
            pool.queueFamilyIndex = context.graphics_queue_family();
            check(vkCreateCommandPool(device, &pool, nullptr, &frame.command_pool), "vkCreateCommandPool(frame)");
            VkCommandBufferAllocateInfo allocate{};
            allocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
            allocate.commandPool = frame.command_pool;
            allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            allocate.commandBufferCount = 1;
            check(vkAllocateCommandBuffers(device, &allocate, &frame.command_buffer), "vkAllocateCommandBuffers(frame)");
            VkSemaphoreCreateInfo semaphore{};
            semaphore.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
            check(vkCreateSemaphore(device, &semaphore, nullptr, &frame.image_available),
                  "vkCreateSemaphore(image available)");
            VkFenceCreateInfo fence{};
            fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
            fence.flags = VK_FENCE_CREATE_SIGNALED_BIT;
            check(vkCreateFence(device, &fence, nullptr, &frame.fence), "vkCreateFence(frame)");
        }
    }

    void destroy_swapchain() noexcept {
        for (const auto framebuffer : framebuffers)
            if (framebuffer != VK_NULL_HANDLE) vkDestroyFramebuffer(device, framebuffer, nullptr);
        framebuffers.clear();
        for (auto& image : depth_images) destroy_image(image);
        depth_images.clear();
        for (const auto view : swapchain_views)
            if (view != VK_NULL_HANDLE) vkDestroyImageView(device, view, nullptr);
        swapchain_views.clear();
        for (const auto semaphore : render_finished)
            if (semaphore != VK_NULL_HANDLE) vkDestroySemaphore(device, semaphore, nullptr);
        render_finished.clear();
        images_in_flight.clear();
        swapchain_images.clear();
        if (swapchain != VK_NULL_HANDLE) vkDestroySwapchainKHR(device, swapchain, nullptr);
        swapchain = VK_NULL_HANDLE;
    }

    void destroy_pipelines_and_pass() noexcept {
        if (opaque_pipeline != VK_NULL_HANDLE) vkDestroyPipeline(device, opaque_pipeline, nullptr);
        if (transparent_pipeline != VK_NULL_HANDLE) vkDestroyPipeline(device, transparent_pipeline, nullptr);
        if (sky_pipeline != VK_NULL_HANDLE) vkDestroyPipeline(device, sky_pipeline, nullptr);
        sky_pipeline = VK_NULL_HANDLE;
        if (water_pipeline != VK_NULL_HANDLE) vkDestroyPipeline(device, water_pipeline, nullptr);
        water_pipeline = VK_NULL_HANDLE;
        opaque_pipeline = VK_NULL_HANDLE;
        transparent_pipeline = VK_NULL_HANDLE;
        if (render_pass != VK_NULL_HANDLE) vkDestroyRenderPass(device, render_pass, nullptr);
        render_pass = VK_NULL_HANDLE;
    }

    bool recreate_swapchain(std::uint32_t width, std::uint32_t height, const char* reason, bool force) {
        if (width == 0 || height == 0) return false;
        const auto support = query_swapchain_support();
        const auto surface_format = choose_surface_format(support.formats);
        const auto mode = choose_present_mode(support.modes);
        const auto extent = choose_extent(support.capabilities, width, height);
        if (extent.width == 0 || extent.height == 0) return false;
        const VkExtent2D old_extent = stats.extent;
        const bool same_extent = old_extent.width == extent.width && old_extent.height == extent.height;
        const bool same_format = stats.surface_format == surface_format.format;
        const bool same_mode = stats.present_mode == mode;
        if (!force && swapchain != VK_NULL_HANDLE && same_extent && same_format && same_mode) {
            last_requested_width = width;
            last_requested_height = height;
            if (window_debug && (old_extent.width != width || old_extent.height != height))
                std::cerr << "[Window] swapchain recreate skipped: " << reason << " requested " << width << 'x'
                          << height << " resolves to unchanged surface extent " << extent.width << 'x'
                          << extent.height << '\n';
            return true;
        }
        check(vkDeviceWaitIdle(device), "vkDeviceWaitIdle(swapchain recreation)");
        if (context.present_queue() != context.graphics_queue())
            check(vkQueueWaitIdle(context.present_queue()), "vkQueueWaitIdle(present recreation)");
        const bool format_changed = render_pass != VK_NULL_HANDLE && stats.surface_format != surface_format.format;
        destroy_swapchain();
        if (format_changed) destroy_pipelines_and_pass();
        stats.surface_format = surface_format.format;
        stats.present_mode = mode;
        stats.extent = extent;

        std::uint32_t image_count = support.capabilities.minImageCount + 1;
        if (support.capabilities.maxImageCount != 0)
            image_count = std::min(image_count, support.capabilities.maxImageCount);
        image_count = std::max(image_count, support.capabilities.minImageCount);
        const std::array<std::uint32_t, 2> queue_families{
            context.graphics_queue_family(), context.present_queue_family()};
        VkSwapchainCreateInfoKHR info{};
        info.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
        info.surface = context.surface();
        info.minImageCount = image_count;
        info.imageFormat = surface_format.format;
        info.imageColorSpace = surface_format.colorSpace;
        info.imageExtent = extent;
        info.imageArrayLayers = 1;
        info.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        if (queue_families[0] != queue_families[1]) {
            info.imageSharingMode = VK_SHARING_MODE_CONCURRENT;
            info.queueFamilyIndexCount = static_cast<std::uint32_t>(queue_families.size());
            info.pQueueFamilyIndices = queue_families.data();
        } else {
            info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
        }
        info.preTransform = support.capabilities.currentTransform;
        info.compositeAlpha = choose_composite_alpha(support.capabilities.supportedCompositeAlpha);
        info.presentMode = mode;
        info.clipped = VK_TRUE;
        check(vkCreateSwapchainKHR(device, &info, nullptr, &swapchain), "vkCreateSwapchainKHR");
        std::uint32_t actual_count = 0;
        check(vkGetSwapchainImagesKHR(device, swapchain, &actual_count, nullptr), "vkGetSwapchainImagesKHR");
        swapchain_images.resize(actual_count);
        check(vkGetSwapchainImagesKHR(device, swapchain, &actual_count, swapchain_images.data()), "vkGetSwapchainImagesKHR");
        swapchain_images.resize(actual_count);
        VkPhysicalDeviceProperties device_properties{};
        vkGetPhysicalDeviceProperties(context.physical_device(), &device_properties);
        const auto secondary_count = static_cast<std::uint64_t>(std::count_if(
            secondary_textures.begin(), secondary_textures.end(),
            [](const ImageResource& image) { return image.image != VK_NULL_HANDLE; }));
        const auto outstanding_allocations = 2ULL + base_textures.size() + secondary_count + actual_count;
        if (outstanding_allocations > device_properties.limits.maxMemoryAllocationCount)
            throw std::runtime_error("scene and swapchain exceed VkPhysicalDeviceLimits::maxMemoryAllocationCount");

        swapchain_views.resize(actual_count);
        depth_images.resize(actual_count);
        framebuffers.resize(actual_count);
        render_finished.resize(actual_count);
        images_in_flight.assign(actual_count, VK_NULL_HANDLE);
        for (std::size_t i = 0; i < actual_count; ++i) {
            VkImageViewCreateInfo view{};
            view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
            view.image = swapchain_images[i];
            view.viewType = VK_IMAGE_VIEW_TYPE_2D;
            view.format = stats.surface_format;
            view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            check(vkCreateImageView(device, &view, nullptr, &swapchain_views[i]), "vkCreateImageView(swapchain)");
            create_image(extent.width, extent.height, depth_format, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                         VK_IMAGE_ASPECT_DEPTH_BIT, depth_images[i]);
            VkSemaphoreCreateInfo semaphore{};
            semaphore.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
            check(vkCreateSemaphore(device, &semaphore, nullptr, &render_finished[i]),
                  "vkCreateSemaphore(render finished)");
        }
        if (render_pass == VK_NULL_HANDLE) {
            create_render_pass();
            create_pipelines();
        }
        for (std::size_t i = 0; i < actual_count; ++i) {
            const std::array<VkImageView, 2> attachments{swapchain_views[i], depth_images[i].view};
            VkFramebufferCreateInfo framebuffer{};
            framebuffer.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
            framebuffer.renderPass = render_pass;
            framebuffer.attachmentCount = static_cast<std::uint32_t>(attachments.size());
            framebuffer.pAttachments = attachments.data();
            framebuffer.width = extent.width;
            framebuffer.height = extent.height;
            framebuffer.layers = 1;
            check(vkCreateFramebuffer(device, &framebuffer, nullptr, &framebuffers[i]), "vkCreateFramebuffer");
        }
        stats.swapchain_images = actual_count;
        last_requested_width = width;
        last_requested_height = height;
        if (!has_created_swapchain) {
            std::cout << "[Renderer] Surface format: " << static_cast<int>(stats.surface_format)
                      << " (" << (is_srgb_format(stats.surface_format) ? "sRGB" : "non-sRGB") << ")\n"
                      << "[Renderer] Depth format: " << static_cast<int>(depth_format) << "\n"
                      << "[Renderer] Swapchain extent: " << extent.width << 'x' << extent.height << "\n"
                      << "[Renderer] Present mode: " << present_mode_name(mode) << "\n"
                      << "[Renderer] Swapchain images: " << actual_count << "\n"
                      << "[Renderer] Frames in flight: " << kFramesInFlight << '\n';
            has_created_swapchain = true;
        } else {
            std::cout << "[Renderer] Swapchain recreated (" << reason << "): "
                      << old_extent.width << 'x' << old_extent.height << " -> "
                      << extent.width << 'x' << extent.height
                      << ", present mode " << present_mode_name(mode) << '\n';
        }
        return true;
    }

    void record_draw(VkCommandBuffer command, std::uint32_t image_index, const OrbitCamera& camera) {
        VkCommandBufferBeginInfo begin{};
        begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        check(vkBeginCommandBuffer(command, &begin), "vkBeginCommandBuffer(frame)");
        std::array<VkClearValue, 2> clear{};
        clear[0].color = {{0.047F, 0.063F, 0.094F, 1.0F}};
        clear[1].depthStencil = {1.0F, 0};
        VkRenderPassBeginInfo render_begin{};
        render_begin.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        render_begin.renderPass = render_pass;
        render_begin.framebuffer = framebuffers[image_index];
        render_begin.renderArea = {{0, 0}, stats.extent};
        render_begin.clearValueCount = static_cast<std::uint32_t>(clear.size());
        render_begin.pClearValues = clear.data();
        vkCmdBeginRenderPass(command, &render_begin, VK_SUBPASS_CONTENTS_INLINE);
        VkViewport viewport{0.0F, 0.0F, static_cast<float>(stats.extent.width),
                            static_cast<float>(stats.extent.height), 0.0F, 1.0F};
        VkRect2D scissor{{0, 0}, stats.extent};
        vkCmdSetViewport(command, 0, 1, &viewport);
        vkCmdSetScissor(command, 0, 1, &scissor);
        const VkDeviceSize vertex_offset = 0;
        vkCmdBindVertexBuffers(command, 0, 1, &vertex_buffer.buffer, &vertex_offset);
        vkCmdBindIndexBuffer(command, index_buffer.buffer, 0, VK_INDEX_TYPE_UINT32);
        const auto matrix = make_camera_matrix(camera, prepared.bounds_min, prepared.bounds_max,
                                               stats.extent.width, stats.extent.height);
        vkCmdPushConstants(command, pipeline_layout, VK_SHADER_STAGE_VERTEX_BIT, 16,
                           sizeof(matrix), matrix.data());
        const auto push_material = [&](std::uint32_t material, bool is_transparent) {
            const float alpha_enabled = material < alpha_test.size() && alpha_test[material] != 0 ? 1.0F : 0.0F;
            const float alpha_ref = material < alpha_reference.size() ? alpha_reference[material] : 0.0F;
            const MaterialPushConstants settings{alpha_enabled, alpha_ref,
                is_transparent ? 1.0F : 0.0F};
            vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout,
                                    0, 1, &descriptor_sets[material], 0, nullptr);
            vkCmdPushConstants(command, pipeline_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                               sizeof(settings), &settings);
        };
        vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, opaque_pipeline);
        for (const auto& batch : prepared.opaque_batches) {
            push_material(batch.material_index, false);
            vkCmdDrawIndexed(command, batch.index_count, 1, batch.first_index, 0, 0);
        }

        // Orbit is an orthographic map overview outside the playable space.
        // Drawing the sky shell there would hide the entire map.
        if (camera.first_person && sky_vertex_count) {
            vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, sky_pipeline);
            vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout,
                                    0, 1, &descriptor_sets.back(), 0, nullptr);
            vkCmdPushConstants(command, pipeline_layout, VK_SHADER_STAGE_VERTEX_BIT, 80,
                               3 * sizeof(float), camera.position.data());
            vkCmdBindVertexBuffers(command, 0, 1, &vertex_buffer.buffer, &sky_vertex_offset);
            vkCmdDraw(command, sky_vertex_count, 1, 0, 0);
            vkCmdBindVertexBuffers(command, 0, 1, &vertex_buffer.buffer, &vertex_offset);
        }

        const double yaw = static_cast<double>(camera.yaw_degrees) * 3.14159265358979323846 / 180.0;
        const double elevation = static_cast<double>(camera.elevation_degrees) * 3.14159265358979323846 / 180.0;
        const std::array<double, 3> forward{std::cos(elevation) * std::cos(yaw),
            std::cos(elevation) * std::sin(yaw), std::sin(elevation)};
        const auto depth_key = [&](const TransparentDraw& draw) {
            double value = 0.0;
            for (std::size_t axis = 0; axis < 3; ++axis) {
                const double origin = camera.first_person ? camera.position[axis] : 0.0;
                value += (static_cast<double>(draw.centroid[axis]) - origin) * forward[axis];
            }
            return value;
        };
        std::stable_sort(transparent_order.begin(), transparent_order.end(), [&](std::size_t lhs, std::size_t rhs) {
            const double left = depth_key(prepared.transparent_faces[lhs]);
            const double right = depth_key(prepared.transparent_faces[rhs]);
            return camera.first_person ? left > right : left < right;
        });
        if (!transparent_order.empty()) {
            float phase = 0;
            if (water_pipeline) {
                const auto elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start_time);
                phase = static_cast<float>(std::fmod(elapsed.count(), 64.0) / 64.0);
                std::array<float, 4> eye{};
                for (std::size_t axis = 0; axis < 3; ++axis)
                    eye[axis] = camera.first_person ? camera.position[axis] : static_cast<float>(forward[axis]);
                eye[3] = camera.first_person ? 1.0F : 0.0F;
                vkCmdPushConstants(command, pipeline_layout, VK_SHADER_STAGE_VERTEX_BIT, 80, sizeof(eye), eye.data());
            }
            VkPipeline active = VK_NULL_HANDLE;
            for (const auto index : transparent_order) {
                const auto& draw = prepared.transparent_faces[index];
                const auto slot = draw.material_index;
                const auto side = water.empty() ? model::WaterSide::none : water[slot];
                const auto next = side == model::WaterSide::none ? transparent_pipeline : water_pipeline;
                if (next != active) {
                    vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, next);
                    active = next;
                }
                if (side == model::WaterSide::none) {
                    push_material(slot, true);
                } else {
                    const bool normal = slot < secondary_textures.size() && secondary_textures[slot].view;
                    const std::array<float, 3> settings{phase, normal ? 1.0F : 0.0F,
                                                        side == model::WaterSide::above ? 1.0F : 0.0F};
                    vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout,
                                            0, 1, &descriptor_sets[slot], 0, nullptr);
                    vkCmdPushConstants(command, pipeline_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                                       sizeof(settings), settings.data());
                }
                vkCmdDrawIndexed(command, draw.index_count, 1, draw.first_index, 0, 0);
            }
        }
        vkCmdEndRenderPass(command);
        check(vkEndCommandBuffer(command), "vkEndCommandBuffer(frame)");
    }

    bool draw(const OrbitCamera& camera, std::uint32_t width, std::uint32_t height) {
        if (width == 0 || height == 0) return false;
        if (!initialized) return false;
        if (width != last_requested_width || height != last_requested_height)
            recreate_swapchain(width, height, "drawable-size-changed", false);
        if (stats.extent.width == 0 || stats.extent.height == 0 || framebuffers.empty()) return false;

        Frame& frame = frames[current_frame];
        check(vkWaitForFences(device, 1, &frame.fence, VK_TRUE, UINT64_MAX), "vkWaitForFences(frame)");
        std::uint32_t image_index = 0;
        const VkResult acquire = vkAcquireNextImageKHR(device, swapchain, UINT64_MAX,
                                                       frame.image_available, VK_NULL_HANDLE, &image_index);
        if (acquire == VK_ERROR_OUT_OF_DATE_KHR) {
            if (window_debug) std::cerr << "[Window] acquire returned OUT_OF_DATE\n";
            recreate_swapchain(width, height, "acquire-out-of-date", true);
            return false;
        }
        if (acquire == VK_SUBOPTIMAL_KHR && window_debug)
            std::cerr << "[Window] acquire returned SUBOPTIMAL\n";
        if (acquire != VK_SUCCESS && acquire != VK_SUBOPTIMAL_KHR) check(acquire, "vkAcquireNextImageKHR");
        if (image_index >= framebuffers.size()) throw std::runtime_error("acquired swapchain image index is invalid");
        if (images_in_flight[image_index] != VK_NULL_HANDLE)
            check(vkWaitForFences(device, 1, &images_in_flight[image_index], VK_TRUE, UINT64_MAX),
                  "vkWaitForFences(swapchain image)");

        check(vkResetCommandPool(device, frame.command_pool, 0), "vkResetCommandPool(frame)");
        record_draw(frame.command_buffer, image_index, camera);
        images_in_flight[image_index] = frame.fence;
        check(vkResetFences(device, 1, &frame.fence), "vkResetFences(frame)");
        const VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        VkSubmitInfo submit{};
        submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submit.waitSemaphoreCount = 1;
        submit.pWaitSemaphores = &frame.image_available;
        submit.pWaitDstStageMask = &wait_stage;
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &frame.command_buffer;
        submit.signalSemaphoreCount = 1;
        submit.pSignalSemaphores = &render_finished[image_index];
        check(vkQueueSubmit(context.graphics_queue(), 1, &submit, frame.fence), "vkQueueSubmit(frame)");

        VkPresentInfoKHR present{};
        present.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
        present.waitSemaphoreCount = 1;
        present.pWaitSemaphores = &render_finished[image_index];
        present.swapchainCount = 1;
        present.pSwapchains = &swapchain;
        present.pImageIndices = &image_index;
        const VkResult result = vkQueuePresentKHR(context.present_queue(), &present);
        current_frame = (current_frame + 1) % kFramesInFlight;
        if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_SUBOPTIMAL_KHR || acquire == VK_SUBOPTIMAL_KHR) {
            const char* reason = result == VK_ERROR_OUT_OF_DATE_KHR ? "present-out-of-date" :
                (result == VK_SUBOPTIMAL_KHR ? "present-suboptimal" : "acquire-suboptimal");
            if (window_debug) std::cerr << "[Window] swapchain recreation required: " << reason << '\n';
            recreate_swapchain(width, height, reason, true);
            return result != VK_ERROR_OUT_OF_DATE_KHR;
        }
        check(result, "vkQueuePresentKHR");
        return true;
    }

    void cleanup() noexcept {
        if (device == VK_NULL_HANDLE) return;
        if (initialized) (void)vkDeviceWaitIdle(device);
        destroy_swapchain();
        for (auto& frame : frames) {
            if (frame.fence != VK_NULL_HANDLE) vkDestroyFence(device, frame.fence, nullptr);
            if (frame.image_available != VK_NULL_HANDLE) vkDestroySemaphore(device, frame.image_available, nullptr);
            if (frame.command_pool != VK_NULL_HANDLE) vkDestroyCommandPool(device, frame.command_pool, nullptr);
            frame = {};
        }
        destroy_pipelines_and_pass();
        if (pipeline_layout != VK_NULL_HANDLE) vkDestroyPipelineLayout(device, pipeline_layout, nullptr);
        pipeline_layout = VK_NULL_HANDLE;
        if (descriptor_pool != VK_NULL_HANDLE) vkDestroyDescriptorPool(device, descriptor_pool, nullptr);
        descriptor_pool = VK_NULL_HANDLE;
        descriptor_sets.clear();
        if (descriptor_layout != VK_NULL_HANDLE) vkDestroyDescriptorSetLayout(device, descriptor_layout, nullptr);
        descriptor_layout = VK_NULL_HANDLE;
        if (sampler != VK_NULL_HANDLE) vkDestroySampler(device, sampler, nullptr);
        sampler = VK_NULL_HANDLE;
        if (sky_sampler != VK_NULL_HANDLE) vkDestroySampler(device, sky_sampler, nullptr);
        sky_sampler = VK_NULL_HANDLE;
        destroy_image(sky_texture);
        for (auto& image : secondary_textures) destroy_image(image);
        secondary_textures.clear();
        for (auto& image : base_textures) destroy_image(image);
        base_textures.clear();
        destroy_buffer(index_buffer);
        destroy_buffer(vertex_buffer);
        initialized = false;
    }
};

RealtimeRenderer::RealtimeRenderer(const VulkanContext& context, const bsp::TriangleMesh& mesh,
                                   const model::SceneMaterialTextures& textures,
                                   std::uint32_t pixel_width, std::uint32_t pixel_height)
    : impl_(std::make_unique<Impl>(context)) {
    const auto upload_start = std::chrono::steady_clock::now();
    impl_->initialize(mesh, textures, pixel_width, pixel_height);
    stats_ = impl_->stats;
    const auto elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - upload_start).count();
    std::cout << "[Timing] GPU scene upload and renderer initialization: " << elapsed << " ms\n";
    std::cout << "[Scene] Vertices: " << mesh.vertices.size() << '\n'
              << "[Scene] Indices: " << impl_->prepared.source_drawable_index_count << '\n'
              << "[Scene] Triangles: " << impl_->prepared.source_drawable_index_count / 3 << '\n'
              << "[Scene] Sky triangles (first person): " << impl_->sky_vertex_count / 3 << '\n'
              << "[Scene] Opaque batches: " << stats_.opaque_batch_count << '\n'
              << "[Scene] Transparent faces: " << stats_.transparent_face_count << '\n'
              << "[Scene] Materials: " << stats_.material_count << '\n'
              << "[Scene] GPU textures: " << stats_.texture_count << '\n'
              << "[Scene] Vertex buffer size MiB: " << static_cast<double>(stats_.vertex_bytes) / (1024.0 * 1024.0) << '\n'
              << "[Scene] Index buffer size MiB: " << static_cast<double>(stats_.index_bytes) / (1024.0 * 1024.0) << '\n'
              << "[Scene] Uploaded texture payload MiB: " << static_cast<double>(stats_.texture_bytes) / (1024.0 * 1024.0) << '\n';
}

RealtimeRenderer::~RealtimeRenderer() = default;

bool RealtimeRenderer::draw(const OrbitCamera& camera, std::uint32_t pixel_width, std::uint32_t pixel_height) {
    const bool rendered = impl_->draw(camera, pixel_width, pixel_height);
    stats_ = impl_->stats;
    return rendered;
}

} // namespace libresource::render
