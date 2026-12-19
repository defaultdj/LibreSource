#pragma once

#include "libresource/bsp/map.hpp"
#include "libresource/render/offscreen_renderer.hpp"

#include <cstdint>
#include <memory>
#include <functional>
#include <string>

namespace libresource::app {

using InteractiveRender = std::function<render::RgbaImage(
    std::uint32_t width, std::uint32_t height, const render::OrbitCamera& camera)>;

// Opens a resizable SDL window and runs draft and final scene renders on a worker.
// Drag with the left mouse button to orbit; release requests a full-resolution frame,
// use the wheel to zoom, and press R to reset the view.
int run_sdl_viewer(const std::string& title, InteractiveRender render_scene,
                   std::shared_ptr<const bsp::Map> collision_map = {});

} // namespace libresource::app
