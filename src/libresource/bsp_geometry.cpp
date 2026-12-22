#include "libresource/bsp/geometry.hpp"

#include "bsp_entities.hpp"
#include "source_rotation.hpp"

#include <algorithm>
#include <bit>
#include <cctype>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <limits>
#include <map>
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
std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

std::array<float, 3> decode_rgbexp32(const std::uint8_t* color) {
    const auto exponent = std::bit_cast<std::int8_t>(color[3]);
    // RGBExp32 carries byte-scale intensities. Normalize before LDR saturation
    // so a warm sample such as (147, 63, 0, -2) keeps its channel ratios.
    const float scale = std::ldexp(1.0F / 255.0F, exponent);
    return {color[0] * scale, color[1] * scale, color[2] * scale};
}

struct LightmapPatch {
    std::size_t first_vertex, vertex_count;
    std::uint32_t width, height;
    const std::uint8_t* samples;
    std::uint32_t x{}, y{};
};

void pack_lightmaps(TriangleMesh& mesh, std::vector<LightmapPatch>& patches,
                    std::uint32_t limit, std::stop_token cancellation) {
    if (patches.empty()) return;
    auto& atlas = mesh.lightmap;
    std::stable_sort(patches.begin(), patches.end(), [](const auto& a, const auto& b) {
        return a.height > b.height;
    });
    // Retry the shelves at increasing widths. Allocate only their occupied bounds.
    for (auto width = std::min(64U, limit); ; width = std::min(width * 2, limit)) {
        atlas = {};
        std::uint32_t x = 0, y = 0;
        for (auto& patch : patches) {
            const auto w = patch.width + 2, h = patch.height + 2;
            patch.x = 0;
            if (w > width || h > limit) {
                ++atlas.overflow_faces;
                continue;
            }
            const bool wrap = x + w > width;
            const auto row = wrap ? atlas.height : y;
            if (row + h > limit) {
                ++atlas.overflow_faces;
                continue;
            }
            if (wrap) x = 0;
            y = row;
            patch.x = x + 1;
            patch.y = y + 1;
            x += w;
            atlas.width = std::max(atlas.width, x);
            atlas.height = std::max(atlas.height, y + h);
            ++atlas.packed_faces;
        }
        if (width == limit || (!atlas.overflow_faces && atlas.height <= width)) break;
    }
    atlas.rgba.resize(atlas.width * atlas.height * 4);
    for (const auto& patch : patches) {
        if (!patch.x) {
            for (auto& vertex : std::span(mesh.vertices).subspan(patch.first_vertex, patch.vertex_count))
                vertex.lightmap_uv = {-1.0F, -1.0F};
            continue;
        }
        for (std::uint32_t y = 0; y < patch.height + 2; ++y) {
            if (cancellation.stop_requested()) throw std::runtime_error("BSP geometry build cancelled");
            const auto sy = std::clamp(y, 1U, patch.height) - 1;
            for (std::uint32_t x = 0; x < patch.width + 2; ++x) {
                const auto sx = std::clamp(x, 1U, patch.width) - 1;
                const auto rgb = decode_rgbexp32(patch.samples + 4 * (sy * patch.width + sx));
                auto* dst = atlas.rgba.data() + 4 * ((patch.y + y - 1) * atlas.width + patch.x + x - 1);
                for (std::size_t i = 0; i < 3; ++i)
                    dst[i] = static_cast<std::uint8_t>(std::min(rgb[i], 1.0F) * 255.0F + 0.5F);
                dst[3] = 255;
            }
        }
        for (auto& vertex : std::span(mesh.vertices).subspan(patch.first_vertex, patch.vertex_count)) {
            auto& uv = vertex.lightmap_uv;
            uv[0] = (static_cast<float>(patch.x) + uv[0] + 0.5F) / static_cast<float>(atlas.width);
            uv[1] = (static_cast<float>(patch.y) + uv[1] + 0.5F) / static_cast<float>(atlas.height);
        }
    }
}
} // namespace

