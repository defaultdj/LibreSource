#pragma once

#include "libresource/bsp/geometry.hpp"
#include "libresource/filesystem/game_filesystem.hpp"
#include "libresource/model/scene.hpp"

#include <cstddef>
#include <functional>
#include <string>
#include <string_view>

namespace libresource::app {

enum class MapPreviewLoadStage {
    reading_map,
    building_geometry,
    loading_static_props,
    loading_materials,
    ready
};

struct MapPreviewProgress {
    MapPreviewLoadStage stage{};
    std::size_t completed{};
    std::size_t total{};
};
using MapPreviewProgressCallback = std::function<void(const MapPreviewProgress&)>;

struct PreparedMapPreview {
    std::string title;
    bsp::TriangleMesh mesh;
    model::SceneMaterialTextures textures;
};

// Prepares a renderable BSP scene from a mounted game search path. Progress
// callbacks are serialized but the material-loading updates may run on a worker.
[[nodiscard]] PreparedMapPreview prepare_map_preview(
    filesystem::GameFileSystem& files, std::string_view game_path,
    const MapPreviewProgressCallback& progress = {});

// Opens an already prepared scene in the interactive SDL preview. This overload
// lets a GUI prepare scenes on a worker, show progress, then hand the result over.
int open_map_preview(PreparedMapPreview scene);

// Loads a map, opens its interactive SDL preview, and returns when the window
// closes. Requires SDL3 and the Vulkan renderer at build time; otherwise throws.
// The mounted filesystem must outlive this call.
int open_map_preview(filesystem::GameFileSystem& files, std::string_view game_path,
                     const MapPreviewProgressCallback& progress = {});

} // namespace libresource::app
