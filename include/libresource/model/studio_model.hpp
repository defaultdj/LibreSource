#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace libresource::model {

struct Vertex {
    std::array<float, 3> position{};
    std::array<float, 3> normal{};
    std::array<float, 2> uv{};
};

struct Mesh {
    std::string name;
    std::string material_name;
    std::string material_vmt_path;
    std::vector<Vertex> vertices;
    std::vector<std::uint32_t> indices;
};

struct StaticModel {
    std::vector<Mesh> meshes;
    std::uint32_t body_parts{};
    std::uint32_t source_meshes{};
    std::uint32_t triangles{};
};

// Loads Source SDK 2013 studio models (MDL v48, VVD v4, VTX v7), LOD 0,
// using the first model in each body part. This is a bind-pose static preview:
// bone transforms, flexes, materials and animation are intentionally omitted.
[[nodiscard]] StaticModel load_static_model(std::span<const std::uint8_t> mdl_bytes,
                                            std::span<const std::uint8_t> vvd_bytes,
                                            std::span<const std::uint8_t> vtx_bytes,
                                            std::uint32_t skin_family = 0);
[[nodiscard]] StaticModel load_static_model(const std::filesystem::path& mdl_path,
                                            const std::filesystem::path& vvd_path,
                                            const std::filesystem::path& vtx_path,
                                            std::uint32_t skin_family = 0);

// Writes one OBJ object per source mesh and a matching Wavefront face-index stream.
void write_obj(const StaticModel& model, const std::filesystem::path& output_path);

} // namespace libresource::model