TriangleMesh build_triangle_mesh(const Map& map, std::optional<std::uint32_t> visibility_cluster,
                                 std::stop_token cancellation, std::uint32_t atlas_limit, MeshScope scope) {
    atlas_limit = std::min(atlas_limit, 4096U);
    std::vector<LightmapPatch> patches;
    const auto vertex_data = map.lump_bytes(3);
    const auto edge_data = map.lump_bytes(12);
    const auto surfedge_data = map.lump_bytes(13);
    const auto face_data = map.lump_bytes(7);
    const auto texinfo_data = map.lump_bytes(6);
    const auto texdata_data = map.lump_bytes(2);
    const auto dispinfo_data = map.lump_bytes(26);
    const auto dispvert_data = map.lump_bytes(33);
    std::span<const std::uint8_t> lighting_data;
    try { lighting_data = map.lump_bytes(8); }
    catch (const std::runtime_error&) { /* unsupported compressed light data: use unlit fallback */ }
    const auto vertex_count = checked_count(vertex_data, 12, "vertices");
    const auto edge_count = checked_count(edge_data, 4, "edges");
    const auto surfedge_count = checked_count(surfedge_data, 4, "surfedges");
    const auto face_count = checked_count(face_data, 56, "faces");
    std::uint32_t world_first_face = 0;
    std::uint32_t world_face_end = face_count;
    const auto model_data = map.lump_bytes(14);
    if (!model_data.empty()) {
        if (checked_count(model_data, 48, "models") == 0)
            throw std::runtime_error("BSP model lump contains no world model");
        const auto* world_model = model_data.data();
        const auto first_face = i32(world_model + 40);
        const auto model_face_count = i32(world_model + 44);
        if (first_face < 0 || model_face_count < 0 ||
            static_cast<std::uint64_t>(first_face) + static_cast<std::uint64_t>(model_face_count) > face_count)
            throw std::runtime_error("BSP world model face range exceeds the face lump");
        world_first_face = static_cast<std::uint32_t>(first_face);
        world_face_end = world_first_face + static_cast<std::uint32_t>(model_face_count);
    }
    TriangleMesh mesh;
    std::vector<runtime::EntityId> owners;
    if (scope == MeshScope::scene) {
        owners.resize(face_count);
        for (const auto& binding : load_entities(map, mesh.entities, mesh.entity_models, cancellation)) {
            if (binding.model >= model_data.size() / 48) continue;
            const auto* model = model_data.data() + binding.model * 48;
            const auto first = i32(model + 40), count = i32(model + 44);
            if (first < 0 || count <= 0 || static_cast<std::uint64_t>(first) + count > face_count) continue;
            const auto begin = static_cast<std::uint32_t>(first);
            const auto end = begin + static_cast<std::uint32_t>(count);
            // A malformed or duplicate binding must never claim world faces or
            // amplify the mesh by repeatedly appending the same BSP polygon.
            if (begin < world_face_end && end > world_first_face) continue;
            if (std::any_of(owners.begin() + begin, owners.begin() + end, [](auto id) { return id != 0; }))
                continue;
            const auto& entity = mesh.entities.get(binding.entity);
            runtime::Position center{};
            for (std::size_t axis = 0; axis < 3; ++axis)
                center[axis] = f32(model + axis * 4) * 0.5F + f32(model + 12 + axis * 4) * 0.5F;
            center = source::rotate(center, entity.angles);
            for (std::size_t axis = 0; axis < 3; ++axis) center[axis] += entity.origin[axis];
            if (!std::all_of(center.begin(), center.end(), [](float v) { return std::isfinite(v); })) continue;
            mesh.entities.set_center(binding.entity, center);
            std::fill(owners.begin() + begin, owners.begin() + end, binding.entity);
            ++mesh.stats.brush_models;
        }
    }
    std::vector<std::uint8_t> visible_face(face_count, 1);
    if (visibility_cluster) {
        std::fill(visible_face.begin(), visible_face.end(), 0);
        for (const auto face : map.visible_faces(*visibility_cluster)) {
            if (face >= face_count) throw std::runtime_error("PVS returned an invalid face index");
            visible_face[face] = 1;
        }
    }
    (void)checked_count(texinfo_data, 72, "texinfo");
    (void)checked_count(texdata_data, 32, "texdata");
    (void)checked_count(dispinfo_data, 176, "displacement info");
    (void)checked_count(dispvert_data, 20, "displacement vertices");
    const auto face_material_names = map.face_materials();
    if (face_material_names.size() != face_count) throw std::runtime_error("BSP face-material table size mismatch");

    std::vector<MeshVertex> source_vertices;
    source_vertices.reserve(vertex_count);
    for (std::uint32_t i = 0; i < vertex_count; ++i) {
        if ((i & 0x3FFU) == 0 && cancellation.stop_requested())
            throw std::runtime_error("BSP geometry build cancelled");
        const auto* entry = vertex_data.data() + static_cast<std::size_t>(i) * 12;
        MeshVertex vertex;
        vertex.position = {f32(entry), f32(entry + 4), f32(entry + 8)};
        for (const auto component : vertex.position)
            if (!std::isfinite(component)) throw std::runtime_error("non-finite coordinate in BSP vertex lump");
        source_vertices.push_back(vertex);
    }

    for (const auto& entity : map.entities()) {
        if (lower(entity.value("classname")) == "worldspawn") {
            mesh.sky.name = entity.value("skyname");
            break;
        }
    }
    mesh.materials.push_back({"__fallback__", {}});
    std::map<std::string, std::uint32_t> material_indices;
    for (const auto& reference : map.materials()) {
        const auto index = static_cast<std::uint32_t>(mesh.materials.size());
        material_indices.emplace(lower(reference.name), index);
        mesh.materials.push_back({reference.name, reference.game_path});
    }
    mesh.stats.source_faces = face_count;
    for (std::uint32_t face_index = 0; face_index < face_count; ++face_index) {
        if ((face_index & 0xFFU) == 0 && cancellation.stop_requested())
            throw std::runtime_error("BSP geometry build cancelled");
        const auto* face = face_data.data() + static_cast<std::size_t>(face_index) * 56;
        const auto owner = owners.empty() ? 0U : owners[face_index];
        // Leaf PVS references world faces. Brush entities have independent visibility.
        if (!owner && (face_index < world_first_face || face_index >= world_face_end || !visible_face[face_index])) {
            ++mesh.stats.skipped_faces;
            continue;
        }
        const auto first_edge = i32(face + 4);
        const auto edge_total = u16(face + 8);
        const auto texinfo = std::bit_cast<std::int16_t>(u16(face + 10));
        const auto dispinfo = std::bit_cast<std::int16_t>(u16(face + 12));
        bool sky = false;
        bool no_light = false;
        if (texinfo >= 0) {
            const auto offset = static_cast<std::size_t>(texinfo) * 72;
            if (offset + 72 > texinfo_data.size())
                throw std::runtime_error("BSP face references a missing texinfo record");
            const auto surface_flags = u32(texinfo_data.data() + offset + 64);
            constexpr std::uint32_t surf_sky2d = 0x0002;
            constexpr std::uint32_t surf_sky = 0x0004;
            constexpr std::uint32_t surf_nodraw = 0x0080;
            constexpr std::uint32_t surf_skip = 0x0200;
            no_light = (surface_flags & 0x0400U) != 0; // SURF_NOLIGHT
            sky = (surface_flags & (surf_sky2d | surf_sky)) != 0;
            if ((surface_flags & (surf_nodraw | surf_skip)) != 0) {
                ++mesh.stats.skipped_faces;
                continue;
            }
        }
        if (owner && (sky || dispinfo >= 0)) { ++mesh.stats.skipped_faces; continue; }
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
        if (sky) {
            auto& positions = mesh.sky.positions;
            if (positions.size() > std::numeric_limits<std::uint32_t>::max() - 3 * (polygon.size() - 2))
                throw std::runtime_error("BSP sky exceeds 32-bit draw limits");
            for (std::size_t i = 2; i < polygon.size(); ++i) {
                positions.push_back(source_vertices[polygon.front()].position);
                positions.push_back(source_vertices[polygon[i - 1]].position);
                positions.push_back(source_vertices[polygon[i]].position);
            }
            ++mesh.sky.face_count;
            ++mesh.stats.skipped_faces; // Excluded from ordinary world geometry.
            continue;
        }
        if (mesh.vertices.size() > std::numeric_limits<std::uint32_t>::max() - polygon.size())
            throw std::runtime_error("BSP mesh exceeds 32-bit vertex index range");

        std::size_t texinfo_offset = 0;
        std::uint32_t texture_width = 1, texture_height = 1;
        if (texinfo >= 0) {
            texinfo_offset = static_cast<std::size_t>(texinfo) * 72;
            if (texinfo_offset + 72 > texinfo_data.size()) throw std::runtime_error("BSP face references a missing texinfo record");
            const auto texdata_id = i32(texinfo_data.data() + texinfo_offset + 68);
            if (texdata_id >= 0) {
                const auto texdata_offset = static_cast<std::size_t>(texdata_id) * 32;
                if (texdata_offset + 32 > texdata_data.size()) throw std::runtime_error("BSP texinfo references a missing texdata record");
                texture_width = u32(texdata_data.data() + texdata_offset + 16);
                texture_height = u32(texdata_data.data() + texdata_offset + 20);
                if (texture_width == 0) texture_width = 1;
                if (texture_height == 0) texture_height = 1;
            }
        }
        std::uint32_t material_index = 0;
        if (!face_material_names[face_index].empty()) {
            const auto found = material_indices.find(lower(face_material_names[face_index]));
            if (found != material_indices.end()) material_index = found->second;
        }
        const auto light_offset = i32(face + 20);
        std::uint32_t lightmap_width = 0, lightmap_height = 0;
        std::int32_t lightmap_mins_s = 0, lightmap_mins_t = 0;
        bool has_lightmap = light_offset >= 0 && face[16] != 255 && !lighting_data.empty() && texinfo >= 0;
        if (has_lightmap) {
            const auto size_s = i32(face + 36);
            const auto size_t = i32(face + 40);
            if (size_s < 0 || size_t < 0) throw std::runtime_error("BSP face has negative lightmap dimensions");
            lightmap_width = static_cast<std::uint32_t>(size_s) + 1;
            lightmap_height = static_cast<std::uint32_t>(size_t) + 1;
            const auto sample_count = static_cast<std::uint64_t>(lightmap_width) * lightmap_height;
            if (sample_count > 16U * 1024U * 1024U) throw std::runtime_error("BSP face lightmap is too large");
            const auto sample_bytes = sample_count * 4;
            if (static_cast<std::uint64_t>(light_offset) > lighting_data.size() ||
                sample_bytes > lighting_data.size() - static_cast<std::size_t>(light_offset))
                throw std::runtime_error("BSP face lightmap samples exceed lighting lump bounds");
            lightmap_mins_s = i32(face + 28);
            lightmap_mins_t = i32(face + 32);
        }
        const bool pack = atlas_limit && has_lightmap && !no_light && dispinfo < 0;
        const auto sample_light = [&](MeshVertex& vertex) {
            std::array<float, 3> result{1.0F, 1.0F, 1.0F};
            if (!has_lightmap) return result;
            const auto* light_vectors = texinfo_data.data() + texinfo_offset + 32;
            const auto* position = vertex.position.data();
            const float s = position[0] * f32(light_vectors) + position[1] * f32(light_vectors + 4) +
                position[2] * f32(light_vectors + 8) + f32(light_vectors + 12) - static_cast<float>(lightmap_mins_s);
            const float t = position[0] * f32(light_vectors + 16) + position[1] * f32(light_vectors + 20) +
                position[2] * f32(light_vectors + 24) + f32(light_vectors + 28) - static_cast<float>(lightmap_mins_t);
            if (!std::isfinite(s) || !std::isfinite(t))
                throw std::runtime_error("BSP face has non-finite lightmap coordinates");
            const float clamped_s = std::clamp(s, 0.0F, static_cast<float>(lightmap_width - 1));
            const float clamped_t = std::clamp(t, 0.0F, static_cast<float>(lightmap_height - 1));
            if (pack) vertex.lightmap_uv = {clamped_s, clamped_t};
            const auto s0 = static_cast<std::uint32_t>(std::floor(clamped_s));
            const auto t0 = static_cast<std::uint32_t>(std::floor(clamped_t));
            const auto s1 = std::min(s0 + 1, lightmap_width - 1);
            const auto t1 = std::min(t0 + 1, lightmap_height - 1);
            const float fs = clamped_s - static_cast<float>(s0);
            const float ft = clamped_t - static_cast<float>(t0);
            const auto read_sample = [&](std::uint32_t x, std::uint32_t y) {
                const auto sample_index = static_cast<std::uint64_t>(y) * lightmap_width + x;
                const auto* color = lighting_data.data() + static_cast<std::size_t>(light_offset) + static_cast<std::size_t>(sample_index * 4);
                return decode_rgbexp32(color);
            };
            const auto c00 = read_sample(s0, t0), c10 = read_sample(s1, t0);
            const auto c01 = read_sample(s0, t1), c11 = read_sample(s1, t1);
            for (std::size_t channel = 0; channel < 3; ++channel) {
                const float top = c00[channel] * (1.0F - fs) + c10[channel] * fs;
                const float bottom = c01[channel] * (1.0F - fs) + c11[channel] * fs;
                result[channel] = std::clamp(top * (1.0F - ft) + bottom * ft, 0.0F, 1.0F);
            }
            return result;
        };
        const auto make_vertex = [&](const std::array<float, 3>& position, float blend_alpha) {
            MeshVertex vertex;
            vertex.position = position;
            vertex.blend_alpha = std::clamp(blend_alpha, 0.0F, 1.0F);
            vertex.light = sample_light(vertex);
            if (texinfo >= 0) {
                const auto* mapping = texinfo_data.data() + texinfo_offset;
                const auto* point = vertex.position.data();
                const float u = point[0] * f32(mapping) + point[1] * f32(mapping + 4) +
                    point[2] * f32(mapping + 8) + f32(mapping + 12);
                const float v = point[0] * f32(mapping + 16) + point[1] * f32(mapping + 20) +
                    point[2] * f32(mapping + 24) + f32(mapping + 28);
                vertex.uv = {u / static_cast<float>(texture_width), v / static_cast<float>(texture_height)};
                if (!std::isfinite(vertex.uv[0]) || !std::isfinite(vertex.uv[1]))
                    throw std::runtime_error("non-finite UV coordinate in BSP texinfo");
            }
            // Texture and lightmap vectors refer to model space.
            if (owner) {
                const auto& entity = mesh.entities.get(owner);
                vertex.position = source::rotate(position, entity.angles);
                for (std::size_t axis = 0; axis < 3; ++axis) {
                    vertex.position[axis] += entity.origin[axis];
                    if (!std::isfinite(vertex.position[axis]))
                        throw std::runtime_error("non-finite transformed brush vertex");
                }
            }
            return vertex;
        };

        if (dispinfo >= 0) {
            if (polygon.size() != 4) throw std::runtime_error("BSP displacement face is not a quad");
            const auto dispinfo_offset = static_cast<std::size_t>(dispinfo) * 176;
            if (dispinfo_offset + 176 > dispinfo_data.size())
                throw std::runtime_error("BSP face references a missing displacement-info record");
            const auto* displacement = dispinfo_data.data() + dispinfo_offset;
            const auto map_face = u16(displacement + 36);
            if (map_face != face_index) throw std::runtime_error("BSP displacement-info points to a different face");
            const auto power = i32(displacement + 20);
            if (power < 2 || power > 4) throw std::runtime_error("BSP displacement power is outside the supported 2..4 range");
            const auto side = (1U << static_cast<unsigned>(power)) + 1U;
            const auto displacement_vertex_count = static_cast<std::uint64_t>(side) * side;
            const auto displacement_vertex_start = i32(displacement + 12);
            if (displacement_vertex_start < 0 ||
                static_cast<std::uint64_t>(displacement_vertex_start) + displacement_vertex_count > dispvert_data.size() / 20)
                throw std::runtime_error("BSP displacement vertices exceed their lump bounds");

            std::array<float, 3> start_position{f32(displacement), f32(displacement + 4), f32(displacement + 8)};
            std::size_t start_corner = 0;
            float nearest_distance_squared = std::numeric_limits<float>::infinity();
            for (std::size_t corner = 0; corner < 4; ++corner) {
                const auto& position = source_vertices[polygon[corner]].position;
                float distance_squared = 0.0F;
                for (std::size_t axis = 0; axis < 3; ++axis) {
                    const float delta = position[axis] - start_position[axis];
                    distance_squared += delta * delta;
                }
                if (distance_squared < nearest_distance_squared) {
                    nearest_distance_squared = distance_squared;
                    start_corner = corner;
                }
            }
            if (nearest_distance_squared > 0.01F)
                throw std::runtime_error("BSP displacement start position is not a face corner");
            std::array<std::array<float, 3>, 4> corners{};
            for (std::size_t corner = 0; corner < corners.size(); ++corner)
                corners[corner] = source_vertices[polygon[(start_corner + corner) % 4]].position;

            if (displacement_vertex_count > std::numeric_limits<std::uint32_t>::max() - mesh.vertices.size())
                throw std::runtime_error("displacement mesh exceeds 32-bit vertex index range");
            const auto triangle_count = static_cast<std::uint64_t>(side - 1) * (side - 1) * 2;
            const auto index_count = triangle_count * 3;
            if (index_count > std::numeric_limits<std::uint32_t>::max() - mesh.indices.size() ||
                triangle_count > std::numeric_limits<std::uint32_t>::max() - mesh.stats.triangles)
                throw std::runtime_error("displacement mesh exceeds 32-bit geometry limits");
            const auto first_vertex = static_cast<std::uint32_t>(mesh.vertices.size());
            const auto first_index = static_cast<std::uint32_t>(mesh.indices.size());
            const float denominator = static_cast<float>(side - 1);
            for (std::uint32_t row = 0; row < side; ++row) {
                const float u = static_cast<float>(row) / denominator;
                for (std::uint32_t column = 0; column < side; ++column) {
                    const float v = static_cast<float>(column) / denominator;
                    std::array<float, 3> position{};
                    const auto* dispvert = dispvert_data.data() +
                        (static_cast<std::size_t>(displacement_vertex_start) + row * side + column) * 20;
                    const std::array<float, 3> disp_vector{f32(dispvert), f32(dispvert + 4), f32(dispvert + 8)};
                    const float distance = f32(dispvert + 12);
                    const float blend_alpha = f32(dispvert + 16);
                    for (std::size_t axis = 0; axis < 3; ++axis) {
                        const float edge_start = corners[0][axis] * (1.0F - u) + corners[1][axis] * u;
                        const float edge_end = corners[3][axis] * (1.0F - u) + corners[2][axis] * u;
                        position[axis] = edge_start * (1.0F - v) + edge_end * v + disp_vector[axis] * distance;
                    }
                    if (!std::isfinite(distance) || !std::isfinite(blend_alpha) ||
                        !std::isfinite(position[0]) || !std::isfinite(position[1]) || !std::isfinite(position[2]))
                        throw std::runtime_error("BSP displacement contains non-finite vertex data");
                    mesh.vertices.push_back(make_vertex(position, blend_alpha));
                }
            }
            for (std::uint32_t row = 0; row + 1 < side; ++row) {
                for (std::uint32_t column = 0; column + 1 < side; ++column) {
                    const auto cell = row * side + column;
                    const auto a = first_vertex + cell;
                    const auto b = a + side;
                    const auto c = a + 1;
                    const auto d = b + 1;
                    if ((cell & 1U) != 0)
                        mesh.indices.insert(mesh.indices.end(), {a, b, c, c, b, d});
                    else
                        mesh.indices.insert(mesh.indices.end(), {a, b, d, a, d, c});
                }
            }
            mesh.faces.push_back({first_index, static_cast<std::uint32_t>(index_count), texinfo, material_index});
            ++mesh.stats.displacement_faces;
            ++mesh.stats.rendered_faces;
            mesh.stats.triangles += static_cast<std::uint32_t>(triangle_count);
            continue;
        }

        if (pack)
            patches.push_back({mesh.vertices.size(), polygon.size(), lightmap_width, lightmap_height,
                               lighting_data.data() + light_offset});
        std::vector<std::uint32_t> polygon_indices;
        polygon_indices.reserve(polygon.size());
        for (const auto source_index : polygon) {
            polygon_indices.push_back(static_cast<std::uint32_t>(mesh.vertices.size()));
            mesh.vertices.push_back(make_vertex(source_vertices[source_index].position, 1.0F));
        }
        if (mesh.indices.size() > std::numeric_limits<std::uint32_t>::max() - (polygon.size() - 2) * 3)
            throw std::runtime_error("triangulated BSP mesh exceeds 32-bit index range");
        const auto first_index = static_cast<std::uint32_t>(mesh.indices.size());
        for (std::size_t corner = 1; corner + 1 < polygon_indices.size(); ++corner) {
            mesh.indices.push_back(polygon_indices[0]);
            mesh.indices.push_back(polygon_indices[corner]);
            mesh.indices.push_back(polygon_indices[corner + 1]);
        }
        const auto index_count = static_cast<std::uint32_t>(mesh.indices.size()) - first_index;
        mesh.faces.push_back({first_index, index_count, texinfo, material_index, owner});
        if (owner) ++mesh.stats.brush_faces;
        ++mesh.stats.rendered_faces;
        mesh.stats.triangles += index_count / 3;
    }
    pack_lightmaps(mesh, patches, atlas_limit, cancellation);
    return mesh;
}

