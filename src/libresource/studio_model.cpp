#include "libresource/model/studio_model.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cctype>
#include <cstddef>
#include <cstring>
#include <cstdint>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

namespace libresource::model {
namespace {

using Bytes = std::vector<std::uint8_t>;
constexpr std::uint32_t kMdlId = 0x54534449U; // IDST
constexpr std::uint32_t kVvdId = 0x56534449U; // IDSV
constexpr std::uint32_t kVtxVersion = 7U;
constexpr std::uint32_t kVvdVersion = 4U;
constexpr std::size_t kVvdHeaderSize = 64;
constexpr std::size_t kStudioVertexSize = 48;
constexpr std::size_t kStudioModelSize = 148;
// mstudiomesh_t in source-sdk-2013 src/public/studio.h is 116 bytes on every
// platform: a 48-byte prefix ({material, modelindex, numvertices, vertexoffset,
// numflexes, flexindex, materialtype, materialparam, meshid, center[3]}) plus
// a 4-byte pointer, then numLODVertexes[8] (32 bytes) and unused[8] (32 bytes).
// The 112-byte figure seen in third-party references (pointer-size confusion)
// reads every mesh after the first from the wrong offset and must not be used.
constexpr std::size_t kStudioMeshSize = 116;
constexpr std::size_t kVtxHeaderSize = 36;
constexpr std::size_t kVtxVertexSize = 9;
constexpr std::size_t kVtxBodyPartSize = 8;
constexpr std::size_t kVtxModelSize = 8;
constexpr std::size_t kVtxLodSize = 12;
constexpr std::size_t kVtxMeshSize = 9;
constexpr std::size_t kVtxStripGroupSize = 25;
constexpr std::size_t kVtxStripSize = 27;

[[nodiscard]] Bytes read_file(const std::filesystem::path& path) {
    std::ifstream stream(path, std::ios::binary | std::ios::ate);
    if (!stream) throw std::runtime_error("cannot open " + path.string());
    const auto end = stream.tellg();
    if (end < 0) throw std::runtime_error("cannot determine file size: " + path.string());
    const auto size = static_cast<std::uint64_t>(end);
    if (size > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max()))
        throw std::runtime_error("file is too large: " + path.string());
    Bytes bytes(static_cast<std::size_t>(size));
    stream.seekg(0);
    if (!bytes.empty() && !stream.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())))
        throw std::runtime_error("failed reading " + path.string());
    return bytes;
}

void require_range(const Bytes& data, std::uint64_t offset, std::uint64_t size, std::string_view what) {
    if (offset > data.size() || size > data.size() - static_cast<std::size_t>(offset))
        throw std::runtime_error("truncated or invalid " + std::string(what));
}

[[nodiscard]] std::uint32_t u32(const Bytes& data, std::uint64_t offset, std::string_view what) {
    require_range(data, offset, 4, what);
    const auto i = static_cast<std::size_t>(offset);
    return static_cast<std::uint32_t>(data[i]) |
        (static_cast<std::uint32_t>(data[i + 1]) << 8U) |
        (static_cast<std::uint32_t>(data[i + 2]) << 16U) |
        (static_cast<std::uint32_t>(data[i + 3]) << 24U);
}

[[nodiscard]] std::int32_t i32(const Bytes& data, std::uint64_t offset, std::string_view what) {
    return static_cast<std::int32_t>(u32(data, offset, what));
}

[[nodiscard]] std::uint16_t u16(const Bytes& data, std::uint64_t offset, std::string_view what) {
    require_range(data, offset, 2, what);
    const auto i = static_cast<std::size_t>(offset);
    return static_cast<std::uint16_t>(data[i]) | static_cast<std::uint16_t>(static_cast<std::uint16_t>(data[i + 1]) << 8U);
}

[[nodiscard]] float f32(const Bytes& data, std::uint64_t offset, std::string_view what) {
    const std::uint32_t bits = u32(data, offset, what);
    float value{};
    static_assert(sizeof(value) == sizeof(bits));
    std::memcpy(&value, &bits, sizeof(value));
    if (!std::isfinite(value)) throw std::runtime_error("non-finite float in " + std::string(what));
    return value;
}

