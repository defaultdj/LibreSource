#include "libresource/render/offscreen_renderer.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace libresource::render {
namespace {
void check(VkResult result, const char* operation) {
    if (result == VK_SUCCESS) return;
    throw std::runtime_error(std::string(operation) + " failed with VkResult " + std::to_string(static_cast<int>(result)));
}

struct Buffer {
    VkBuffer handle{VK_NULL_HANDLE};
    VkDeviceMemory memory{VK_NULL_HANDLE};
};
struct Image {
    VkImage handle{VK_NULL_HANDLE};
    VkDeviceMemory memory{VK_NULL_HANDLE};
    VkImageView view{VK_NULL_HANDLE};
};
struct DrawRange {
    std::uint32_t first_index{};
    std::uint32_t index_count{};
    std::uint32_t material_index{};
    std::uint32_t source_first_index{};
};

struct SharedGeometry {
    explicit SharedGeometry(VkDevice d) : device(d) {}
    ~SharedGeometry() {
        if (index_buffer.handle) vkDestroyBuffer(device, index_buffer.handle, nullptr);
        if (index_buffer.memory) vkFreeMemory(device, index_buffer.memory, nullptr);
        if (vertex_buffer.handle) vkDestroyBuffer(device, vertex_buffer.handle, nullptr);
        if (vertex_buffer.memory) vkFreeMemory(device, vertex_buffer.memory, nullptr);
    }
    VkDevice device;
    Buffer vertex_buffer, index_buffer;
    bool initialized{};
    std::vector<DrawRange> opaque_batches;
    std::vector<DrawRange> translucent_faces;
};

struct Resources {
    explicit Resources(VkDevice d) : device(d) {}
    ~Resources() {
        if (framebuffer) vkDestroyFramebuffer(device, framebuffer, nullptr);
        if (pipeline) vkDestroyPipeline(device, pipeline, nullptr);
        if (translucent_pipeline) vkDestroyPipeline(device, translucent_pipeline, nullptr);
        if (pipeline_layout) vkDestroyPipelineLayout(device, pipeline_layout, nullptr);
        if (descriptor_pool) vkDestroyDescriptorPool(device, descriptor_pool, nullptr);
        if (descriptor_layout) vkDestroyDescriptorSetLayout(device, descriptor_layout, nullptr);
        if (sampler) vkDestroySampler(device, sampler, nullptr);
        if (render_pass) vkDestroyRenderPass(device, render_pass, nullptr);
        if (color.view) vkDestroyImageView(device, color.view, nullptr);
        if (depth.view) vkDestroyImageView(device, depth.view, nullptr);
        for (auto& texture : textures) if (texture.view) vkDestroyImageView(device, texture.view, nullptr);
        for (auto& texture : secondary_textures) if (texture.view) vkDestroyImageView(device, texture.view, nullptr);
        if (color.handle) vkDestroyImage(device, color.handle, nullptr);
        if (depth.handle) vkDestroyImage(device, depth.handle, nullptr);
        for (auto& texture : textures) if (texture.handle) vkDestroyImage(device, texture.handle, nullptr);
        for (auto& texture : secondary_textures) if (texture.handle) vkDestroyImage(device, texture.handle, nullptr);
        if (color.memory) vkFreeMemory(device, color.memory, nullptr);
        if (depth.memory) vkFreeMemory(device, depth.memory, nullptr);
        for (auto& texture : textures) if (texture.memory) vkFreeMemory(device, texture.memory, nullptr);
        for (auto& texture : secondary_textures) if (texture.memory) vkFreeMemory(device, texture.memory, nullptr);
        for (auto& staging : texture_staging) destroy_buffer(staging);
        for (auto& staging : secondary_texture_staging) destroy_buffer(staging);
        destroy_buffer(readback_buffer);
        if (command_pool) vkDestroyCommandPool(device, command_pool, nullptr);
    }
    void destroy_buffer(Buffer& buffer) {
        if (buffer.handle) vkDestroyBuffer(device, buffer.handle, nullptr);
        if (buffer.memory) vkFreeMemory(device, buffer.memory, nullptr);
        buffer.handle = VK_NULL_HANDLE;
        buffer.memory = VK_NULL_HANDLE;
    }
    VkDevice device;
    VkRenderPass render_pass{VK_NULL_HANDLE};
    VkPipelineLayout pipeline_layout{VK_NULL_HANDLE};
    VkPipeline pipeline{VK_NULL_HANDLE};
    VkPipeline translucent_pipeline{VK_NULL_HANDLE};
    VkFramebuffer framebuffer{VK_NULL_HANDLE};
    VkCommandPool command_pool{VK_NULL_HANDLE};
    VkCommandBuffer command_buffer{VK_NULL_HANDLE};
    VkDescriptorSetLayout descriptor_layout{VK_NULL_HANDLE};
    VkDescriptorPool descriptor_pool{VK_NULL_HANDLE};
    VkSampler sampler{VK_NULL_HANDLE};
    Buffer readback_buffer;
    std::shared_ptr<SharedGeometry> geometry;
    std::vector<Buffer> texture_staging;
    std::vector<Buffer> secondary_texture_staging;
    std::vector<Image> textures;
    std::vector<Image> secondary_textures;
    std::vector<VkDescriptorSet> descriptor_sets;
    Image color, depth;
};

std::uint32_t memory_type(VkPhysicalDevice physical, std::uint32_t filter, VkMemoryPropertyFlags flags) {
    VkPhysicalDeviceMemoryProperties properties{};
    vkGetPhysicalDeviceMemoryProperties(physical, &properties);
    for (std::uint32_t i = 0; i < properties.memoryTypeCount; ++i) {
        if ((filter & (1U << i)) != 0 && (properties.memoryTypes[i].propertyFlags & flags) == flags) return i;
    }
    throw std::runtime_error("Vulkan device has no compatible memory type");
}

void create_buffer(VkDevice device, VkPhysicalDevice physical, VkDeviceSize size,
                   VkBufferUsageFlags usage, VkMemoryPropertyFlags memory_flags, Buffer& output) {
    VkBufferCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    info.size = size;
    info.usage = usage;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    check(vkCreateBuffer(device, &info, nullptr, &output.handle), "vkCreateBuffer");
    VkMemoryRequirements requirements{};
    vkGetBufferMemoryRequirements(device, output.handle, &requirements);
    VkMemoryAllocateInfo allocation{};
    allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocation.allocationSize = requirements.size;
    allocation.memoryTypeIndex = memory_type(physical, requirements.memoryTypeBits, memory_flags);
    check(vkAllocateMemory(device, &allocation, nullptr, &output.memory), "vkAllocateMemory(buffer)");
    check(vkBindBufferMemory(device, output.handle, output.memory, 0), "vkBindBufferMemory");
}

void create_image(VkDevice device, VkPhysicalDevice physical, std::uint32_t width, std::uint32_t height,
                  VkFormat format, VkImageUsageFlags usage, VkImageAspectFlags aspect, Image& output) {
    VkImageCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = format;
    info.extent = {width, height, 1};
    info.mipLevels = 1;
    info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = usage;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    check(vkCreateImage(device, &info, nullptr, &output.handle), "vkCreateImage");
    VkMemoryRequirements requirements{};
    vkGetImageMemoryRequirements(device, output.handle, &requirements);
    VkMemoryAllocateInfo allocation{};
    allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocation.allocationSize = requirements.size;
    allocation.memoryTypeIndex = memory_type(physical, requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    check(vkAllocateMemory(device, &allocation, nullptr, &output.memory), "vkAllocateMemory(image)");
    check(vkBindImageMemory(device, output.handle, output.memory, 0), "vkBindImageMemory");
    VkImageViewCreateInfo view{};
    view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    view.image = output.handle;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = format;
    view.subresourceRange.aspectMask = aspect;
    view.subresourceRange.baseMipLevel = 0;
    view.subresourceRange.levelCount = 1;
    view.subresourceRange.baseArrayLayer = 0;
    view.subresourceRange.layerCount = 1;
    check(vkCreateImageView(device, &view, nullptr, &output.view), "vkCreateImageView");
}

std::vector<std::uint32_t> read_spirv(const std::string& path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) throw std::runtime_error("cannot open compiled shader: " + path);
    const auto end = input.tellg();
    if (end <= 0 || end % 4 != 0) throw std::runtime_error("invalid SPIR-V file size: " + path);
    std::vector<std::uint32_t> words(static_cast<std::size_t>(end) / 4);
    input.seekg(0);
    if (!input.read(reinterpret_cast<char*>(words.data()), end)) throw std::runtime_error("cannot read SPIR-V file: " + path);
    return words;
}

VkShaderModule shader_module(VkDevice device, const std::string& path) {
    const auto code = read_spirv(path);
    VkShaderModuleCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    info.codeSize = code.size() * sizeof(std::uint32_t);
    info.pCode = code.data();
    VkShaderModule module = VK_NULL_HANDLE;
    check(vkCreateShaderModule(device, &info, nullptr, &module), "vkCreateShaderModule");
    return module;
}

struct WorldBounds {
    std::array<double, 3> min;
    std::array<double, 3> max;
};
struct GpuVertex { std::array<float, 3> position; std::array<float, 2> uv; std::array<float, 3> light; float blend_alpha; };
struct CameraPushConstants {
    float sin_yaw;
    float cos_yaw;
    float sin_elevation;
    float cos_elevation;
    float center_x;
    float center_y;
    float pixels_per_unit;
    float width;
    float height;
    float max_depth;
    float depth_span;
};
struct MaterialPushConstants { float alpha_test_enabled; float alpha_test_reference; float translucent_enabled; };
static_assert(sizeof(CameraPushConstants) == 11 * sizeof(float));
static_assert(sizeof(MaterialPushConstants) == 3 * sizeof(float));
} // namespace

