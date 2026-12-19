#pragma once

#include <filesystem>

namespace libresource::app {

// Opens the graphical game-folder and map browser. If a game path is supplied,
// it skips the folder chooser; otherwise the SDL file dialog is used.
int launch_gui(const std::filesystem::path& game_path = {});

} // namespace libresource::app