[[nodiscard]] std::uint64_t relative(const Bytes& data, std::uint64_t base, std::int32_t displacement,
                                     std::uint64_t count, std::uint64_t stride, std::string_view what) {
    if (displacement < 0) throw std::runtime_error("negative offset in " + std::string(what));
    const auto start = base + static_cast<std::uint32_t>(displacement);
    if (count != 0 && stride > std::numeric_limits<std::uint64_t>::max() / count)
        throw std::runtime_error("size overflow in " + std::string(what));
    require_range(data, start, count * stride, what);
    return start;
}

[[nodiscard]] std::uint32_t nonnegative(std::int32_t value, std::string_view what, std::uint32_t limit = 1'000'000U) {
    if (value < 0 || static_cast<std::uint32_t>(value) > limit)
        throw std::runtime_error("invalid count in " + std::string(what));
    return static_cast<std::uint32_t>(value);
}

[[nodiscard]] std::string model_name(const Bytes& mdl, std::uint64_t model) {
    require_range(mdl, model, 64, "MDL model name");
    std::string name;
    for (std::size_t i = 0; i < 64 && mdl[static_cast<std::size_t>(model) + i] != 0; ++i)
        name.push_back(static_cast<char>(mdl[static_cast<std::size_t>(model) + i]));
    if (name.empty()) name = "mesh";
    for (auto& c : name) if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-' || c == '.')) c = '_';
    return name;
}

void validate_material_path(std::string_view path) {
    if (path.empty() || path.front() == '/' || path.find(':') != std::string_view::npos)
        throw std::runtime_error("unsafe MDL material path");
    std::size_t cursor = 0;
    while (cursor <= path.size()) {
        const auto end = path.find('/', cursor);
        const auto component = path.substr(cursor, end == std::string_view::npos ? path.size() - cursor : end - cursor);
        if (component == "..") throw std::runtime_error("unsafe MDL material path");
        if (end == std::string_view::npos) break;
        cursor = end + 1;
    }
}

[[nodiscard]] std::string relative_string(const Bytes& data, std::uint64_t base, std::int32_t displacement,
                                          std::string_view what, bool allow_empty = false) {
    if (displacement <= 0) throw std::runtime_error("invalid string offset in " + std::string(what));
    const auto offset = base + static_cast<std::uint32_t>(displacement);
    require_range(data, offset, 1, what);
    const auto begin = data.begin() + static_cast<std::ptrdiff_t>(offset);
    const auto end = std::find(begin, data.end(), 0);
    if (end == data.end()) throw std::runtime_error("unterminated string in " + std::string(what));
    std::string result(begin, end);
    if (!allow_empty && result.empty()) throw std::runtime_error("empty string in " + std::string(what));
    return result;
}

