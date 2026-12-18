#pragma once

#include "libresource/bsp/geometry.hpp"
#include "libresource/model/studio_model.hpp"

#include <array>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace libresource::model {

struct PlacedModel {
    std::string name;
    std::array<float, 3> origin{};
    std::array<float, 3> angles{};
    std::shared_ptr<const StaticModel> model;
};

// Appends transformed prop meshes and their material slots to BSP-compatible geometry.
void append_placed_models(bsp::TriangleMesh& world, const std::vector<PlacedModel>& props);

// Combines BSP world geometry and placed static-model geometry in Wavefront OBJ.
void write_scene_obj(const bsp::TriangleMesh& world, const std::vector<PlacedModel>& props,
                     const std::filesystem::path& output_path,
                     const std::unordered_map<std::string, std::string>& diffuse_texture_files = {});

} // namespace libresource::model
