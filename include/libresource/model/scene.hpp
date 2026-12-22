#pragma once

#include "libresource/bsp/geometry.hpp"
#include "libresource/model/studio_model.hpp"
#include "libresource/texture/vtf.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <unordered_map>
#include <vector>

namespace libresource::filesystem { class GameFileSystem; }

namespace libresource::model {

struct PlacedModel {
    std::string name;
    std::array<float, 3> origin{};
    std::array<float, 3> angles{};
    std::shared_ptr<const StaticModel> model;
    bsp::PropLightingLocation lighting{};
    runtime::EntityId owner{};
};

struct StaticPropLoadStats {
    std::size_t instances_found{};
    std::size_t unique_requests{};
    std::size_t unique_models_loaded{};
    std::size_t unique_models_failed{};
    std::size_t placed_instances{};
    // instances_found - placed_instances: instances skipped because their
    // model/skin request failed to decode or was cancelled.
    std::size_t skipped_instances{};
};

// Loads unique static-prop model/skin pairs concurrently (up to four workers) through
// mounted loose files/VPKs/BSP pakfiles, then returns placements in source order.
// Model paths are separator-normalized; a missing .mdl suffix is appended, a
// missing leading "models/" prefix is retried, and VTX companions are probed
// (.dx90/.dx80/.dx70/.sw/plain). Failures are reported per unique request with
// a categorized [Models] diagnostic (see model::LoadError). Per-resource verbose
// logging is enabled with LIBRESOURCE_DEBUG_MODELS=1. A requested cancellation
// stops dispatching further model requests.
[[nodiscard]] std::vector<PlacedModel> load_static_prop_models(
    filesystem::GameFileSystem& game_files, const std::vector<bsp::StaticPropInstance>& static_props,
    std::stop_token cancellation = {}, StaticPropLoadStats* stats = nullptr);

// Appends transformed prop meshes and their material slots to BSP-compatible geometry.
// Supply the source BSP to shade each placement from its local ambient cube.
void append_placed_models(bsp::TriangleMesh& world, const std::vector<PlacedModel>& props,
                          const bsp::Map* lighting_map = nullptr);

// Combines BSP world geometry and placed static-model geometry in Wavefront OBJ.
void write_scene_obj(const bsp::TriangleMesh& world, const std::vector<PlacedModel>& props,
                     const std::filesystem::path& output_path,
                     const std::unordered_map<std::string, std::string>& diffuse_texture_files = {});

// Six square RGBA8 faces packed in cube layer order (+X, -X, +Y, -Y, +Z, -Z).
struct SkyCubemap {
    std::uint32_t size{};
    std::vector<std::uint8_t> pixels;
};

enum class WaterSide : std::uint8_t { none, above, below };

// Values are shared with the fragment shader's material push constants.
enum class MaterialLighting : std::uint32_t { scene = 0, unlit = 1, self_illum_alpha = 2 };

struct SceneMaterialTextures {
    std::vector<texture::RgbaTexture> base;
    std::vector<std::optional<texture::RgbaTexture>> secondary;
    std::vector<std::uint8_t> alpha_test;
    std::vector<float> alpha_test_reference;
    std::vector<std::uint8_t> translucent;
    std::optional<SkyCubemap> sky;
    // Water slots store a tint/opacity texel in base and an optional normal map in secondary.
    std::vector<WaterSide> water;
    std::vector<MaterialLighting> lighting;
};

// Loads diffuse maps, optional $basetexture2 maps, basic VMT alpha-test settings,
// and a complete LDR cubemap when world sky polygons are present.
// Progress is reported from material-loading workers; callback invocations are serialized.
using SceneMaterialProgress = std::function<void(std::size_t completed, std::size_t total)>;
[[nodiscard]] SceneMaterialTextures load_scene_material_texture_sets(
    const bsp::TriangleMesh& scene, filesystem::GameFileSystem& game_files,
    const SceneMaterialProgress& progress = {});
// Static previews have no sky or water pipeline. Keep secondary slots diffuse-only.
[[nodiscard]] SceneMaterialTextures load_offscreen_materials(
    const bsp::TriangleMesh& scene, filesystem::GameFileSystem& game_files);
// Convenience loader for clients that only need a single diffuse image per material.
[[nodiscard]] std::vector<texture::RgbaTexture> load_scene_material_textures(
    const bsp::TriangleMesh& scene, filesystem::GameFileSystem& game_files);

// Resolves simple VMT $basetexture links, decodes supported VTFs to PPM, and writes OBJ/MTL.
[[nodiscard]] std::size_t export_textured_scene_obj(
    const bsp::TriangleMesh& world, const std::vector<PlacedModel>& props,
    filesystem::GameFileSystem& game_files, const std::filesystem::path& output_path);

} // namespace libresource::model
