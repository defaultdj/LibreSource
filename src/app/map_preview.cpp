#include "libresource/app/map_preview.hpp"

#include "libresource/bsp/geometry.hpp"
#include "libresource/bsp/map.hpp"

#include <cstdint>
#include <filesystem>
#include <iostream>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#ifdef LIBRESOURCE_HAS_SDL3_VIEWER
#include "libresource/app/sdl_viewer.hpp"
#include "libresource/model/scene.hpp"
#include "libresource/render/offscreen_renderer.hpp"
#include "libresource/render/vulkan_context.hpp"
#endif

namespace libresource::app {
namespace {
class ScopedBspPakfileMount {
public:
    explicit ScopedBspPakfileMount(filesystem::GameFileSystem& files) : files_(files) {}
    ~ScopedBspPakfileMount() { if (mounted_) files_.unmount_last_bsp_pakfile(); }
    void mount(std::span<const std::uint8_t> bytes) {
        if (bytes.empty()) return;
        files_.mount_bsp_pakfile(bytes);
        mounted_ = true;
    }
    ScopedBspPakfileMount(const ScopedBspPakfileMount&) = delete;
    ScopedBspPakfileMount& operator=(const ScopedBspPakfileMount&) = delete;
private:
    filesystem::GameFileSystem& files_;
    bool mounted_{};
};
} // namespace

int open_map_preview(filesystem::GameFileSystem& files, std::string_view game_path) {
#ifndef LIBRESOURCE_HAS_SDL3_VIEWER
    (void)files;
    (void)game_path;
    throw std::runtime_error("interactive map preview requires a build with Vulkan, glslc, and SDL3");
#else
    auto bytes = files.read(game_path);
    if (!bytes) throw std::runtime_error("map file was not found in mounted game content: " + std::string(game_path));
    const auto map = bsp::Map::from_bytes(std::move(*bytes), std::filesystem::path(game_path));

    ScopedBspPakfileMount pakfile_mount(files);
    pakfile_mount.mount(map.lump_bytes(40));
    auto mesh = bsp::build_triangle_mesh(map);
    std::vector<bsp::StaticPropInstance> static_props;
    try {
        static_props = map.static_props();
    } catch (const std::exception& error) {
        std::cerr << "warning: omitting static props from map preview: " << error.what() << '\n';
    }
    const auto placed_models = model::load_static_prop_models(files, static_props);
    model::append_placed_models(mesh, placed_models);
    const auto textures = model::load_scene_material_texture_sets(mesh, files);

    const render::VulkanContext context;
    const render::OffscreenRenderer renderer(context);
    const auto title = std::filesystem::path(game_path).filename().string() + " — LibreSource map preview";
    return run_sdl_viewer(title,
        [&renderer, &mesh, &textures](std::uint32_t width, std::uint32_t height,
                                     const render::OrbitCamera& camera) {
            return renderer.render(mesh, textures.base, textures.secondary, textures.alpha_test,
                                   textures.alpha_test_reference, textures.translucent,
                                   width, height, true, camera);
        });
#endif
}

} // namespace libresource::app
