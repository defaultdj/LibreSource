#include "libresource/app/map_preview.hpp"

#include "libresource/bsp/map.hpp"

#include <chrono>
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

void report_progress(const MapPreviewProgressCallback& callback, MapPreviewLoadStage stage,
                     std::size_t completed, std::size_t total) {
    if (callback) callback({stage, completed, total});
}

void throw_if_cancelled(std::stop_token cancellation) {
    if (cancellation.stop_requested()) throw MapPreviewCancelled{};
}
} // namespace

PreparedMapPreview prepare_map_preview(filesystem::GameFileSystem& files, std::string_view game_path,
                                       const MapPreviewProgressCallback& progress,
                                       std::stop_token cancellation) {
    throw_if_cancelled(cancellation);
    report_progress(progress, MapPreviewLoadStage::reading_map, 0, 1);
    auto bytes = files.read(game_path);
    throw_if_cancelled(cancellation);
    if (!bytes) throw std::runtime_error("map file was not found in mounted game content: " + std::string(game_path));
    auto map = std::make_shared<bsp::Map>(bsp::Map::from_bytes(std::move(*bytes), std::filesystem::path(game_path)));
    throw_if_cancelled(cancellation);
    report_progress(progress, MapPreviewLoadStage::reading_map, 1, 1);
    report_progress(progress, MapPreviewLoadStage::preparing_collision, 0, 1);
    try {
        map->prepare_collision_index(cancellation);
    } catch (...) {
        if (cancellation.stop_requested()) throw MapPreviewCancelled{};
        throw;
    }
    throw_if_cancelled(cancellation);
    report_progress(progress, MapPreviewLoadStage::preparing_collision, 1, 1);

    ScopedBspPakfileMount pakfile_mount(files);
    pakfile_mount.mount(map->lump_bytes(40));
    throw_if_cancelled(cancellation);
    report_progress(progress, MapPreviewLoadStage::building_geometry, 0, 1);
    bsp::TriangleMesh mesh;
    try {
        mesh = bsp::build_render_mesh(*map, std::nullopt, cancellation);
    } catch (...) {
        if (cancellation.stop_requested()) throw MapPreviewCancelled{};
        throw;
    }
    throw_if_cancelled(cancellation);
    report_progress(progress, MapPreviewLoadStage::building_geometry, 1, 1);

    std::vector<bsp::StaticPropInstance> static_props;
    {
        const auto props_started = std::chrono::steady_clock::now();
        bsp::StaticPropInspection inspection;
        try {
            static_props = map->static_props(std::nullopt, &inspection);
        } catch (const std::exception& error) {
            std::cerr << "warning: omitting static props from map preview: " << error.what() << '\n';
        }
        const auto props_elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - props_started).count();
        std::cerr << inspection.describe()
                  << "[StaticProps] Parsed " << static_props.size() << " static prop instance(s) in "
                  << props_elapsed << " ms\n";
    }
    throw_if_cancelled(cancellation);
    report_progress(progress, MapPreviewLoadStage::loading_static_props, 0, 1);
    std::vector<model::PlacedModel> placed_models;
    model::StaticPropLoadStats model_stats;
    const auto triangles_before_props = mesh.stats.triangles;
    try {
        static_props.insert(static_props.end(), mesh.entity_models.begin(), mesh.entity_models.end());
        placed_models = model::load_static_prop_models(files, static_props, cancellation, &model_stats);
    } catch (...) {
        if (cancellation.stop_requested()) throw MapPreviewCancelled{};
        throw;
    }
    throw_if_cancelled(cancellation);
    model::append_placed_models(mesh, placed_models, map.get());
    throw_if_cancelled(cancellation);
    const auto added_prop_triangles = mesh.stats.triangles - triangles_before_props;
    std::cerr << "[ModelScene] World triangles before props: " << triangles_before_props << '\n'
              << "[ModelScene] World triangles after props: " << mesh.stats.triangles << '\n'
              << "[ModelScene] Added prop triangles: " << added_prop_triangles << '\n';
    report_progress(progress, MapPreviewLoadStage::loading_static_props, 1, 1);

    auto textures = model::load_scene_material_texture_sets(mesh, files,
        [&progress, cancellation](std::size_t completed, std::size_t total) {
            throw_if_cancelled(cancellation);
            report_progress(progress, MapPreviewLoadStage::loading_materials, completed, total);
        });
    throw_if_cancelled(cancellation);
    report_progress(progress, MapPreviewLoadStage::ready, 1, 1);
    return {std::filesystem::path(game_path).filename().string(), std::move(mesh), std::move(textures), std::move(map)};
}

int open_map_preview(PreparedMapPreview scene) {
#ifndef LIBRESOURCE_HAS_SDL3_VIEWER
    (void)scene;
    throw std::runtime_error("interactive map preview requires a build with Vulkan, glslc, and SDL3");
#else
    const auto title = scene.title + " — LibreSource map preview";
    return run_sdl_viewer(title, scene.mesh, scene.textures, std::move(scene.collision_map));
#endif
}

int open_map_preview(filesystem::GameFileSystem& files, std::string_view game_path,
                     const MapPreviewProgressCallback& progress) {
#ifndef LIBRESOURCE_HAS_SDL3_VIEWER
    (void)files;
    (void)game_path;
    (void)progress;
    throw std::runtime_error("interactive map preview requires a build with Vulkan, glslc, and SDL3");
#else
    return open_map_preview(prepare_map_preview(files, game_path, progress));
#endif
}

} // namespace libresource::app
