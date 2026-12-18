#pragma once

#include "libresource/bsp/map.hpp"

#include <array>
#include <cstdint>
#include <vector>

namespace libresource::bsp {

struct MeshVertex {
    std::array<float, 3> position{};
};

struct FaceRange {
    std::uint32_t first_index{};
    std::uint32_t index_count{};
    std::int16_t texinfo{-1};
};

struct GeometryStats {
    std::uint32_t source_faces{};
    std::uint32_t rendered_faces{};
    std::uint32_t skipped_faces{};
    std::uint32_t triangles{};
};

struct TriangleMesh {
    std::vector<MeshVertex> vertices;
    std::vector<std::uint32_t> indices;
    std::vector<FaceRange> faces;
    GeometryStats stats;
};

// Reconstructs Source BSP face polygons from vertices, edges, surfedges and
// faces. Polygons are fan-triangulated; displacement tessellation is not yet
// applied, so displacement faces use their coarse BSP boundary.
[[nodiscard]] TriangleMesh build_triangle_mesh(const Map& map);

} // namespace libresource::bsp
