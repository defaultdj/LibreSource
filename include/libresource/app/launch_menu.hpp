#pragma once

#include <filesystem>

namespace libresource::app {

// Opens the lightweight keyboard-driven launch menu for a Source game install.
int launch_menu(const std::filesystem::path& game_path);
// Non-interactive initialization probe used by deterministic CTest smoke tests.
int launch_menu_smoke(const std::filesystem::path& game_path);

} // namespace libresource::app
