#include "libresource/bsp/geometry.hpp"

#include <bit>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>

namespace libresource::bsp {
namespace {
std::uint16_t u16(const std::uint8_t* bytes) {
    return static_cast<std::uint16_t>(bytes[0] | (static_cast<std::uint16_t>(bytes[1]) << 8U));
}
std::uint32_t u32(const std::uint8_t* bytes) {
    return static_cast<std::uint32_t>(bytes[0]) |
        (static_cast<std::uint32_t>(bytes[1]) << 8U) |
        (static_cast<std::uint32_t>(bytes[2]) << 16U) |
        (static_cast<std::uint32_t>(bytes[3]) << 24U);
}
std::int32_t i32(const std::uint8_t* bytes) { return std::bit_cast<std::int32_t>(u32(bytes)); }
float f32(const std::uint8_t* bytes) { return std::bit_cast<float>(u32(bytes)); }

std::uint32_t checked_count(std::span<const std::uint8_t> data, std::size_t record_size, const char* lump) {
    if (data.size() % record_size != 0) throw std::runtime_error(std::string("malformed BSP ") + lump + " lump size");
    const auto count = data.size() / record_size;
    if (count > std::numeric_limits<std::uint32_t>::max()) throw std::runtime_error(std::string("BSP ") + lump + " lump is too large");
    return static_cast<std::uint32_t>(count);
}
} // namespace

TriangleMesh build_triangle_mesh(const Map& map) {
    const auto vertex_data = map.lump_bytes(3);
    const auto edge_data = map.lump_bytes(12);
    const auto surfedge_data = map.lump_bytes(13);
    const auto face_data = map.lump_bytes(7);
    const auto vertex_count = checked_count(vertex_data, 12, "vertices");
    const auto edge_count = checked_count(edge_data, 4, "edges");
    const auto surfedge_count = checked_count(surfedge_data, 4, "surfedges");
    const auto face_count = checked_count(face_data, 56, "faces");

    TriangleMesh mesh;
    mesh.vertices.reserve(vertex_count);
    for (std::uint32_t i = 0; i < vertex_count; ++i) {
        const auto* entry = vertex_data.data() + static_cast<std::size_t>(i) * 12;
        MeshVertex vertex{{f32(entry), f32(entry + 4), f32(entry + 8)}};
        for (const auto component : vertex.position)
            if (!std::isfinite(component)) throw std::runtime_error("non-finite coordinate in BSP vertex lump");
        mesh.vertices.push_back(vertex);
    }

    mesh.stats.source_faces = face_count;
    for (std::uint32_t face_index = 0; face_index < face_count; ++face_index) {
        const auto* face = face_data.data() + static_cast<std::size_t>(face_index) * 56;
        const auto first_edge = i32(face + 4);
        const auto edge_total = u16(face + 8);
        const auto texinfo = static_cast<std::int16_t>(u16(face + 10));
        if (edge_total < 3) { ++mesh.stats.skipped_faces; continue; }
        if (first_edge < 0 || static_cast<std::uint64_t>(first_edge) + edge_total > surfedge_count)
            throw std::runtime_error("BSP face references surfedges outside the lump");

        std::vector<std::uint32_t> polygon;
        polygon.reserve(edge_total);
        std::uint32_t previous_end = 0;
        for (std::uint32_t local = 0; local < edge_total; ++local) {
            const auto surfedge_index = static_cast<std::size_t>(first_edge) + local;
            const auto surfedge_offset = surfedge_index * 4;
            const auto directed_edge = i32(surfedge_data.data() + surfedge_offset);
            const auto edge_index_64 = directed_edge < 0 ? -static_cast<std::int64_t>(directed_edge) : directed_edge;
            if (edge_index_64 >= edge_count) throw std::runtime_error("BSP surfedge references an edge outside the lump");
            const auto* edge = edge_data.data() + static_cast<std::size_t>(edge_index_64) * 4;
            const auto start_vertex = u16(edge + (directed_edge < 0 ? 2 : 0));
            const auto end_vertex = u16(edge + (directed_edge < 0 ? 0 : 2));
            if (start_vertex >= vertex_count || end_vertex >= vertex_count)
                throw std::runtime_error("BSP edge references a vertex outside the lump");
            if (local > 0 && previous_end != start_vertex)
                throw std::runtime_error("BSP face has a discontinuous surfedge chain");
            polygon.push_back(start_vertex);
            previous_end = end_vertex;
        }
        if (previous_end != polygon.front()) throw std::runtime_error("BSP face surfedge chain does not close");

        if (mesh.indices.size() > std::numeric_limits<std::uint32_t>::max() - (polygon.size() - 2) * 3)
            throw std::runtime_error("triangulated BSP mesh exceeds 32-bit index range");
        const auto first_index = static_cast<std::uint32_t>(mesh.indices.size());
        for (std::size_t corner = 1; corner + 1 < polygon.size(); ++corner) {
            mesh.indices.push_back(polygon[0]);
            mesh.indices.push_back(polygon[corner]);
            mesh.indices.push_back(polygon[corner + 1]);
        }
        const auto index_count = static_cast<std::uint32_t>(mesh.indices.size()) - first_index;
        mesh.faces.push_back({first_index, index_count, texinfo});
        ++mesh.stats.rendered_faces;
        mesh.stats.triangles += index_count / 3;
    }
    return mesh;
}

} // namespace libresource::bsp
