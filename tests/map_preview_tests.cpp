#include "libresource/app/map_preview.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
void put_u32(std::vector<std::uint8_t>& bytes, std::size_t offset, std::uint32_t value) {
    for (std::size_t i = 0; i < 4; ++i)
        bytes.at(offset + i) = static_cast<std::uint8_t>(value >> (i * 8U));
}

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
}

int main() {
    constexpr std::size_t header_size = 1036;
    auto bsp = std::vector<std::uint8_t>(header_size, 0);
    put_u32(bsp, 0, 0x50534256U);
    put_u32(bsp, 4, 20U);
    put_u32(bsp, header_size - 4, 1U);

    const auto root = std::filesystem::temp_directory_path() / "libresource_map_preview_tests";
    const auto map_path = root / "maps" / "preview_fixture.bsp";
    std::filesystem::create_directories(map_path.parent_path());
    {
        std::ofstream output(map_path, std::ios::binary);
        output.write(reinterpret_cast<const char*>(bsp.data()), static_cast<std::streamsize>(bsp.size()));
        require(output.good(), "failed to write map-preview BSP fixture");
    }

    libresource::filesystem::GameFileSystem files;
    files.mount_game_directory(root);
    std::vector<libresource::app::MapPreviewProgress> progress;
    const auto scene = libresource::app::prepare_map_preview(files, "maps/preview_fixture.bsp",
        [&progress](const auto& update) { progress.push_back(update); });

    require(scene.title == "preview_fixture.bsp", "prepared scene title does not match map filename");
    require(scene.collision_map && scene.collision_map->version() == 20,
            "prepared scene did not retain the parsed map for player collision");
    require(scene.mesh.vertices.empty() && scene.mesh.indices.empty(), "empty BSP fixture unexpectedly produced geometry");
    require(scene.textures.base.size() == 1 && scene.textures.base[0].width == 1 &&
            scene.textures.base[0].height == 1 && scene.textures.base[0].pixels ==
                std::vector<std::uint8_t>({255, 255, 255, 255}),
            "empty BSP should receive the renderer's white fallback texture");
    require(progress.size() >= 8, "map preparation did not report all expected progress stages");
    require(progress.front().stage == libresource::app::MapPreviewLoadStage::reading_map &&
            progress.back().stage == libresource::app::MapPreviewLoadStage::ready,
            "map preparation progress did not span reading through ready");
    require(progress.back().completed == 1 && progress.back().total == 1,
            "ready progress event should be complete");

    std::stop_source cancellation;
    cancellation.request_stop();
    bool cancelled = false;
    try {
        (void)libresource::app::prepare_map_preview(files, "maps/preview_fixture.bsp", {}, cancellation.get_token());
    } catch (const libresource::app::MapPreviewCancelled&) {
        cancelled = true;
    }
    require(cancelled, "map preparation should honor a cancellation requested before it starts");

    std::stop_source mid_stage_cancellation;
    bool mid_stage_cancelled = false;
    try {
        (void)libresource::app::prepare_map_preview(files, "maps/preview_fixture.bsp",
            [&mid_stage_cancellation](const auto& update) {
                if (update.stage == libresource::app::MapPreviewLoadStage::building_geometry && update.completed == 0)
                    mid_stage_cancellation.request_stop();
            }, mid_stage_cancellation.get_token());
    } catch (const libresource::app::MapPreviewCancelled&) {
        mid_stage_cancelled = true;
    }
    require(mid_stage_cancelled, "map preparation should stop when cancellation is requested during loading");

#ifndef LIBRESOURCE_HAS_SDL3_VIEWER
    bool preview_error_reported = false;
    try {
        (void)libresource::app::open_map_preview(files, "maps/preview_fixture.bsp");
    } catch (const std::runtime_error& error) {
        preview_error_reported = std::string(error.what()).find("SDL3") != std::string::npos;
    }
    require(preview_error_reported, "a build without SDL3 should report why interactive preview is unavailable");
#endif
    return 0;
}