struct OffscreenRenderer::InteractiveCache {
    struct Key {
        const bsp::TriangleMesh* mesh{};
        const texture::RgbaTexture* textures{};
        std::size_t texture_count{};
        const std::optional<texture::RgbaTexture>* secondary_textures{};
        std::size_t secondary_count{};
        const std::uint8_t* alpha_test{};
        std::size_t alpha_test_count{};
        const float* alpha_test_reference{};
        std::size_t alpha_test_reference_count{};
        const std::uint8_t* translucent{};
        std::size_t translucent_count{};
        std::size_t vertex_count{};
        std::size_t index_count{};
        std::size_t face_count{};
        std::size_t material_count{};
        bool apply_vertex_lighting{};
        std::uint32_t width{};
        std::uint32_t height{};
        bool operator==(const Key&) const = default;
    };
    struct Slot {
        Key key;
        std::uint64_t last_used{};
        bool initialized{};
        std::unique_ptr<Resources> resources;
    };
    std::array<Slot, 2> slots;
    Key shared_geometry_key;
    std::shared_ptr<SharedGeometry> shared_geometry;
    const bsp::TriangleMesh* bounds_mesh{};
    std::size_t bounds_vertex_count{};
    const bsp::TriangleMesh* validated_mesh{};
    std::size_t validated_vertex_count{};
    std::size_t validated_index_count{};
    WorldBounds world_bounds{};
    bool bounds_valid{};
    std::uint64_t clock{};
};

OffscreenRenderer::OffscreenRenderer(const VulkanContext& context) : context_(context) {}

OffscreenRenderer::~OffscreenRenderer() {
    interactive_cache_.reset();
    if (pipeline_cache_ != VK_NULL_HANDLE)
        vkDestroyPipelineCache(context_.device(), pipeline_cache_, nullptr);
}

RgbaImage OffscreenRenderer::render(const bsp::TriangleMesh& mesh, std::span<const texture::RgbaTexture> textures,
                                    std::uint32_t width, std::uint32_t height,
                                    bool apply_vertex_lighting, float view_yaw_degrees) const {
    return render(mesh, textures, {}, {}, {}, {}, width, height, apply_vertex_lighting, view_yaw_degrees);
}

RgbaImage OffscreenRenderer::render(
    const bsp::TriangleMesh& mesh, std::span<const texture::RgbaTexture> textures,
    std::span<const std::optional<texture::RgbaTexture>> secondary_textures,
    std::span<const std::uint8_t> alpha_test, std::span<const float> alpha_test_reference,
    std::span<const std::uint8_t> translucent, std::uint32_t width, std::uint32_t height,
    bool apply_vertex_lighting, float view_yaw_degrees) const {
    return render(mesh, textures, secondary_textures, alpha_test, alpha_test_reference, translucent,
                  width, height, apply_vertex_lighting, OrbitCamera{view_yaw_degrees, 35.26439F, 1.0F});
}

RgbaImage OffscreenRenderer::render(
    const bsp::TriangleMesh& mesh, std::span<const texture::RgbaTexture> textures,
    std::span<const std::optional<texture::RgbaTexture>> secondary_textures,
    std::span<const std::uint8_t> alpha_test, std::span<const float> alpha_test_reference,
    std::span<const std::uint8_t> translucent, std::uint32_t width, std::uint32_t height,
    bool apply_vertex_lighting, const OrbitCamera& camera) const {
    return render_impl(mesh, textures, secondary_textures, alpha_test, alpha_test_reference,
                       translucent, width, height, apply_vertex_lighting, camera, false);
}

