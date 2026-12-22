#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace libresource::model {

// Model decoding failure with a stable machine-readable category such as
// "missing-mdl", "unsupported-mdl-version", "checksum-mismatch",
// "invalid-fixup", "invalid-strip", "empty-geometry" or "invalid-data".
class LoadError : public std::runtime_error {
public:
    LoadError(std::string category, const std::string& message)
        : std::runtime_error(message), category_(std::move(category)) {}
    [[nodiscard]] const std::string& category() const noexcept { return category_; }

private:
    std::string category_;
};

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
    std::vector<std::string> alternate_vmt_paths;
};

struct StaticModel {
    std::vector<Mesh> meshes;
    std::uint32_t body_parts{};
    std::uint32_t source_meshes{};
    std::uint32_t triangles{};
    std::uint32_t skin_family_count{};
    std::uint32_t bone_count{};
};

// Loads studio models (MDL v44/v48, VVD v4, VTX v7), LOD 0,
// using model zero of each body part — the default bodygroup selection;
// mutually exclusive bodygroup alternatives are never rendered together.
// Material slots are resolved through the MDL skin family table; an
// out-of-range skin request selects family zero.
// This is a bind-pose static preview: bone transforms, flexes and animation
// are intentionally omitted. Failures throw LoadError with a stable category
// ("unsupported-mdl-version", "checksum-mismatch", "invalid-fixup", ...).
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
