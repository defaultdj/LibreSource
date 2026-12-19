#pragma once

#include "libresource/filesystem/game_filesystem.hpp"

#include <string_view>

namespace libresource::app {

// Loads a BSP and its available static-prop/material assets from mounted game
// files, opens the interactive SDL preview, and returns when the window closes.
// The mounted filesystem must outlive this call. Requires SDL3 and the Vulkan
// renderer at build time; otherwise throws a descriptive runtime error.
int open_map_preview(filesystem::GameFileSystem& files, std::string_view game_path);

} // namespace libresource::app
