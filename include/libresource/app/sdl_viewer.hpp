#pragma once

#include "libresource/render/offscreen_renderer.hpp"

#include <cstdint>
#include <functional>
#include <string>

namespace libresource::app {

using InteractiveRender = std::function<render::RgbaImage(
    std::uint32_t width, std::uint32_t height, const render::OrbitCamera& camera)>;

// Opens a resizable SDL window and runs the supplied offscreen scene renderer on a
// worker after camera input settles. Drag and release with the left mouse button to orbit,
// use the wheel to zoom, and press R to reset the view.
int run_sdl_viewer(const std::string& title, InteractiveRender render_scene);

} // namespace libresource::app