RgbaImage OffscreenRenderer::render_interactive(
    const bsp::TriangleMesh& mesh, std::span<const texture::RgbaTexture> textures,
    std::span<const std::optional<texture::RgbaTexture>> secondary_textures,
    std::span<const std::uint8_t> alpha_test, std::span<const float> alpha_test_reference,
    std::span<const std::uint8_t> translucent, std::uint32_t width, std::uint32_t height,
    bool apply_vertex_lighting, const OrbitCamera& camera) const {
    return render_impl(mesh, textures, secondary_textures, alpha_test, alpha_test_reference,
                       translucent, width, height, apply_vertex_lighting, camera, true);
}

RgbaImage OffscreenRenderer::render_impl(
    const bsp::TriangleMesh& mesh, std::span<const texture::RgbaTexture> textures,
    std::span<const std::optional<texture::RgbaTexture>> secondary_textures,
    std::span<const std::uint8_t> alpha_test, std::span<const float> alpha_test_reference,
    std::span<const std::uint8_t> translucent, std::uint32_t width, std::uint32_t height,
    bool apply_vertex_lighting, const OrbitCamera& camera, bool reuse_resources) const {
    std::unique_lock<std::mutex> interactive_lock(interactive_cache_mutex_, std::defer_lock);
    if (reuse_resources) interactive_lock.lock();
    if (width == 0 || height == 0 || width > 4096 || height > 4096)
        throw std::runtime_error("render dimensions must be between 1 and 4096 pixels");
    if (!std::isfinite(camera.yaw_degrees)) throw std::runtime_error("camera yaw must be finite");
    if (!std::isfinite(camera.elevation_degrees) || camera.elevation_degrees < 1.0F || camera.elevation_degrees > 89.0F)
        throw std::runtime_error("camera elevation must be between 1 and 89 degrees");
    if (!std::isfinite(camera.zoom) || camera.zoom < 0.05F || camera.zoom > 32.0F)
        throw std::runtime_error("camera zoom must be between 0.05 and 32");
    if (mesh.indices.size() > std::numeric_limits<std::uint32_t>::max())
        throw std::runtime_error("mesh has too many indices for Vulkan drawIndexed");
    const auto pixel_count = static_cast<std::uint64_t>(width) * height;
    if (pixel_count > std::numeric_limits<std::size_t>::max() / 4)
        throw std::runtime_error("render target size overflows host address space");
    RgbaImage image{width, height, std::vector<std::uint8_t>(static_cast<std::size_t>(pixel_count) * 4)};
    constexpr std::array<std::uint8_t, 4> background{12, 16, 24, 255};
    for (std::size_t i = 0; i < image.pixels.size(); i += 4)
        std::copy(background.begin(), background.end(), image.pixels.begin() + static_cast<std::ptrdiff_t>(i));
    if (mesh.indices.empty() || mesh.vertices.empty()) return image;
    if (reuse_resources && !interactive_cache_) interactive_cache_ = std::make_unique<InteractiveCache>();
    const bool indices_validated = reuse_resources && interactive_cache_->validated_mesh == &mesh &&
        interactive_cache_->validated_vertex_count == mesh.vertices.size() &&
        interactive_cache_->validated_index_count == mesh.indices.size();
    if (!indices_validated) {
        for (const auto index : mesh.indices)
            if (index >= mesh.vertices.size()) throw std::runtime_error("mesh contains an out-of-range vertex index");
        if (reuse_resources) {
            interactive_cache_->validated_mesh = &mesh;
            interactive_cache_->validated_vertex_count = mesh.vertices.size();
            interactive_cache_->validated_index_count = mesh.indices.size();
        }
    }
    std::vector<texture::RgbaTexture> fallback_textures;
    if (textures.empty()) fallback_textures.push_back({1, 1, 0, {255, 255, 255, 255}});
    const auto active_textures = textures.empty() ? std::span<const texture::RgbaTexture>(fallback_textures) : textures;
    if (!mesh.materials.empty() && active_textures.size() != mesh.materials.size())
        throw std::runtime_error("one decoded texture is required for each BSP material slot");
    if (!secondary_textures.empty() && secondary_textures.size() != active_textures.size())
        throw std::runtime_error("secondary material textures must match the base-texture slot count");
    if (!alpha_test.empty() && alpha_test.size() != active_textures.size())
        throw std::runtime_error("alpha-test settings must match the base-texture slot count");
    if (!alpha_test_reference.empty() && alpha_test_reference.size() != active_textures.size())
        throw std::runtime_error("alpha-test references must match the base-texture slot count");
    if (!translucent.empty() && translucent.size() != active_textures.size())
        throw std::runtime_error("translucency settings must match the base-texture slot count");
    for (const float reference : alpha_test_reference)
        if (!std::isfinite(reference) || reference < 0.0F || reference > 1.0F)
            throw std::runtime_error("alpha-test reference must be a finite value between 0 and 1");
    for (const auto& texture_image : active_textures) {
        if (texture_image.width == 0 || texture_image.height == 0 || texture_image.width > 16384 || texture_image.height > 16384 ||
            static_cast<std::uint64_t>(texture_image.width) * texture_image.height * 4 != texture_image.pixels.size())
            throw std::runtime_error("invalid decoded texture image");
    }
    for (const auto& secondary : secondary_textures) {
        if (!secondary) continue;
        const auto& image = *secondary;
        if (image.width == 0 || image.height == 0 || image.width > 16384 || image.height > 16384 ||
            static_cast<std::uint64_t>(image.width) * image.height * 4 != image.pixels.size())
            throw std::runtime_error("invalid secondary decoded texture image");
    }

    // Cache world bounds once for interactive scenes; project only the eight box
    // corners on camera changes instead of walking every vertex to refit the view.
    WorldBounds world_bounds;
    const bool have_cached_bounds = reuse_resources && interactive_cache_ && interactive_cache_->bounds_valid &&
        interactive_cache_->bounds_mesh == &mesh &&
        interactive_cache_->bounds_vertex_count == mesh.vertices.size();
    if (have_cached_bounds) {
        world_bounds = interactive_cache_->world_bounds;
    } else {
        world_bounds.min.fill(std::numeric_limits<double>::infinity());
        world_bounds.max.fill(-std::numeric_limits<double>::infinity());
        for (const auto& vertex : mesh.vertices) {
            for (std::size_t axis = 0; axis < 3; ++axis) {
                const double coordinate = vertex.position[axis];
                if (!std::isfinite(coordinate)) throw std::runtime_error("mesh has non-finite coordinates");
                world_bounds.min[axis] = std::min(world_bounds.min[axis], coordinate);
                world_bounds.max[axis] = std::max(world_bounds.max[axis], coordinate);
            }
        }
        if (reuse_resources) {
            if (!interactive_cache_) interactive_cache_ = std::make_unique<InteractiveCache>();
            interactive_cache_->bounds_mesh = &mesh;
            interactive_cache_->bounds_vertex_count = mesh.vertices.size();
            interactive_cache_->world_bounds = world_bounds;
            interactive_cache_->bounds_valid = true;
        }
    }

    double min_x = std::numeric_limits<double>::infinity(), max_x = -min_x;
    double min_y = min_x, max_y = -min_x, min_depth = min_x, max_depth = -min_x;
    constexpr double pi = 3.14159265358979323846;
    const double elevation = static_cast<double>(camera.elevation_degrees) * pi / 180.0;
    const double sin_elevation = std::sin(elevation);
    const double cos_elevation = std::cos(elevation);
    const double yaw = static_cast<double>(camera.yaw_degrees) * pi / 180.0;
    const double sin_yaw = std::sin(yaw);
    const double cos_yaw = std::cos(yaw);
    for (unsigned corner = 0; corner < 8; ++corner) {
        const double x = (corner & 0b001U) ? world_bounds.max[0] : world_bounds.min[0];
        const double y = (corner & 0b010U) ? world_bounds.max[1] : world_bounds.min[1];
        const double z = (corner & 0b100U) ? world_bounds.max[2] : world_bounds.min[2];
        const double horizontal_depth = cos_yaw * x + sin_yaw * y;
        const double px = sin_yaw * x - cos_yaw * y;
        const double py = sin_elevation * horizontal_depth - cos_elevation * z;
        const double depth = cos_elevation * horizontal_depth + sin_elevation * z;
        min_x = std::min(min_x, px); max_x = std::max(max_x, px);
        min_y = std::min(min_y, py); max_y = std::max(max_y, py);
        min_depth = std::min(min_depth, depth); max_depth = std::max(max_depth, depth);
    }
    const double world_width = std::max(max_x - min_x, 1.0);
    const double world_height = std::max(max_y - min_y, 1.0);
    const double pixels_per_unit = std::min(static_cast<double>(width) * 0.8 / world_width,
                                            static_cast<double>(height) * 0.8 / world_height) * camera.zoom;
    const double center_x = (min_x + max_x) * 0.5;
    const double center_y = (min_y + max_y) * 0.5;
    const double depth_span = std::max(max_depth - min_depth, 1.0);
    const CameraPushConstants camera_push{
        static_cast<float>(sin_yaw), static_cast<float>(cos_yaw),
        static_cast<float>(sin_elevation), static_cast<float>(cos_elevation),
        static_cast<float>(center_x), static_cast<float>(center_y), static_cast<float>(pixels_per_unit),
        static_cast<float>(width), static_cast<float>(height), static_cast<float>(max_depth),
        static_cast<float>(depth_span)};

    const auto device = context_.device();
    const auto physical = context_.physical_device();
    VkFormatProperties color_properties{};
    vkGetPhysicalDeviceFormatProperties(physical, VK_FORMAT_R8G8B8A8_UNORM, &color_properties);
    if ((color_properties.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) == 0)
        throw std::runtime_error("Vulkan device cannot render to R8G8B8A8_UNORM");
    if ((color_properties.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) == 0)
        throw std::runtime_error("Vulkan device cannot sample R8G8B8A8_UNORM textures");
    const bool linear_filter = (color_properties.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) != 0;
    VkFormat depth_format = VK_FORMAT_D32_SFLOAT;
    VkFormatProperties depth_properties{};
    vkGetPhysicalDeviceFormatProperties(physical, depth_format, &depth_properties);
    if ((depth_properties.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) == 0)
        throw std::runtime_error("Vulkan device lacks D32_SFLOAT depth attachment support");

    InteractiveCache::Slot* active_slot = nullptr;
    Resources local_resources(device);
    Resources* resources_ptr = &local_resources;
    bool create_resources = true;
    if (reuse_resources) {
        if (!interactive_cache_) interactive_cache_ = std::make_unique<InteractiveCache>();
        InteractiveCache::Key key{
            &mesh, textures.data(), textures.size(), secondary_textures.data(), secondary_textures.size(),
            alpha_test.data(), alpha_test.size(), alpha_test_reference.data(), alpha_test_reference.size(),
            translucent.data(), translucent.size(), mesh.vertices.size(), mesh.indices.size(), mesh.faces.size(),
            mesh.materials.size(), apply_vertex_lighting, width, height};
        auto slot = std::find_if(interactive_cache_->slots.begin(), interactive_cache_->slots.end(),
                                 [](const auto& candidate) { return !candidate.resources; });
        if (slot == interactive_cache_->slots.end()) {
            slot = std::min_element(interactive_cache_->slots.begin(), interactive_cache_->slots.end(),
                                    [](const auto& lhs, const auto& rhs) {
                                        return lhs.last_used < rhs.last_used;
                                    });
        }
        const auto matching = std::find_if(interactive_cache_->slots.begin(), interactive_cache_->slots.end(),
                                           [&](const auto& candidate) {
                                               return candidate.resources && candidate.key == key;
                                           });
        active_slot = matching == interactive_cache_->slots.end() ? &*slot : &*matching;
        if (!active_slot->resources || !active_slot->initialized || !(active_slot->key == key)) {
            active_slot->resources = std::make_unique<Resources>(device);
            active_slot->initialized = false;
            active_slot->key = key;
            create_resources = true;
        } else {
            create_resources = false;
        }
        active_slot->last_used = ++interactive_cache_->clock;
        resources_ptr = active_slot->resources.get();
    }
    auto& resources = *resources_ptr;
    bool create_geometry = create_resources;
    if (create_resources) {
        if (reuse_resources) {
            auto geometry_key = active_slot->key;
            geometry_key.width = 0;
            geometry_key.height = 0;
            if (interactive_cache_->shared_geometry && interactive_cache_->shared_geometry->initialized &&
                interactive_cache_->shared_geometry_key == geometry_key) {
                resources.geometry = interactive_cache_->shared_geometry;
                create_geometry = false;
            } else {
                resources.geometry = std::make_shared<SharedGeometry>(device);
                interactive_cache_->shared_geometry_key = geometry_key;
                interactive_cache_->shared_geometry = resources.geometry;
            }
        } else {
            resources.geometry = std::make_shared<SharedGeometry>(device);
        }
    }
    if (!resources.geometry) throw std::runtime_error("renderer scene geometry cache is unavailable");
    auto& geometry = *resources.geometry;
    std::vector<std::uint32_t> render_indices;
    if (create_geometry) {
        std::vector<std::vector<std::uint32_t>> opaque_indices(active_textures.size());
        std::vector<DrawRange> pending_translucent;
        for (const auto& face : mesh.faces) {
            if (face.index_count == 0) continue;
            const auto end = static_cast<std::uint64_t>(face.first_index) + face.index_count;
            if (end > mesh.indices.size()) throw std::runtime_error("face draw range exceeds mesh index buffer");
            const auto material_index = face.material_index < active_textures.size() ? face.material_index : 0U;
            const bool is_translucent = !translucent.empty() && translucent[material_index] != 0 &&
                (alpha_test.empty() || alpha_test[material_index] == 0);
            if (is_translucent) {
                pending_translucent.push_back({0, face.index_count, material_index, face.first_index});
            } else {
                auto& material_indices = opaque_indices[material_index];
                material_indices.insert(material_indices.end(),
                    mesh.indices.begin() + face.first_index, mesh.indices.begin() + static_cast<std::ptrdiff_t>(end));
            }
        }

        geometry.opaque_batches.clear();
        geometry.translucent_faces.clear();
        std::uint64_t output_index_count = 0;
        for (std::size_t material_index = 0; material_index < opaque_indices.size(); ++material_index) {
            auto& indices = opaque_indices[material_index];
            if (indices.empty()) continue;
            if (output_index_count + indices.size() > std::numeric_limits<std::uint32_t>::max())
                throw std::runtime_error("batched BSP mesh exceeds 32-bit index range");
            const auto first_index = static_cast<std::uint32_t>(output_index_count);
            const auto index_count = static_cast<std::uint32_t>(indices.size());
            render_indices.insert(render_indices.end(), indices.begin(), indices.end());
            geometry.opaque_batches.push_back({first_index, index_count, static_cast<std::uint32_t>(material_index), 0});
            output_index_count += indices.size();
        }
        for (auto face : pending_translucent) {
            if (output_index_count + face.index_count > std::numeric_limits<std::uint32_t>::max())
                throw std::runtime_error("batched BSP mesh exceeds 32-bit index range");
            face.first_index = static_cast<std::uint32_t>(output_index_count);
            render_indices.insert(render_indices.end(),
                mesh.indices.begin() + face.source_first_index,
                mesh.indices.begin() + static_cast<std::ptrdiff_t>(face.source_first_index + face.index_count));
            geometry.translucent_faces.push_back(face);
            output_index_count += face.index_count;
        }
        if (render_indices.empty()) render_indices = mesh.indices;
    }
    const VkDeviceSize image_bytes = pixel_count * 4;
    constexpr auto host_memory = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    void* mapped = nullptr;
    if (create_resources)
        create_buffer(device, physical, image_bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, host_memory, resources.readback_buffer);
    if (create_geometry) {
        const VkDeviceSize vertex_bytes = mesh.vertices.size() * sizeof(GpuVertex);
        const VkDeviceSize index_bytes = render_indices.empty()
            ? sizeof(std::uint32_t) : render_indices.size() * sizeof(std::uint32_t);
        create_buffer(device, physical, vertex_bytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, host_memory, geometry.vertex_buffer);
        create_buffer(device, physical, index_bytes, VK_BUFFER_USAGE_INDEX_BUFFER_BIT, host_memory, geometry.index_buffer);
        check(vkMapMemory(device, geometry.vertex_buffer.memory, 0, vertex_bytes, 0, &mapped), "vkMapMemory(vertices)");
        auto* gpu_vertices = static_cast<GpuVertex*>(mapped);
        for (std::size_t i = 0; i < mesh.vertices.size(); ++i) {
            const auto& vertex = mesh.vertices[i];
            const auto light = apply_vertex_lighting ? vertex.light : std::array<float, 3>{1.0F, 1.0F, 1.0F};
            gpu_vertices[i] = {vertex.position, vertex.uv, light, std::clamp(vertex.blend_alpha, 0.0F, 1.0F)};
        }
        vkUnmapMemory(device, geometry.vertex_buffer.memory);
        check(vkMapMemory(device, geometry.index_buffer.memory, 0, index_bytes, 0, &mapped), "vkMapMemory(indices)");
        if (!render_indices.empty()) {
            std::memcpy(mapped, render_indices.data(), render_indices.size() * sizeof(std::uint32_t));
        } else {
            *static_cast<std::uint32_t*>(mapped) = 0;
        }
        vkUnmapMemory(device, geometry.index_buffer.memory);
        geometry.initialized = true;
    }

    if (create_resources) {
        resources.textures.resize(active_textures.size());
        resources.texture_staging.resize(active_textures.size());
        for (std::size_t i = 0; i < active_textures.size(); ++i) {
            const auto& source = active_textures[i];
            const VkDeviceSize texture_bytes = static_cast<VkDeviceSize>(source.pixels.size());
            create_buffer(device, physical, texture_bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, host_memory,
                          resources.texture_staging[i]);
            check(vkMapMemory(device, resources.texture_staging[i].memory, 0, texture_bytes, 0, &mapped),
                  "vkMapMemory(texture staging)");
            std::memcpy(mapped, source.pixels.data(), source.pixels.size());
            vkUnmapMemory(device, resources.texture_staging[i].memory);
            create_image(device, physical, source.width, source.height, VK_FORMAT_R8G8B8A8_UNORM,
                         VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT,
                         resources.textures[i]);
        }
        if (!secondary_textures.empty()) {
            resources.secondary_textures.resize(active_textures.size());
            resources.secondary_texture_staging.resize(active_textures.size());
            for (std::size_t i = 0; i < secondary_textures.size(); ++i) {
                if (!secondary_textures[i]) continue;
                const auto& source = *secondary_textures[i];
                const VkDeviceSize texture_bytes = static_cast<VkDeviceSize>(source.pixels.size());
                create_buffer(device, physical, texture_bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, host_memory,
                              resources.secondary_texture_staging[i]);
                check(vkMapMemory(device, resources.secondary_texture_staging[i].memory, 0, texture_bytes, 0, &mapped),
                      "vkMapMemory(secondary texture staging)");
                std::memcpy(mapped, source.pixels.data(), source.pixels.size());
                vkUnmapMemory(device, resources.secondary_texture_staging[i].memory);
                create_image(device, physical, source.width, source.height, VK_FORMAT_R8G8B8A8_UNORM,
                             VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT,
                             resources.secondary_textures[i]);
            }
        }
    }

    if (create_resources) {
        VkSamplerCreateInfo sampler_info{};
        sampler_info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        sampler_info.magFilter = linear_filter ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        sampler_info.minFilter = linear_filter ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        sampler_info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        sampler_info.addressModeU = VK_SAMPLER_ADDRESS_MODE_REPEAT;
        sampler_info.addressModeV = VK_SAMPLER_ADDRESS_MODE_REPEAT;
        sampler_info.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
        sampler_info.maxAnisotropy = 1.0F;
        sampler_info.minLod = 0.0F;
        sampler_info.maxLod = 0.0F;
        sampler_info.borderColor = VK_BORDER_COLOR_INT_OPAQUE_BLACK;
        check(vkCreateSampler(device, &sampler_info, nullptr, &resources.sampler), "vkCreateSampler");

        create_image(device, physical, width, height, VK_FORMAT_R8G8B8A8_UNORM,
                     VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                     VK_IMAGE_ASPECT_COLOR_BIT, resources.color);
        create_image(device, physical, width, height, depth_format, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                     VK_IMAGE_ASPECT_DEPTH_BIT, resources.depth);

        const std::array<VkAttachmentDescription, 2> attachments{{
            {0, VK_FORMAT_R8G8B8A8_UNORM, VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE,
             VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL},
            {0, depth_format, VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_DONT_CARE,
             VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL}
        }};
        VkAttachmentReference color_ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkAttachmentReference depth_ref{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
        VkSubpassDescription subpass{};
        subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpass.colorAttachmentCount = 1;
        subpass.pColorAttachments = &color_ref;
        subpass.pDepthStencilAttachment = &depth_ref;
        const std::array<VkSubpassDependency, 2> dependencies{{
            {VK_SUBPASS_EXTERNAL, 0, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
             VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT,
             0, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, 0},
            {0, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
             VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, 0}
        }};
        VkRenderPassCreateInfo render_pass_info{};
        render_pass_info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
        render_pass_info.attachmentCount = static_cast<std::uint32_t>(attachments.size());
        render_pass_info.pAttachments = attachments.data();
        render_pass_info.subpassCount = 1;
        render_pass_info.pSubpasses = &subpass;
        render_pass_info.dependencyCount = static_cast<std::uint32_t>(dependencies.size());
        render_pass_info.pDependencies = dependencies.data();
        check(vkCreateRenderPass(device, &render_pass_info, nullptr, &resources.render_pass), "vkCreateRenderPass");

        const std::string shader_root = LIBRESOURCE_SHADER_DIR;
        const auto vertex_shader = shader_module(device, shader_root + "/map.vert.spv");
        VkShaderModule fragment_shader = VK_NULL_HANDLE;
        try { fragment_shader = shader_module(device, shader_root + "/map.frag.spv"); }
        catch (...) { vkDestroyShaderModule(device, vertex_shader, nullptr); throw; }
        VkPipelineShaderStageCreateInfo vertex_stage{};
        vertex_stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        vertex_stage.stage = VK_SHADER_STAGE_VERTEX_BIT;
        vertex_stage.module = vertex_shader;
        vertex_stage.pName = "main";
        VkPipelineShaderStageCreateInfo fragment_stage{};
        fragment_stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        fragment_stage.stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        fragment_stage.module = fragment_shader;
        fragment_stage.pName = "main";
        const std::array stages{vertex_stage, fragment_stage};

        VkVertexInputBindingDescription binding{};
        binding.binding = 0;
        binding.stride = sizeof(GpuVertex);
        binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
        const std::array<VkVertexInputAttributeDescription, 4> attributes{{
            {0, 0, VK_FORMAT_R32G32B32_SFLOAT, static_cast<std::uint32_t>(offsetof(GpuVertex, position))},
            {1, 0, VK_FORMAT_R32G32_SFLOAT, static_cast<std::uint32_t>(offsetof(GpuVertex, uv))},
            {2, 0, VK_FORMAT_R32G32B32_SFLOAT, static_cast<std::uint32_t>(offsetof(GpuVertex, light))},
            {3, 0, VK_FORMAT_R32_SFLOAT, static_cast<std::uint32_t>(offsetof(GpuVertex, blend_alpha))}
        }};
        VkPipelineVertexInputStateCreateInfo vertex_input{};
        vertex_input.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
        vertex_input.vertexBindingDescriptionCount = 1;
        vertex_input.pVertexBindingDescriptions = &binding;
        vertex_input.vertexAttributeDescriptionCount = static_cast<std::uint32_t>(attributes.size());
        vertex_input.pVertexAttributeDescriptions = attributes.data();
        VkPipelineInputAssemblyStateCreateInfo assembly{};
        assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
        assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkViewport viewport{0.0F, 0.0F, static_cast<float>(width), static_cast<float>(height), 0.0F, 1.0F};
        VkRect2D scissor{{0, 0}, {width, height}};
        VkPipelineViewportStateCreateInfo viewport_state{};
        viewport_state.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
        viewport_state.viewportCount = 1;
        viewport_state.pViewports = &viewport;
        viewport_state.scissorCount = 1;
        viewport_state.pScissors = &scissor;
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
        depth_state.minDepthBounds = 0.0F;
        depth_state.maxDepthBounds = 1.0F;
        VkPipelineColorBlendAttachmentState blend_attachment{};
        blend_attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        VkPipelineColorBlendStateCreateInfo blend{};
        blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
        blend.attachmentCount = 1;
        blend.pAttachments = &blend_attachment;
        std::array<VkDescriptorSetLayoutBinding, 2> texture_bindings{};
        for (std::uint32_t binding_index = 0; binding_index < texture_bindings.size(); ++binding_index) {
            texture_bindings[binding_index].binding = binding_index;
            texture_bindings[binding_index].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            texture_bindings[binding_index].descriptorCount = 1;
            texture_bindings[binding_index].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        }
        VkDescriptorSetLayoutCreateInfo descriptor_layout_info{};
        descriptor_layout_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        descriptor_layout_info.bindingCount = static_cast<std::uint32_t>(texture_bindings.size());
        descriptor_layout_info.pBindings = texture_bindings.data();
        check(vkCreateDescriptorSetLayout(device, &descriptor_layout_info, nullptr, &resources.descriptor_layout),
              "vkCreateDescriptorSetLayout");
        if (active_textures.size() > std::numeric_limits<std::uint32_t>::max() / 2)
            throw std::runtime_error("too many material textures for Vulkan descriptor pool");
        const auto descriptor_count = static_cast<std::uint32_t>(active_textures.size());
        VkDescriptorPoolSize pool_size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, descriptor_count * 2};
        VkDescriptorPoolCreateInfo descriptor_pool_info{};
        descriptor_pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        descriptor_pool_info.maxSets = descriptor_count;
        descriptor_pool_info.poolSizeCount = 1;
        descriptor_pool_info.pPoolSizes = &pool_size;
        check(vkCreateDescriptorPool(device, &descriptor_pool_info, nullptr, &resources.descriptor_pool), "vkCreateDescriptorPool");
        std::vector<VkDescriptorSetLayout> layouts(descriptor_count, resources.descriptor_layout);
        resources.descriptor_sets.resize(descriptor_count);
        VkDescriptorSetAllocateInfo set_alloc{};
        set_alloc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        set_alloc.descriptorPool = resources.descriptor_pool;
        set_alloc.descriptorSetCount = descriptor_count;
        set_alloc.pSetLayouts = layouts.data();
        check(vkAllocateDescriptorSets(device, &set_alloc, resources.descriptor_sets.data()), "vkAllocateDescriptorSets");
        std::vector<VkDescriptorImageInfo> image_infos(static_cast<std::size_t>(descriptor_count) * 2);
        std::vector<VkWriteDescriptorSet> descriptor_writes(static_cast<std::size_t>(descriptor_count) * 2);
        for (std::uint32_t i = 0; i < descriptor_count; ++i) {
            const auto base_view = resources.textures[i].view;
            const auto secondary_view = resources.secondary_textures.empty() ||
                resources.secondary_textures[i].view == VK_NULL_HANDLE
                    ? base_view : resources.secondary_textures[i].view;
            image_infos[i * 2] = {resources.sampler, base_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            image_infos[i * 2 + 1] = {resources.sampler, secondary_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            for (std::uint32_t slot = 0; slot < 2; ++slot) {
                auto& write = descriptor_writes[i * 2 + slot];
                write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                write.dstSet = resources.descriptor_sets[i];
                write.dstBinding = slot;
                write.descriptorCount = 1;
                write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                write.pImageInfo = &image_infos[i * 2 + slot];
            }
        }
        vkUpdateDescriptorSets(device, static_cast<std::uint32_t>(descriptor_writes.size()),
                              descriptor_writes.data(), 0, nullptr);

        const std::array<VkPushConstantRange, 2> push_ranges{{
            {VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(CameraPushConstants)},
            {VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(MaterialPushConstants)}}};
        VkPipelineLayoutCreateInfo layout_info{};
        layout_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        layout_info.setLayoutCount = 1;
        layout_info.pSetLayouts = &resources.descriptor_layout;
        layout_info.pushConstantRangeCount = static_cast<std::uint32_t>(push_ranges.size());
        layout_info.pPushConstantRanges = push_ranges.data();
        check(vkCreatePipelineLayout(device, &layout_info, nullptr, &resources.pipeline_layout), "vkCreatePipelineLayout");
        VkGraphicsPipelineCreateInfo pipeline_info{};
        pipeline_info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
        pipeline_info.stageCount = static_cast<std::uint32_t>(stages.size());
        pipeline_info.pStages = stages.data();
        pipeline_info.pVertexInputState = &vertex_input;
        pipeline_info.pInputAssemblyState = &assembly;
        pipeline_info.pViewportState = &viewport_state;
        pipeline_info.pRasterizationState = &raster;
        pipeline_info.pMultisampleState = &multisample;
        pipeline_info.pDepthStencilState = &depth_state;
        pipeline_info.pColorBlendState = &blend;
        pipeline_info.layout = resources.pipeline_layout;
        pipeline_info.renderPass = resources.render_pass;
        pipeline_info.subpass = 0;
        VkResult pipeline_result = VK_SUCCESS;
        VkResult translucent_pipeline_result = VK_SUCCESS;
        {
            // Keep driver pipeline compilation data across preview frames. Vulkan requires
            // external synchronization when the same cache is used by multiple calls.
            std::lock_guard cache_lock(pipeline_cache_mutex_);
            if (pipeline_cache_ == VK_NULL_HANDLE) {
                VkPipelineCacheCreateInfo cache_info{};
                cache_info.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
                check(vkCreatePipelineCache(device, &cache_info, nullptr, &pipeline_cache_),
                      "vkCreatePipelineCache");
            }
            pipeline_result = vkCreateGraphicsPipelines(
                device, pipeline_cache_, 1, &pipeline_info, nullptr, &resources.pipeline);
            depth_state.depthWriteEnable = VK_FALSE;
            blend_attachment.blendEnable = VK_TRUE;
            blend_attachment.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
            blend_attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            blend_attachment.colorBlendOp = VK_BLEND_OP_ADD;
            blend_attachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            blend_attachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            blend_attachment.alphaBlendOp = VK_BLEND_OP_ADD;
            translucent_pipeline_result = vkCreateGraphicsPipelines(
                device, pipeline_cache_, 1, &pipeline_info, nullptr, &resources.translucent_pipeline);
        }
        vkDestroyShaderModule(device, vertex_shader, nullptr);
        vkDestroyShaderModule(device, fragment_shader, nullptr);
        check(pipeline_result, "vkCreateGraphicsPipelines(opaque)");
        check(translucent_pipeline_result, "vkCreateGraphicsPipelines(translucent)");

        const std::array<VkImageView, 2> views{resources.color.view, resources.depth.view};
        VkFramebufferCreateInfo framebuffer_info{};
        framebuffer_info.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        framebuffer_info.renderPass = resources.render_pass;
        framebuffer_info.attachmentCount = static_cast<std::uint32_t>(views.size());
        framebuffer_info.pAttachments = views.data();
        framebuffer_info.width = width;
        framebuffer_info.height = height;
        framebuffer_info.layers = 1;
        check(vkCreateFramebuffer(device, &framebuffer_info, nullptr, &resources.framebuffer), "vkCreateFramebuffer");

        VkCommandPoolCreateInfo pool_info{};
        pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        pool_info.queueFamilyIndex = context_.graphics_queue_family();
        check(vkCreateCommandPool(device, &pool_info, nullptr, &resources.command_pool), "vkCreateCommandPool");
        VkCommandBufferAllocateInfo command_alloc{};
        command_alloc.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        command_alloc.commandPool = resources.command_pool;
        command_alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        command_alloc.commandBufferCount = 1;
        check(vkAllocateCommandBuffers(device, &command_alloc, &resources.command_buffer), "vkAllocateCommandBuffers");
    }
    if (!create_resources)
        check(vkResetCommandPool(device, resources.command_pool, 0), "vkResetCommandPool");
    VkCommandBuffer command = resources.command_buffer;
    VkCommandBufferBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    check(vkBeginCommandBuffer(command, &begin), "vkBeginCommandBuffer");
    if (create_resources) {
        for (std::size_t i = 0; i < resources.textures.size(); ++i) {
            const auto& source = active_textures[i];
            VkImageMemoryBarrier to_transfer{};
            to_transfer.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            to_transfer.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            to_transfer.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            to_transfer.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            to_transfer.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            to_transfer.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            to_transfer.image = resources.textures[i].handle;
            to_transfer.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 0, 0, nullptr, 0, nullptr, 1, &to_transfer);
            VkBufferImageCopy texture_copy{};
            texture_copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            texture_copy.imageExtent = {source.width, source.height, 1};
            vkCmdCopyBufferToImage(command, resources.texture_staging[i].handle, resources.textures[i].handle,
                                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &texture_copy);
            VkImageMemoryBarrier to_shader{};
            to_shader.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            to_shader.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            to_shader.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            to_shader.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            to_shader.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            to_shader.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            to_shader.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            to_shader.image = resources.textures[i].handle;
            to_shader.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                                 0, 0, nullptr, 0, nullptr, 1, &to_shader);
        }
        for (std::size_t i = 0; i < resources.secondary_textures.size(); ++i) {
            if (resources.secondary_textures[i].handle == VK_NULL_HANDLE) continue;
            const auto& source = *secondary_textures[i];
            VkImageMemoryBarrier to_transfer{};
            to_transfer.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            to_transfer.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            to_transfer.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            to_transfer.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            to_transfer.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            to_transfer.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            to_transfer.image = resources.secondary_textures[i].handle;
            to_transfer.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 0, 0, nullptr, 0, nullptr, 1, &to_transfer);
            VkBufferImageCopy texture_copy{};
            texture_copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            texture_copy.imageExtent = {source.width, source.height, 1};
            vkCmdCopyBufferToImage(command, resources.secondary_texture_staging[i].handle,
                                   resources.secondary_textures[i].handle,
                                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &texture_copy);
            VkImageMemoryBarrier to_shader{};
            to_shader.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            to_shader.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            to_shader.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            to_shader.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            to_shader.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            to_shader.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            to_shader.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            to_shader.image = resources.secondary_textures[i].handle;
            to_shader.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                                 0, 0, nullptr, 0, nullptr, 1, &to_shader);
        }
    }
    std::array<VkClearValue, 2> clear{};
    clear[0].color = {{0.047F, 0.063F, 0.094F, 1.0F}};
    clear[1].depthStencil = {1.0F, 0};
    VkRenderPassBeginInfo render_begin{};
    render_begin.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    render_begin.renderPass = resources.render_pass;
    render_begin.framebuffer = resources.framebuffer;
    render_begin.renderArea = {{0, 0}, {width, height}};
    render_begin.clearValueCount = static_cast<std::uint32_t>(clear.size());
    render_begin.pClearValues = clear.data();
    vkCmdBeginRenderPass(command, &render_begin, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdPushConstants(command, resources.pipeline_layout, VK_SHADER_STAGE_VERTEX_BIT, 0,
                       sizeof(camera_push), &camera_push);
    const VkDeviceSize vertex_offset = 0;
    vkCmdBindVertexBuffers(command, 0, 1, &geometry.vertex_buffer.handle, &vertex_offset);
    vkCmdBindIndexBuffer(command, geometry.index_buffer.handle, 0, VK_INDEX_TYPE_UINT32);
    const auto depth_for_vertex = [&](std::uint32_t vertex_index) {
        const auto& position = mesh.vertices[vertex_index].position;
        const double horizontal_depth = cos_yaw * position[0] + sin_yaw * position[1];
        return cos_elevation * horizontal_depth + sin_elevation * position[2];
    };
    const auto draw_range = [&](const DrawRange& range, bool is_translucent) {
        const auto material_index = range.material_index;
        vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_GRAPHICS, resources.pipeline_layout,
                                0, 1, &resources.descriptor_sets[material_index], 0, nullptr);
        const float alpha_test_enabled = !alpha_test.empty() && alpha_test[material_index] != 0 ? 1.0F : 0.0F;
        const float alpha_reference = alpha_test_reference.empty() ? 0.0F : alpha_test_reference[material_index];
        const MaterialPushConstants material_settings{alpha_test_enabled, alpha_reference,
                                                       is_translucent ? 1.0F : 0.0F};
        vkCmdPushConstants(command, resources.pipeline_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                           sizeof(material_settings), &material_settings);
        vkCmdDrawIndexed(command, range.index_count, 1, range.first_index, 0, 0);
    };
    vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, resources.pipeline);
    for (const auto& batch : geometry.opaque_batches) draw_range(batch, false);

    thread_local std::vector<std::pair<double, std::size_t>> sorted_translucent_faces;
    sorted_translucent_faces.clear();
    sorted_translucent_faces.reserve(geometry.translucent_faces.size());
    for (std::size_t face_index = 0; face_index < geometry.translucent_faces.size(); ++face_index) {
        const auto& face = geometry.translucent_faces[face_index];
        double center_depth = 0.0;
        for (std::uint32_t index = 0; index < face.index_count; ++index) {
            const auto vertex_index = mesh.indices[face.source_first_index + index];
            center_depth += depth_for_vertex(vertex_index);
        }
        center_depth /= static_cast<double>(face.index_count);
        sorted_translucent_faces.emplace_back(center_depth, face_index);
    }
    std::stable_sort(sorted_translucent_faces.begin(), sorted_translucent_faces.end(),
                     [](const auto& lhs, const auto& rhs) { return lhs.first < rhs.first; });
    if (!sorted_translucent_faces.empty()) {
        vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, resources.translucent_pipeline);
        for (const auto& [depth, face_index] : sorted_translucent_faces) {
            (void)depth;
            draw_range(geometry.translucent_faces[face_index], true);
        }
    }
    vkCmdEndRenderPass(command);
    VkBufferImageCopy copy{};
    copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    copy.imageSubresource.mipLevel = 0;
    copy.imageSubresource.baseArrayLayer = 0;
    copy.imageSubresource.layerCount = 1;
    copy.imageExtent = {width, height, 1};
    vkCmdCopyImageToBuffer(command, resources.color.handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           resources.readback_buffer.handle, 1, &copy);
    check(vkEndCommandBuffer(command), "vkEndCommandBuffer");
    VkSubmitInfo submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &command;
    check(vkQueueSubmit(context_.graphics_queue(), 1, &submit, VK_NULL_HANDLE), "vkQueueSubmit");
    check(vkQueueWaitIdle(context_.graphics_queue()), "vkQueueWaitIdle");
    check(vkMapMemory(device, resources.readback_buffer.memory, 0, image_bytes, 0, &mapped), "vkMapMemory(readback)");
    std::memcpy(image.pixels.data(), mapped, image.pixels.size());
    vkUnmapMemory(device, resources.readback_buffer.memory);
    if (reuse_resources) {
        if (create_resources) {
            for (auto& staging : resources.texture_staging) resources.destroy_buffer(staging);
            for (auto& staging : resources.secondary_texture_staging) resources.destroy_buffer(staging);
            resources.texture_staging.clear();
            resources.secondary_texture_staging.clear();
        }
        active_slot->initialized = true;
    }
    return image;
}
} // namespace libresource::render
