#include "libresource/render/offscreen_renderer.hpp"

#include <array>
#include <cstdlib>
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
    runtime::Entity panel;
    panel.name = "panel";
    mesh.faces[0].owner = mesh.entities.add(panel);
    mesh.entities.send("panel", runtime::Input::disable);
    require(draw(true).pixels[center] < 100, "disabled brush still rendered");
    mesh.entities.send("panel", runtime::Input::enable);
    require(draw(true).pixels == lit.pixels, "re-enabled brush lost its lighting");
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

void test_mip_filtering(const render::VulkanContext& context) {
    bsp::TriangleMesh mesh;
    for (const auto& uv : std::array<std::array<float, 2>, 4>{{{0, 0}, {1, 0}, {1, 1}, {0, 1}}}) {
        bsp::MeshVertex vertex;
        vertex.position = {0, 1 - 2 * uv[0], 1 - 2 * uv[1]};
        vertex.uv = uv;
        mesh.vertices.push_back(vertex);
    }
    mesh.indices = {0, 1, 2, 0, 2, 3};
    mesh.faces.push_back({0, 6, 0, 0});
    model::SceneMaterialTextures materials;
    const auto solid = [](unsigned side, unsigned channel) {
        std::vector<std::uint8_t> pixels(side * side * 4);
        for (std::size_t i = 0; i < pixels.size(); i += 4) {
            pixels[i + channel] = 255;
            pixels[i + 3] = 255;
        }
        return pixels;
    };
    materials.base.push_back({4, 4, 0, solid(4, 0), {solid(2, 1), solid(1, 2)}});
    materials.secondary.push_back(texture::RgbaTexture{4, 4, 0, solid(4, 2), {solid(2, 1)}});
    render::OffscreenRenderer renderer(context);
    const auto check = [&](unsigned channel) {
        const auto result = renderer.render_scene(mesh, materials, 65, 65, false, 0.0F);
        require(result.pixels[(32 * 65 + 32) * 4 + channel] >= 250, "unexpected sampled mip level");
    };
    check(0);
    if (const auto* af = std::getenv("LIBRESOURCE_ANISOTROPY"); af && std::string_view(af) == "1") {
        require(context.material_anisotropy() == 1.0F, "anisotropy override ignored");
        // A four-texel texture repeated 18.38 times across 52 pixels gives LOD ~0.5.
        auto half = mesh;
        for (auto& v : half.vertices) for (auto& coordinate : v.uv) coordinate *= 18.38F;
        const auto mixed = renderer.render(half, materials.base, {}, {}, {}, {}, 65, 65, false,
                                           render::OrbitCamera{0.0F, 1.0F, 1.0F});
        const auto center = (32 * 65 + 32) * 4;
        require(mixed.pixels[center] > 85 && mixed.pixels[center + 1] > 85 && mixed.pixels[center + 2] < 10,
                "trilinear sampling did not blend adjacent mip levels");
    }
    for (auto& v : mesh.vertices) for (auto& coordinate : v.uv) coordinate *= 1024;
    check(2);
    for (auto& v : mesh.vertices) v.blend_alpha = 0;
    check(1); // Partial secondary chain clamps at 2x2.
    materials.secondary[0]->lower_mips[0].pop_back();
    bool rejected = false;
    try { (void)renderer.render_scene(mesh, materials, 65, 65); }
    catch (const std::runtime_error& error) {
        rejected = std::string_view(error.what()).find("mip payload") != std::string_view::npos;
    }
    require(rejected, "invalid secondary mip reached upload");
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
        test_mip_filtering(*context);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
