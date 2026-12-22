#pragma once

#include "libresource/bsp/map.hpp"
#include "libresource/runtime/entities.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

namespace libresource::bsp {

struct MeshVertex {
    std::array<float, 3> position{};
    std::array<float, 2> uv{};
    std::array<float, 3> light{1.0F, 1.0F, 1.0F};
    float blend_alpha{1.0F};
    // Negative coordinates select vertex lighting.
    std::array<float, 2> lightmap_uv{-1.0F, -1.0F};
};

struct FaceRange {
    std::uint32_t first_index{};
    std::uint32_t index_count{};
    std::int16_t texinfo{-1};
    std::uint32_t material_index{};
    runtime::EntityId owner{};
};

struct MaterialSlot {
    std::string name;
    std::string vmt_path;
};

struct GeometryStats {
    std::uint32_t source_faces{};
    std::uint32_t rendered_faces{};
    std::uint32_t skipped_faces{};
    std::uint32_t displacement_faces{};
    std::uint32_t triangles{};
    std::uint32_t brush_models{};
    std::uint32_t brush_faces{};
};

// World-space triangles used only as depth-tested windows into the sky.
struct SkyGeometry {
    std::string name;
    std::vector<std::array<float, 3>> positions;
    std::uint32_t face_count{};
};

struct LightmapAtlas {
    std::uint32_t width{}, height{};
    std::vector<std::uint8_t> rgba; // Linear UNORM, with replicated one-luxel borders.
    std::uint32_t packed_faces{}, overflow_faces{};
};

struct TriangleMesh {
    std::vector<MeshVertex> vertices;
    std::vector<std::uint32_t> indices;
    std::vector<FaceRange> faces;
    std::vector<MaterialSlot> materials;
    GeometryStats stats;
    SkyGeometry sky;
    LightmapAtlas lightmap;
    runtime::EntityWorld entities;
    std::vector<StaticPropInstance> entity_models;
};

enum class MeshScope { world, scene };

// Reconstructs BSP faces and per-face texture coordinates. Exports default to
// world geometry. Scene previews also bind supported brush entities.
// NODRAW and SKIP are excluded. World SKY and SKY2D are stored separately.
// Displacement faces use
// their displacement-vertex grids and other polygons are fan-triangulated.
// Pass a nonzero atlas limit to prepare planar LDR lightmaps (up to 4096).
[[nodiscard]] TriangleMesh build_triangle_mesh(const Map& map,
    std::optional<std::uint32_t> visibility_cluster = std::nullopt, std::stop_token cancellation = {},
    std::uint32_t atlas_limit = 0, MeshScope scope = MeshScope::world);
// Only rendering paths need to decode and pack the lightmap pixels.
[[nodiscard]] inline TriangleMesh build_render_mesh(const Map& map,
    std::optional<std::uint32_t> visibility_cluster = std::nullopt, std::stop_token cancellation = {}) {
    return build_triangle_mesh(map, visibility_cluster, cancellation, 4096, MeshScope::scene);
}

// Writes BSP world geometry and UVs as OBJ with a simple companion MTL.
void write_triangle_mesh_obj(const TriangleMesh& mesh, const std::filesystem::path& output_path);

} // namespace libresource::bsp