void write_triangle_mesh_obj(const TriangleMesh& mesh, const std::filesystem::path& output_path) {
    if (mesh.vertices.size() > std::numeric_limits<std::uint32_t>::max() ||
        mesh.indices.size() > std::numeric_limits<std::uint32_t>::max())
        throw std::runtime_error("OBJ export exceeds the supported 32-bit mesh range");
    auto material_path = output_path;
    material_path.replace_extension(".mtl");
    std::ofstream output(output_path);
    if (!output) throw std::runtime_error("cannot create OBJ file: " + output_path.string());
    output << "# LibreSource BSP world mesh\nmtllib " << material_path.filename().string()
           << "\no source_bsp\n" << std::setprecision(9);
    for (const auto& vertex : mesh.vertices) {
        output << "v " << vertex.position[0] << ' ' << vertex.position[1] << ' ' << vertex.position[2] << '\n';
        output << "vt " << vertex.uv[0] << ' ' << vertex.uv[1] << '\n';
    }
    const auto material_count = std::max<std::size_t>(mesh.materials.size(), 1);
    for (const auto& face : mesh.faces) {
        const auto end = static_cast<std::uint64_t>(face.first_index) + face.index_count;
        if (end > mesh.indices.size() || face.index_count % 3 != 0)
            throw std::runtime_error("mesh contains an invalid OBJ face range");
        const auto material_index = face.material_index < material_count ? face.material_index : 0U;
        output << "usemtl bsp_material_" << material_index << '\n';
        for (std::uint64_t corner = face.first_index; corner + 2 < end; corner += 3) {
            output << "f";
            for (std::uint64_t vertex = 0; vertex < 3; ++vertex) {
                const auto index = mesh.indices[static_cast<std::size_t>(corner + vertex)];
                if (index >= mesh.vertices.size()) throw std::runtime_error("mesh index exceeds vertex buffer during OBJ export");
                const auto obj_index = static_cast<std::uint64_t>(index) + 1;
                output << ' ' << obj_index << '/' << obj_index;
            }
            output << '\n';
        }
    }
    if (!output) throw std::runtime_error("failed while writing OBJ file: " + output_path.string());

    std::ofstream materials(material_path);
    if (!materials) throw std::runtime_error("cannot create MTL file: " + material_path.string());
    for (std::size_t index = 0; index < material_count; ++index)
        materials << "newmtl bsp_material_" << index << "\nKd 0.8 0.8 0.8\nKa 0.1 0.1 0.1\n\n";
    if (!materials) throw std::runtime_error("failed while writing MTL file: " + material_path.string());
}

} // namespace libresource::bsp