void set_material_paths(Mesh& mesh, std::string name, const std::vector<std::string>& directories) {
    const auto normalize = [](std::string& path) {
        std::replace(path.begin(), path.end(), '\\', '/');
        std::transform(path.begin(), path.end(), path.begin(),
                       [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        const bool qualified = path.starts_with("materials/");
        if (qualified) path.erase(0, 10);
        return qualified;
    };
    const bool qualified = normalize(name);
    if (name.ends_with(".vmt")) name.resize(name.size() - 4);
    validate_material_path(name);
    mesh.material_name = name;
    const auto add = [&](const std::string& relative) {
        const auto path = "materials/" + relative + ".vmt";
        if (mesh.material_vmt_path.empty()) mesh.material_vmt_path = path;
        else if (mesh.material_vmt_path != path) mesh.alternate_vmt_paths.push_back(path);
    };
    if (!qualified) {
        for (auto directory : directories) {
            normalize(directory);
            while (directory.ends_with('/')) directory.pop_back();
            if (!directory.empty()) {
                validate_material_path(directory);
                directory += '/';
            }
            add(name.starts_with(directory) ? name : directory + name);
        }
    }
    add(name);
}

struct VvdVertex { Vertex value; };

[[nodiscard]] std::vector<std::uint32_t> triangulate_strip(const std::vector<std::uint16_t>& ids,
                                                           std::uint32_t flags,
                                                           const std::vector<std::uint32_t>& remap) {
    std::vector<std::uint32_t> result;
    if ((flags & 1U) != 0U) {
        for (std::size_t i = 0; i + 2 < ids.size(); i += 3) {
            const auto a = ids[i], b = ids[i + 1], c = ids[i + 2];
            if (a == b || b == c || a == c) continue;
            result.insert(result.end(), {remap[a], remap[b], remap[c]});
        }
    } else if ((flags & 2U) != 0U) {
        for (std::size_t i = 0; i + 2 < ids.size(); ++i) {
            auto a = ids[i], b = ids[i + 1], c = ids[i + 2];
            if ((i & 1U) != 0U) std::swap(a, b);
            if (a == b || b == c || a == c) continue;
            result.insert(result.end(), {remap[a], remap[b], remap[c]});
        }
    }
    return result;
}

} // namespace

namespace {
// Maps the loader's stable error messages onto the machine-readable LoadError
// categories used by diagnostics ("unsupported-version", "checksum-mismatch",
// "invalid-fixup", "invalid-strip", ...).
[[nodiscard]] std::string categorize_model_error(std::string_view message) {
    if (message.find("no triangles") != std::string_view::npos) return "empty-geometry";
    if (message.find("counts differ") != std::string_view::npos) return "mdl-vtx-mismatch";
    if (message.find("fixup") != std::string_view::npos) return "invalid-fixup";
    if (message.find("strip") != std::string_view::npos || message.find("primitive flag") != std::string_view::npos)
        return "invalid-strip";
    if (message.find("material") != std::string_view::npos) return "invalid-material";
    if (message.find("vertex maps") != std::string_view::npos || message.find("index exceeds") != std::string_view::npos ||
        message.find("out-of-range") != std::string_view::npos)
        return "invalid-index";
    if (message.find("offset") != std::string_view::npos || message.find("overflow") != std::string_view::npos)
        return "invalid-offset";
    if (message.find("MDL") != std::string_view::npos) return "invalid-mdl";
    if (message.find("VVD") != std::string_view::npos) return "invalid-vvd";
    if (message.find("VTX") != std::string_view::npos) return "invalid-vtx";
    return "invalid-data";
}

StaticModel decode_static_model(std::span<const std::uint8_t> mdl_bytes,
                              std::span<const std::uint8_t> vvd_bytes,
                              std::span<const std::uint8_t> vtx_bytes,
                              std::uint32_t skin_family) {
    Bytes mdl(mdl_bytes.begin(), mdl_bytes.end());
    const Bytes vvd(vvd_bytes.begin(), vvd_bytes.end());
    const Bytes vtx(vtx_bytes.begin(), vtx_bytes.end());
    require_range(mdl, 0, 240, "MDL header");
    require_range(vvd, 0, kVvdHeaderSize, "VVD header");
    require_range(vtx, 0, kVtxHeaderSize, "VTX header");
    if (u32(mdl, 0, "MDL header") != kMdlId)
        throw LoadError("invalid-mdl-signature", "invalid MDL signature (expected IDST)");
    // Only the static geometry subset is shared: header through bodypartindex,
    // 16-byte body parts, 148-byte models and 116-byte meshes on disk.
    const auto version = u32(mdl, 4, "MDL version");
    if (version != 44 && version != 48)
        throw LoadError("unsupported-mdl-version", "MDL version " + std::to_string(version) +
                        " is unsupported (supported: 44, 48)");
    const auto mdl_length = nonnegative(i32(mdl, 76, "MDL declared length"), "MDL declared length", 2'147'483'647U);
    if (mdl_length < 240 || mdl_length > mdl.size()) throw std::runtime_error("MDL declared length is outside the file");
    mdl.resize(mdl_length);
    if (u32(vvd, 0, "VVD header") != kVvdId)
        throw LoadError("invalid-vvd-signature", "invalid VVD signature (expected IDSV)");
    const auto vvd_version = u32(vvd, 4, "VVD version");
    const auto vtx_version = u32(vtx, 0, "VTX version");
    if (vvd_version != kVvdVersion)
        throw LoadError("unsupported-vvd-version", "VVD version " + std::to_string(vvd_version) + " (supported: 4)");
    if (vtx_version != kVtxVersion)
        throw LoadError("unsupported-vtx-version", "VTX version " + std::to_string(vtx_version) + " (supported: 7)");
    const auto checksum = u32(mdl, 8, "MDL checksum");
    if (u32(vvd, 8, "VVD checksum") != checksum || u32(vtx, 16, "VTX checksum") != checksum)
        throw LoadError("checksum-mismatch", "MDL, VVD and VTX checksums do not match");

    const auto texture_count = nonnegative(i32(mdl, 204, "MDL texture count"), "MDL texture count");
    const auto texture_base = relative(mdl, 0, i32(mdl, 208, "MDL texture offset"), texture_count, 64, "MDL textures");
    std::vector<std::string> texture_names;
    texture_names.reserve(texture_count);
    for (std::uint32_t i = 0; i < texture_count; ++i) {
        const auto record = texture_base + static_cast<std::uint64_t>(i) * 64;
        texture_names.push_back(relative_string(mdl, record, i32(mdl, record, "MDL texture name offset"), "MDL texture name"));
    }
    const auto texture_dir_count = nonnegative(i32(mdl, 212, "MDL texture directory count"), "MDL texture directory count");
    const auto texture_dir_base = relative(mdl, 0, i32(mdl, 216, "MDL texture directory offset"), texture_dir_count, 4, "MDL texture directories");
    std::vector<std::string> texture_dirs;
    texture_dirs.reserve(texture_dir_count);
    for (std::uint32_t i = 0; i < texture_dir_count; ++i) {
        const auto relative_offset = i32(mdl, texture_dir_base + static_cast<std::uint64_t>(i) * 4, "MDL texture directory string offset");
        texture_dirs.push_back(relative_string(mdl, 0, relative_offset, "MDL texture directory", true));
    }
    const auto skin_ref_count = nonnegative(i32(mdl, 220, "MDL skin reference count"), "MDL skin reference count");
    const auto skin_family_count = nonnegative(i32(mdl, 224, "MDL skin family count"), "MDL skin family count");
    const auto skin_entries = static_cast<std::uint64_t>(skin_ref_count) * skin_family_count;
    if (skin_entries > 4'000'000U) throw std::runtime_error("MDL skin table is too large");
    const auto skin_base = relative(mdl, 0, i32(mdl, 228, "MDL skin table offset"), skin_entries, 2, "MDL skin table");
    if (skin_ref_count != 0 && skin_family_count == 0) throw std::runtime_error("MDL has skin references but no skin families");
    const auto selected_skin = skin_family < skin_family_count ? skin_family : 0U;

    const auto lod_count = nonnegative(i32(vvd, 12, "VVD LOD count"), "VVD LOD count", 8);
    if (lod_count == 0) throw std::runtime_error("VVD has no LODs");
    const auto lod0_vertices = nonnegative(i32(vvd, 16, "VVD LOD0 vertex count"), "VVD LOD0 vertex count");
    const auto fixup_count = nonnegative(i32(vvd, 48, "VVD fixup count"), "VVD fixup count");
    const auto fixup_offset = i32(vvd, 52, "VVD fixup offset");
    const auto vertex_offset = i32(vvd, 56, "VVD vertex offset");
    if (fixup_count != 0) (void)relative(vvd, 0, fixup_offset, fixup_count, 12, "VVD fixup table");
    const auto vertex_data = relative(vvd, 0, vertex_offset, lod0_vertices, kStudioVertexSize, "VVD LOD0 vertices");
    std::vector<VvdVertex> raw_vertices(lod0_vertices);
    for (std::uint32_t i = 0; i < lod0_vertices; ++i) {
        const auto offset = vertex_data + static_cast<std::uint64_t>(i) * kStudioVertexSize;
        for (std::size_t k = 0; k < 3; ++k) raw_vertices[i].value.position[k] = f32(vvd, offset + 16 + k * 4, "VVD position");
        for (std::size_t k = 0; k < 3; ++k) raw_vertices[i].value.normal[k] = f32(vvd, offset + 28 + k * 4, "VVD normal");
        for (std::size_t k = 0; k < 2; ++k) raw_vertices[i].value.uv[k] = f32(vvd, offset + 40 + k * 4, "VVD UV");
    }
    std::vector<VvdVertex> vertices;
    if (fixup_count == 0) {
        vertices = std::move(raw_vertices);
    } else {
        vertices.reserve(lod0_vertices);
        // At root LOD 0 all fixups participate. The source ranges must
        // partition the stream, but their destination order is table order.
        std::vector<bool> used(lod0_vertices);
        std::array<std::uint32_t, 8> reconstructed{};
        for (std::uint32_t i = 0; i < fixup_count; ++i) {
            const auto fixup = static_cast<std::uint64_t>(fixup_offset) + static_cast<std::uint64_t>(i) * 12;
            const auto lod = i32(vvd, fixup, "VVD fixup LOD");
            const auto source = nonnegative(i32(vvd, fixup + 4, "VVD fixup source"), "VVD fixup source", lod0_vertices);
            const auto count = nonnegative(i32(vvd, fixup + 8, "VVD fixup vertex count"), "VVD fixup vertex count", lod0_vertices);
            if (lod < 0 || static_cast<std::uint32_t>(lod) >= lod_count ||
                static_cast<std::uint64_t>(source) + count > raw_vertices.size() ||
                vertices.size() + count > lod0_vertices)
                throw std::runtime_error("VVD fixup range is invalid for LOD0");
            for (int level = 0; level <= lod; ++level) reconstructed[level] += count;
            for (auto j = source; j < source + count; ++j) {
                if (used[j]) throw LoadError("invalid-fixup", "overlapping VVD fixup sources");
                used[j] = true;
            }
            vertices.insert(vertices.end(), raw_vertices.begin() + source, raw_vertices.begin() + source + count);
        }
        for (std::uint32_t level = 0; level < lod_count; ++level) {
            if (reconstructed[level] != u32(vvd, 16 + level * 4, "VVD LOD vertex count"))
                throw LoadError("invalid-fixup", "VVD fixups disagree with vertex count for LOD " +
                                std::to_string(level));
        }
    }

    const auto vtx_lod_count = nonnegative(i32(vtx, 20, "VTX LOD count"), "VTX LOD count", 8);
    const auto vtx_bodyparts = nonnegative(i32(vtx, 28, "VTX body part count"), "VTX body part count");
    if (vtx_lod_count == 0) throw std::runtime_error("VTX has no LODs");
    const auto vtx_bodypart_base = relative(vtx, 0, i32(vtx, 32, "VTX body part offset"), vtx_bodyparts, kVtxBodyPartSize, "VTX body parts");
    const auto mdl_bodyparts = nonnegative(i32(mdl, 232, "MDL body part count"), "MDL body part count");
    const auto mdl_bodypart_base = relative(mdl, 0, i32(mdl, 236, "MDL body part offset"), mdl_bodyparts, 16, "MDL body parts");
    if (mdl_bodyparts != vtx_bodyparts) throw std::runtime_error("MDL and VTX body part counts differ");

    StaticModel output;
    output.bone_count = u32(mdl, 156, "MDL bone count");
    output.skin_family_count = skin_family_count;
    output.body_parts = mdl_bodyparts;
    for (std::uint32_t body = 0; body < mdl_bodyparts; ++body) {
        const auto mdl_bp = mdl_bodypart_base + static_cast<std::uint64_t>(body) * 16;
        const auto mdl_models = nonnegative(i32(mdl, mdl_bp + 4, "MDL model count"), "MDL model count");
        const auto mdl_model_base = relative(mdl, mdl_bp, i32(mdl, mdl_bp + 12, "MDL model offset"), mdl_models, kStudioModelSize, "MDL models");
        const auto vtx_bp = vtx_bodypart_base + static_cast<std::uint64_t>(body) * kVtxBodyPartSize;
        const auto vtx_models = nonnegative(i32(vtx, vtx_bp, "VTX model count"), "VTX model count");
        const auto vtx_model_base = relative(vtx, vtx_bp, i32(vtx, vtx_bp + 4, "VTX model offset"), vtx_models, kVtxModelSize, "VTX models");
        if (mdl_models != vtx_models) throw std::runtime_error("MDL and VTX model counts differ");
        if (mdl_models == 0) continue;
        // The default bodygroup selects model zero. Other alternatives are available via bodygroups at runtime.
        const std::uint64_t mdl_model = mdl_model_base;
        const std::uint64_t vtx_model = vtx_model_base;
        const auto mdl_mesh_count = nonnegative(i32(mdl, mdl_model + 72, "MDL mesh count"), "MDL mesh count");
        const auto mdl_mesh_base = relative(mdl, mdl_model, i32(mdl, mdl_model + 76, "MDL mesh offset"), mdl_mesh_count, kStudioMeshSize, "MDL meshes");
        const auto mdl_model_vertex_count = nonnegative(i32(mdl, mdl_model + 80, "MDL model vertex count"), "MDL model vertex count");
        const auto mdl_model_vertex_offset = i32(mdl, mdl_model + 84, "MDL model vertex offset");
        if (mdl_model_vertex_offset < 0 || mdl_model_vertex_offset % static_cast<std::int32_t>(kStudioVertexSize) != 0)
            throw std::runtime_error("invalid MDL model vertex offset");
        const auto model_vertex_base = static_cast<std::uint32_t>(mdl_model_vertex_offset / static_cast<std::int32_t>(kStudioVertexSize));
        if (static_cast<std::uint64_t>(model_vertex_base) + mdl_model_vertex_count > vertices.size())
            throw std::runtime_error("MDL model vertices exceed VVD vertex data");

        const auto model_lods = i32(vtx, vtx_model, "VTX model LOD count");
        if (model_lods <= 0 || static_cast<std::uint32_t>(model_lods) > vtx_lod_count)
            throw LoadError("invalid-vtx", "VTX model LOD count outside file LOD range");
        const auto lod_offset = i32(vtx, vtx_model + 4, "VTX LOD offset");
        if (lod_offset < static_cast<std::int32_t>(kVtxModelSize))
            throw LoadError("invalid-offset", "VTX LOD table overlaps its model header");
        const auto vtx_lod0 = relative(vtx, vtx_model, lod_offset, model_lods, kVtxLodSize, "VTX LODs");
        const auto vtx_mesh_count = nonnegative(i32(vtx, vtx_lod0, "VTX mesh count"), "VTX mesh count");
        const auto vtx_mesh_base = relative(vtx, vtx_lod0, i32(vtx, vtx_lod0 + 4, "VTX mesh offset"), vtx_mesh_count, kVtxMeshSize, "VTX meshes");
        if (vtx_mesh_count != mdl_mesh_count) throw std::runtime_error("MDL and VTX mesh counts differ");

        for (std::uint32_t mesh_index = 0; mesh_index < mdl_mesh_count; ++mesh_index) {
            const auto mdl_mesh = mdl_mesh_base + static_cast<std::uint64_t>(mesh_index) * kStudioMeshSize;
            const auto mesh_vertex_offset = nonnegative(i32(mdl, mdl_mesh + 12, "MDL mesh vertex offset"), "MDL mesh vertex offset", mdl_model_vertex_count);
            const auto mesh_vertex_count = nonnegative(i32(mdl, mdl_mesh + 8, "MDL mesh vertex count"), "MDL mesh vertex count", mdl_model_vertex_count);
            if (static_cast<std::uint64_t>(mesh_vertex_offset) + mesh_vertex_count > mdl_model_vertex_count)
                throw std::runtime_error("MDL mesh vertex range exceeds model vertex data");

            const auto vtx_mesh = vtx_mesh_base + static_cast<std::uint64_t>(mesh_index) * kVtxMeshSize;
            const auto group_count = nonnegative(i32(vtx, vtx_mesh, "VTX strip group count"), "VTX strip group count");
            const auto group_base = relative(vtx, vtx_mesh, i32(vtx, vtx_mesh + 4, "VTX strip group offset"), group_count, kVtxStripGroupSize, "VTX strip groups");
            Mesh mesh;
            mesh.name = model_name(mdl, mdl_model) + "_" + std::to_string(mesh_index);
            const auto material_slot = nonnegative(i32(mdl, mdl_mesh, "MDL mesh material index"), "MDL mesh material index");
            std::uint32_t texture_index = material_slot;
            if (skin_ref_count != 0) {
                if (material_slot >= skin_ref_count) throw std::runtime_error("MDL mesh material slot exceeds skin table");
                const auto skin_entry = static_cast<std::uint64_t>(selected_skin) * skin_ref_count + material_slot;
                texture_index = u16(mdl, skin_base + skin_entry * 2, "MDL skin texture index");
            }
            if (texture_index >= texture_names.size())
                throw LoadError("invalid-material", "MDL texture index outside texture table");
            set_material_paths(mesh, texture_names[texture_index], texture_dirs);
            for (std::uint32_t group_index = 0; group_index < group_count; ++group_index) {
                const auto group = group_base + static_cast<std::uint64_t>(group_index) * kVtxStripGroupSize;
                const auto group_vertices = nonnegative(i32(vtx, group, "VTX group vertex count"), "VTX group vertex count");
                const auto group_vertex_base = relative(vtx, group, i32(vtx, group + 4, "VTX group vertex offset"), group_vertices, kVtxVertexSize, "VTX group vertices");
                const auto group_indices = nonnegative(i32(vtx, group + 8, "VTX group index count"), "VTX group index count");
                const auto group_index_base = relative(vtx, group, i32(vtx, group + 12, "VTX group index offset"), group_indices, 2, "VTX group indices");
                const auto strip_count = nonnegative(i32(vtx, group + 16, "VTX strip count"), "VTX strip count");
                const auto strip_base = relative(vtx, group, i32(vtx, group + 20, "VTX strip offset"), strip_count, kVtxStripSize, "VTX strips");
                std::vector<std::uint32_t> remap(group_vertices);
                for (std::uint32_t vertex_index = 0; vertex_index < group_vertices; ++vertex_index) {
                    const auto record = group_vertex_base + static_cast<std::uint64_t>(vertex_index) * kVtxVertexSize;
                    const auto original = u16(vtx, record + 4, "VTX original mesh vertex");
                    if (original >= mesh_vertex_count) throw std::runtime_error("VTX vertex maps outside MDL mesh");
                    const auto source = static_cast<std::uint64_t>(model_vertex_base) + mesh_vertex_offset + original;
                    if (source >= vertices.size()) throw std::runtime_error("VTX vertex maps outside VVD data");
                    if (mesh.vertices.size() >= std::numeric_limits<std::uint32_t>::max())
                        throw LoadError("invalid-index", "VTX mesh exceeds 32-bit vertex indices");
                    remap[vertex_index] = static_cast<std::uint32_t>(mesh.vertices.size());
                    mesh.vertices.push_back(vertices[static_cast<std::size_t>(source)].value);
                }
                std::vector<std::uint16_t> group_ids(group_indices);
                for (std::uint32_t i = 0; i < group_indices; ++i) {
                    group_ids[i] = u16(vtx, group_index_base + static_cast<std::uint64_t>(i) * 2, "VTX index");
                    if (group_ids[i] >= group_vertices) throw std::runtime_error("VTX index exceeds strip group vertex count");
                }
                for (std::uint32_t strip_index = 0; strip_index < strip_count; ++strip_index) {
                    const auto strip = strip_base + static_cast<std::uint64_t>(strip_index) * kVtxStripSize;
                    const auto strip_num_indices = nonnegative(i32(vtx, strip, "VTX strip index count"), "VTX strip index count", group_indices);
                    const auto strip_index_offset = nonnegative(i32(vtx, strip + 4, "VTX strip index offset"), "VTX strip index offset", group_indices);
                    if (static_cast<std::uint64_t>(strip_index_offset) + strip_num_indices > group_indices)
                        throw std::runtime_error("VTX strip index range exceeds group index buffer");
                    std::vector<std::uint16_t> strip_ids(group_ids.begin() + strip_index_offset,
                                                         group_ids.begin() + strip_index_offset + strip_num_indices);
                    const auto strip_flags = static_cast<std::uint32_t>(vtx[static_cast<std::size_t>(strip + 18)]);
                    const auto primitive = strip_flags & 3U;
                    if ((primitive != 1 && primitive != 2) || (primitive == 1 && strip_num_indices % 3 != 0))
                        throw LoadError("invalid-strip", "invalid VTX primitive flags or triangle list length");
                    const auto triangles = triangulate_strip(strip_ids, strip_flags, remap);
                    mesh.indices.insert(mesh.indices.end(), triangles.begin(), triangles.end());
                }
            }
            if (!mesh.indices.empty()) {
                if (mesh.indices.size() / 3 > std::numeric_limits<std::uint32_t>::max() - output.triangles)
                    throw LoadError("invalid-index", "model triangle count exceeds 32 bits");
                output.triangles += static_cast<std::uint32_t>(mesh.indices.size() / 3);
                output.meshes.push_back(std::move(mesh));
            }
            ++output.source_meshes;
        }
    }
    if (output.triangles == 0)
        throw std::runtime_error("decoded geometry has no triangles (empty strip groups or body parts)");
    return output;
}
} // namespace

StaticModel load_static_model(std::span<const std::uint8_t> mdl_bytes,
                              std::span<const std::uint8_t> vvd_bytes,
                              std::span<const std::uint8_t> vtx_bytes,
                              std::uint32_t skin_family) {
    try {
        return decode_static_model(mdl_bytes, vvd_bytes, vtx_bytes, skin_family);
    } catch (const LoadError&) {
        throw;
    } catch (const std::exception& error) {
        throw LoadError(categorize_model_error(error.what()), error.what());
    }
}

StaticModel load_static_model(const std::filesystem::path& mdl_path,
                              const std::filesystem::path& vvd_path,
                              const std::filesystem::path& vtx_path,
                              std::uint32_t skin_family) {
    const auto read_required = [](const std::filesystem::path& path, const char* missing_category) {
        try {
            return read_file(path);
        } catch (const std::exception& error) {
            const std::string message = error.what();
            if (message.rfind("cannot open", 0) == 0)
                throw LoadError(missing_category, message);
            throw LoadError("invalid-data", message);
        }
    };
    const auto mdl = read_required(mdl_path, "missing-mdl");
    const auto vvd = read_required(vvd_path, "missing-vvd");
    const auto vtx = read_required(vtx_path, "missing-vtx");
    return load_static_model(mdl, vvd, vtx, skin_family);
}

void write_obj(const StaticModel& model, const std::filesystem::path& output_path) {
    std::ofstream out(output_path);
    if (!out) throw std::runtime_error("cannot create " + output_path.string());
    out.precision(9);
    std::uint64_t vertex_base = 1;
    for (const auto& mesh : model.meshes) {
        out << "o " << mesh.name << '\n';
        for (const auto& vertex : mesh.vertices)
            out << "v " << vertex.position[0] << ' ' << vertex.position[1] << ' ' << vertex.position[2] << '\n';
        for (const auto& vertex : mesh.vertices)
            out << "vt " << vertex.uv[0] << ' ' << vertex.uv[1] << '\n';
        for (const auto& vertex : mesh.vertices)
            out << "vn " << vertex.normal[0] << ' ' << vertex.normal[1] << ' ' << vertex.normal[2] << '\n';
        if (!mesh.material_name.empty()) {
            auto material = mesh.material_name;
            for (auto& ch : material) if (!(std::isalnum(static_cast<unsigned char>(ch)) || ch == '_' || ch == '-' || ch == '.')) ch = '_';
            out << "usemtl " << material << '\n';
        }
        for (std::size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
            out << "f";
            for (std::size_t k = 0; k < 3; ++k) {
                const auto index = vertex_base + mesh.indices[i + k];
                out << ' ' << index << '/' << index << '/' << index;
            }
            out << '\n';
        }
        vertex_base += mesh.vertices.size();
    }
    if (!out) throw std::runtime_error("failed writing " + output_path.string());
}

} // namespace libresource::model
