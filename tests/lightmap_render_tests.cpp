#include "libresource/render/offscreen_renderer.hpp"

#include <array>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string_view>

namespace {
using namespace libresource;

void require(bool success, const char* message) {
    if (!success) throw std::runtime_error(message);
}

void test_lightmap(const render::VulkanContext& context) {
    // The center luxel is red. All four vertices are dark, so interpolating
    // vertex colors alone cannot reproduce the feature in the middle.
    bsp::TriangleMesh mesh;
    for (const auto& uv : std::array<std::array<float, 2>, 4>{{{0, 0}, {1, 0}, {1, 1}, {0, 1}}}) {
        bsp::MeshVertex vertex;
        vertex.position = {0, 1 - 2 * uv[0], 1 - 2 * uv[1]};
        vertex.light = {0, 0, 0};
        vertex.lightmap_uv = {(0.5F + 2 * uv[0]) / 3, (0.5F + 2 * uv[1]) / 3};
        mesh.vertices.push_back(vertex);
    }
    mesh.indices = {0, 1, 2, 0, 2, 3};
    mesh.faces.push_back({0, 6, 0, 0});
    mesh.lightmap = {3, 3, std::vector<std::uint8_t>(36, 0), 1, 0};
    mesh.lightmap.rgba[16] = 255;

    const render::OffscreenRenderer renderer(context);
    const auto draw = [&](bool lit) { return renderer.render(mesh, {}, 101, 101, lit, 0.0F); };
    constexpr auto center = (50 * 101 + 50) * 4;
    const auto lit = draw(true);
    require(lit.pixels[center] >= 250,
            "fragment shader missed the red center luxel");
    // 3.5% linear inspection fill encodes to approximately 56 in the preview.
    require(lit.pixels[center + 1] >= 54 && lit.pixels[center + 1] <= 58,
            "dark lightmap channel lost its inspection fill");
    require(lit.pixels[center - 35 * 4] < 170, "lightmap UVs did not vary across the quad");
    const auto albedo = draw(false);
    require(albedo.pixels[center] >= 250 && albedo.pixels[center + 1] >= 250,
            "albedo preview still applied scene lighting");

    for (auto& vertex : mesh.vertices) {
        vertex.lightmap_uv = {-1, -1};
        vertex.light = {0, 1, 0};
    }
    const auto fallback = draw(true);
    require(fallback.pixels[center] < 110 && fallback.pixels[center + 1] >= 250,
            "negative UVs did not retain vertex lighting");
    model::SceneMaterialTextures materials;
    materials.base.push_back({1, 1, 0, {255, 255, 255, 0}});
    materials.lighting = {model::MaterialLighting::self_illum_alpha};
    const auto mask = [&](std::uint8_t alpha) {
        materials.base[0].pixels[3] = alpha;
        return renderer.render_scene(mesh, materials, 101, 101, true, 0.0F).pixels[center];
    };
    require(mask(0) == fallback.pixels[center] && mask(255) == 255,
            "self illumination did not respect the diffuse alpha mask");
    const auto partial = mask(128);
    require(partial > 180 && partial < 200, "self illumination must blend in linear space");
    materials.lighting[0] = model::MaterialLighting::unlit;
    require(mask(0) == 255, "unlit material inherited a dark ambient cube");
    mesh.lightmap.rgba.pop_back();
    bool rejected = false;
    try { (void)draw(true); }
    catch (const std::runtime_error& error) {
        rejected = std::string_view(error.what()).find("lightmap atlas") != std::string_view::npos;
    }
    require(rejected, "renderer accepted truncated atlas data");
    mesh.lightmap = {};
    require(draw(true).pixels == fallback.pixels, "missing atlas changed vertex lighting");
}
} // namespace

int main() {
    std::optional<libresource::render::VulkanContext> context;
    try {
        context.emplace();
    } catch (const std::exception& error) {
        const std::string_view reason(error.what());
        std::cerr << "Vulkan initialization failed: " << reason << '\n';
        // Hosts with an SDK but no installed ICD can still run the CPU tests.
        if (reason == "Vulkan loader found no physical devices" ||
            reason == "no Vulkan device exposes a graphics queue" ||
            reason == "vkCreateInstance failed with VkResult -9") return 77;
        return 1;
    }
    try {
        test_lightmap(*context);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
