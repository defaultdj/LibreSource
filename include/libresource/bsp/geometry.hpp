#pragma once

#include "libresource/bsp/map.hpp"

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
};

struct FaceRange {
    std::uint32_t first_index{};
    std::uint32_t index_count{};
    std::int16_t texinfo{-1};
    std::uint32_t material_index{};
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
};

// World-space triangles used only as depth-tested windows into the sky.
struct SkyGeometry {
    std::string name;
    std::vector<std::array<float, 3>> positions;
    std::uint32_t face_count{};
};

struct TriangleMesh {
    std::vector<MeshVertex> vertices;
    std::vector<std::uint32_t> indices;
    std::vector<FaceRange> faces;
    std::vector<MaterialSlot> materials;
    GeometryStats stats;
    SkyGeometry sky;
};

// Reconstructs drawable world-model BSP faces and per-face texture coordinates
// from vertices, edges, surfedges, texinfo and texdata. Brush-entity submodels and
// NODRAW and SKIP faces are excluded. SKY and SKY2D are stored separately.
// Displacement faces use
// their displacement-vertex grids and other polygons are fan-triangulated.
[[nodiscard]] TriangleMesh build_triangle_mesh(const Map& map,
    std::optional<std::uint32_t> visibility_cluster = std::nullopt, std::stop_token cancellation = {});
// Writes BSP world geometry and UVs as OBJ with a simple companion MTL.
void write_triangle_mesh_obj(const TriangleMesh& mesh, const std::filesystem::path& output_path);

} // namespace libresource::bsp
