#pragma once

#include "libresource/bsp/map.hpp"
#include "libresource/model/scene.hpp"
#include "libresource/render/camera.hpp"

#include <memory>
#include <string>

namespace libresource::app {

// Opens an SDL3 Vulkan window and continuously presents the prepared scene.
int run_sdl_viewer(const std::string& title, const bsp::TriangleMesh& mesh,
                   const model::SceneMaterialTextures& textures,
                   std::shared_ptr<const bsp::Map> collision_map = {});

} // namespace libresource::app
