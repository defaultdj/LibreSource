#include "libresource/bsp/map.hpp"
#include "libresource/bsp/visibility.hpp"

#include <algorithm>
#include <bit>
#include <cctype>
#include <cmath>
#include <fstream>
#include <functional>
#include <limits>
#include <mutex>
#include <locale>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <utility>
#ifdef LIBRESOURCE_HAS_LZMA
#include <lzma.h>
#endif

namespace libresource::bsp {
namespace {
constexpr std::uint32_t kIdentifier = 0x50534256U; // "VBSP" little-endian
constexpr std::size_t kHeaderSize = 4 + 4 + kLumpCount * 16 + 4;

constexpr std::array<std::string_view, kLumpCount> kLumpNames = {
    "Entities", "Planes", "TexData", "Vertices", "Visibility", "Nodes", "TexInfo", "Faces",
    "Lighting", "Occlusion", "Leaves", "FaceIDs", "Edges", "SurfEdges", "Models", "WorldLights",
    "LeafFaces", "LeafBrushes", "Brushes", "BrushSides", "Areas", "AreaPortals", "PropCollision", "PropHulls",
    "PropHullVertices", "PropTriangles", "DispInfo", "OriginalFaces", "PhysDisp", "PhysCollide", "VertexNormals",
    "VertexNormalIndices", "DispLightmapSamplePositions", "DispVerts", "Unused34", "GameLump", "LeafWaterData",
    "Primitives", "PrimitiveVertices", "PrimitiveIndices", "PakFile", "ClipPortalVertices", "Cubemaps",
    "TexDataStringData", "TexDataStringTable", "Overlays", "LeafMinDistToWater", "FaceMacroTextureInfo", "DispTris",
    "PropBlob", "WaterOverlays", "LeafAmbientIndexHDR", "LeafAmbientIndex", "LightingHDR", "WorldLightsHDR",
    "LeafAmbientLightingHDR", "LeafAmbientLighting", "XZipPakFile", "FacesHDR", "MapFlags", "OverlayFades",
    "OverlaySystemLevels", "PhysLevel", "DispMultiblend"
};

constexpr std::array<std::uint32_t, kLumpCount> kRecordSizes = [] {
    std::array<std::uint32_t, kLumpCount> sizes{};
    sizes[1] = 20;  // dplane_t
    sizes[2] = 32;  // dtexdata_t
    sizes[3] = 12;  // dvertex_t
    sizes[5] = 32;  // dnode_t
    sizes[6] = 72;  // dtexinfo_t
    sizes[7] = 56;  // dface_t
    sizes[10] = 32; // dleaf_t (Source BSP v20)
    sizes[12] = 4;  // dedge_t
    sizes[13] = 4;  // dsurfedge_t
    sizes[14] = 48; // dmodel_t
    sizes[11] = 2;  // face ID
    sizes[16] = 2;  // leaf-face index
    sizes[17] = 2;  // leaf-brush index
    sizes[18] = 12; // dbrush_t
    sizes[19] = 8;  // dbrushside_t
    sizes[20] = 8;  // darea_t
    sizes[21] = 12; // dareaportal_t
    sizes[26] = 176; // ddispinfo_t
    sizes[27] = 56;  // original dface_t
    sizes[30] = 12;  // dvertexnormal_t
    sizes[31] = 2;   // vertex normal index
    sizes[36] = 4;   // dleafwaterdata_t
    sizes[38] = 12;  // primitive vertex
    sizes[39] = 2;   // primitive index
    sizes[41] = 12;  // clip portal vertex (Vector)
    sizes[42] = 16;  // dcubemap_t
    sizes[33] = 20;  // CDispVert
    sizes[45] = 352; // doverlay_t
    sizes[48] = 2;   // displacement triangle tags
    return sizes;
}();

class ByteReader {
public:
    explicit ByteReader(const std::vector<std::uint8_t>& bytes) : bytes_(bytes) {}
    [[nodiscard]] std::uint32_t u32() { return integer<std::uint32_t>(); }
    [[nodiscard]] std::int32_t i32() { return static_cast<std::int32_t>(u32()); }
    [[nodiscard]] std::size_t position() const noexcept { return position_; }
private:
    template<class T> T integer() {
        if (sizeof(T) > bytes_.size() - position_) throw std::runtime_error("truncated BSP header");
        std::uint64_t value{};
        for (std::size_t i = 0; i < sizeof(T); ++i)
            value |= static_cast<std::uint64_t>(bytes_[position_++]) << (8U * i);
        return static_cast<T>(value);
    }
    const std::vector<std::uint8_t>& bytes_;
    std::size_t position_{};
};

std::vector<std::uint8_t> load_file(const std::filesystem::path& file) {
    std::ifstream stream(file, std::ios::binary | std::ios::ate);
    if (!stream) throw std::runtime_error("cannot open BSP file: " + file.string());
    const auto end = stream.tellg();
    if (end < 0) throw std::runtime_error("cannot determine BSP size: " + file.string());
    const auto length = static_cast<std::uint64_t>(end);
    if (length > std::numeric_limits<std::size_t>::max()) throw std::runtime_error("BSP file is too large");
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(length));
    stream.seekg(0);
    if (!bytes.empty() && !stream.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())))
        throw std::runtime_error("cannot read BSP file: " + file.string());
    return bytes;
}

#ifdef LIBRESOURCE_HAS_LZMA
std::vector<std::uint8_t> decompress_source_lzma(std::span<const std::uint8_t> input, std::uint32_t expected_size) {
    constexpr std::size_t header_size = 17;
    const auto read_u32 = [](const std::uint8_t* bytes) {
        return static_cast<std::uint32_t>(bytes[0]) |
            (static_cast<std::uint32_t>(bytes[1]) << 8U) |
            (static_cast<std::uint32_t>(bytes[2]) << 16U) |
            (static_cast<std::uint32_t>(bytes[3]) << 24U);
    };
    if (input.size() < header_size || input[0] != 'L' || input[1] != 'Z' || input[2] != 'M' || input[3] != 'A')
        throw std::runtime_error("invalid Source LZMA lump header");
    const auto decoded_size = read_u32(input.data() + 4);
    const auto compressed_size = read_u32(input.data() + 8);
    if (decoded_size != expected_size) throw std::runtime_error("Source LZMA size does not match BSP lump header");
    if (decoded_size > 1024U * 1024U * 1024U) throw std::runtime_error("decompressed BSP lump exceeds 1 GiB safety limit");
    if (compressed_size != input.size() - header_size) throw std::runtime_error("Source LZMA compressed size does not match lump bounds");

    lzma_filter filters[2]{{LZMA_FILTER_LZMA1, nullptr}, {LZMA_VLI_UNKNOWN, nullptr}};
    const auto property_result = lzma_properties_decode(&filters[0], nullptr, input.data() + 12, 5);
    if (property_result != LZMA_OK) throw std::runtime_error("invalid LZMA properties in BSP lump");
    const auto* options = static_cast<const lzma_options_lzma*>(filters[0].options);
    if (options != nullptr && options->dict_size > 256U * 1024U * 1024U) {
        lzma_filters_free(filters, nullptr);
        throw std::runtime_error("BSP LZMA dictionary exceeds 256 MiB safety limit");
    }

    std::vector<std::uint8_t> output(decoded_size);
    std::size_t input_position = header_size;
    std::size_t output_position = 0;
    const auto result = lzma_raw_buffer_decode(filters, nullptr, input.data(), &input_position, input.size(),
                                               output.data(), &output_position, output.size());
    lzma_filters_free(filters, nullptr);
    if (result != LZMA_OK || input_position != input.size() || output_position != output.size())
        throw std::runtime_error("failed to decode Source LZMA BSP lump (liblzma status " + std::to_string(result) + ")");
    return output;
}
#endif

class EntityLexer {
public:
    explicit EntityLexer(std::string_view input) : input_(input) {}
    [[nodiscard]] bool done() { whitespace(); return cursor_ == input_.size(); }
    [[nodiscard]] std::string token() {
        whitespace();
        if (cursor_ == input_.size()) throw std::runtime_error("unexpected end of BSP entity data");
        if (input_[cursor_] == '{' || input_[cursor_] == '}') return std::string(1, input_[cursor_++]);
        if (input_[cursor_++] != '"') throw std::runtime_error("expected quoted BSP entity token");
        std::string result;
        while (cursor_ < input_.size()) {
            const char ch = input_[cursor_++];
            if (ch == '"') return result;
            if (ch == '\\') {
                if (cursor_ == input_.size()) throw std::runtime_error("trailing escape in BSP entity string");
                const char escaped = input_[cursor_++];
                if (escaped == '"' || escaped == '\\') result.push_back(escaped);
                else { result.push_back('\\'); result.push_back(escaped); }
            } else result.push_back(ch);
        }
        throw std::runtime_error("unterminated quoted BSP entity token");
    }
private:
    void whitespace() {
        while (cursor_ < input_.size()) {
            if (std::isspace(static_cast<unsigned char>(input_[cursor_]))) { ++cursor_; continue; }
            if (input_[cursor_] == '/' && cursor_ + 1 < input_.size() && input_[cursor_ + 1] == '/') {
                cursor_ += 2;
                while (cursor_ < input_.size() && input_[cursor_] != '\n') ++cursor_;
                continue;
            }
            break;
        }
    }
    std::string_view input_;
    std::size_t cursor_{};
};

std::vector<Entity> parse_entities(std::string_view text) {
    EntityLexer lexer(text);
    std::vector<Entity> entities;
    while (!lexer.done()) {
        if (lexer.token() != "{") throw std::runtime_error("expected entity opening brace in BSP");
        Entity entity;
        while (true) {
            const auto key = lexer.token();
            if (key == "}") break;
            if (key == "{") throw std::runtime_error("unexpected nested entity brace in BSP");
            const auto value = lexer.token();
            if (value == "{" || value == "}") throw std::runtime_error("expected entity property value in BSP");
            if (key.size() > 2 && (key[0] == 'O' || key[0] == 'o') && (key[1] == 'N' || key[1] == 'n'))
                entity.outputs.emplace_back(key, value);
            entity.properties[key] = value;
        }
        entities.push_back(std::move(entity));
    }
    return entities;
}
} // namespace

std::string Entity::value(const std::string& key) const {
    const auto found = properties.find(key);
    return found == properties.end() ? std::string{} : found->second;
}

struct Map::CollisionIndex {
    struct Plane { std::array<float, 3> normal{}; float distance{}; };
    struct Bounds { std::array<float, 3> mins{}; std::array<float, 3> maxs{}; };
    struct Brush { std::uint32_t source_index{}; std::uint32_t contents{}; Bounds bounds; std::vector<Plane> planes; };
    struct Node {
        Bounds bounds;
        std::size_t left{std::numeric_limits<std::size_t>::max()};
        std::size_t right{std::numeric_limits<std::size_t>::max()};
        std::size_t first{};
        std::size_t count{};
    };
    std::once_flag initialized;
    std::vector<Brush> brushes;
    std::vector<std::size_t> order;
    std::vector<Node> nodes;
};

std::vector<PlayerSpawnPoint> Map::player_spawn_points() const {
    constexpr std::array<std::string_view, 8> supported_classnames{
        "info_player_start", "info_player_deathmatch", "info_player_teamspawn",
        "info_player_combine", "info_player_rebel", "info_player_coop",
        "info_player_terrorist", "info_player_counterterrorist"
    };
    std::vector<PlayerSpawnPoint> result;
    for (const auto& entity : entities_) {
        auto classname = entity.value("classname");
        std::transform(classname.begin(), classname.end(), classname.begin(),
                       [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        if (std::find(supported_classnames.begin(), supported_classnames.end(), classname) ==
            supported_classnames.end()) continue;

        std::array<float, 3> origin{};
        std::istringstream origin_stream(entity.value("origin"));
        origin_stream.imbue(std::locale::classic());
        if (!(origin_stream >> origin[0] >> origin[1] >> origin[2]) ||
            !std::all_of(origin.begin(), origin.end(), [](float value) { return std::isfinite(value); }))
            continue;

        float yaw = 0.0F;
        const auto angles = entity.value("angles");
        if (!angles.empty()) {
            std::array<float, 3> parsed_angles{};
            std::istringstream angles_stream(angles);
            angles_stream.imbue(std::locale::classic());
            if (!(angles_stream >> parsed_angles[0] >> parsed_angles[1] >> parsed_angles[2])) continue;
            yaw = parsed_angles[1];
        } else {
            const auto angle = entity.value("angle");
            if (!angle.empty()) {
                std::istringstream angle_stream(angle);
                angle_stream.imbue(std::locale::classic());
                if (!(angle_stream >> yaw)) continue;
            }
        }
        if (!std::isfinite(yaw)) continue;
        result.push_back({origin, yaw, std::move(classname)});
    }
    return result;
}

void Map::prepare_collision_index(std::stop_token cancellation) const {
    if (!collision_index_) return;
    const auto index = collision_index_;
    const auto cancelled = [&] {
        if (cancellation.stop_requested()) throw std::runtime_error("BSP collision index preparation cancelled");
    };
    std::call_once(index->initialized, [this, index, &cancelled] {
        index->brushes.clear();
        index->order.clear();
        index->nodes.clear();
        cancelled();
        const auto planes = lump_bytes(1);
        const auto nodes = lump_bytes(5);
        const auto leaves = lump_bytes(10);
        const auto leaf_brushes = lump_bytes(17);
        const auto brushes = lump_bytes(18);
        const auto sides = lump_bytes(19);
        const auto models = lump_bytes(14);
        if (planes.empty() || brushes.empty() || sides.empty()) return;
        if (planes.size() % 20 != 0 || brushes.size() % 12 != 0 || sides.size() % 8 != 0)
            throw std::runtime_error("malformed BSP collision lump size");
        const auto u16 = [](std::span<const std::uint8_t> data, std::size_t offset) {
            if (offset > data.size() || data.size() - offset < 2) throw std::runtime_error("truncated BSP collision record");
            return static_cast<std::uint16_t>(data[offset] | (static_cast<std::uint16_t>(data[offset + 1]) << 8U));
        };
        const auto u32 = [](std::span<const std::uint8_t> data, std::size_t offset) {
            if (offset > data.size() || data.size() - offset < 4) throw std::runtime_error("truncated BSP collision record");
            return static_cast<std::uint32_t>(data[offset]) | (static_cast<std::uint32_t>(data[offset + 1]) << 8U) |
                (static_cast<std::uint32_t>(data[offset + 2]) << 16U) | (static_cast<std::uint32_t>(data[offset + 3]) << 24U);
        };
        const auto i16 = [&](std::span<const std::uint8_t> data, std::size_t offset) {
            return std::bit_cast<std::int16_t>(u16(data, offset));
        };
        const auto i32 = [&](std::span<const std::uint8_t> data, std::size_t offset) {
            return std::bit_cast<std::int32_t>(u32(data, offset));
        };
        const auto f32 = [&](std::span<const std::uint8_t> data, std::size_t offset) {
            return std::bit_cast<float>(u32(data, offset));
        };
        const auto brush_count = brushes.size() / 12;
        const auto plane_count = planes.size() / 20;
        const auto side_count = sides.size() / 8;
        std::vector<bool> world_brush(brush_count, true);
        std::vector<CollisionIndex::Bounds> leaf_bounds(brush_count);
        std::vector<bool> has_leaf_bounds(brush_count, false);
        const bool has_world_tree = models.size() >= 48 && models.size() % 48 == 0 &&
            nodes.size() % 32 == 0 && leaves.size() % 32 == 0 && leaf_brushes.size() % 2 == 0;
        if (has_world_tree) {
            std::fill(world_brush.begin(), world_brush.end(), false);
            const auto root = i32(models, 36); // The first dmodel_t is the world model.
            std::vector<std::int32_t> pending{root};
            std::vector<bool> visited_nodes(nodes.size() / 32, false);
            while (!pending.empty()) {
                cancelled();
                const auto child = pending.back();
                pending.pop_back();
                if (child < 0) {
                    const auto leaf_index = static_cast<std::uint64_t>(-static_cast<std::int64_t>(child) - 1);
                    if (leaf_index >= leaves.size() / 32) throw std::runtime_error("world BSP tree references an invalid leaf");
                    const auto leaf_offset = static_cast<std::size_t>(leaf_index) * 32;
                    const auto first = u16(leaves, leaf_offset + 24);
                    const auto count = u16(leaves, leaf_offset + 26);
                    if (static_cast<std::size_t>(first) + count > leaf_brushes.size() / 2)
                        throw std::runtime_error("BSP leaf references brushes outside the leaf-brush lump");
                    for (std::size_t i = 0; i < count; ++i) {
                        const auto brush_index = u16(leaf_brushes, (static_cast<std::size_t>(first) + i) * 2);
                        if (brush_index >= brush_count) throw std::runtime_error("BSP leaf references an invalid brush");
                        world_brush[brush_index] = true;
                        auto& bounds = leaf_bounds[brush_index];
                        const auto minmax_offset = leaf_offset + 8;
                        for (std::size_t axis = 0; axis < 3; ++axis) {
                            const float low = static_cast<float>(i16(leaves, minmax_offset + axis * 2));
                            const float high = static_cast<float>(i16(leaves, minmax_offset + 6 + axis * 2));
                            if (!has_leaf_bounds[brush_index]) {
                                bounds.mins[axis] = low;
                                bounds.maxs[axis] = high;
                            } else {
                                bounds.mins[axis] = std::min(bounds.mins[axis], low);
                                bounds.maxs[axis] = std::max(bounds.maxs[axis], high);
                            }
                        }
                        has_leaf_bounds[brush_index] = true;
                    }
                } else {
                    const auto node_index = static_cast<std::size_t>(child);
                    if (node_index >= nodes.size() / 32) throw std::runtime_error("world BSP tree references an invalid node");
                    if (visited_nodes[node_index]) continue;
                    visited_nodes[node_index] = true;
                    const auto node_offset = node_index * 32;
                    pending.push_back(i32(nodes, node_offset + 8));
                    pending.push_back(i32(nodes, node_offset + 4));
                }
            }
        }

        const float infinity = std::numeric_limits<float>::infinity();
        for (std::size_t brush_index = 0; brush_index < brush_count; ++brush_index) {
            if (!world_brush[brush_index]) continue;
            if ((brush_index & 255U) == 0) cancelled();
            const auto brush_offset = brush_index * 12;
            CollisionIndex::Brush brush;
            brush.source_index = static_cast<std::uint32_t>(brush_index);
            brush.contents = u32(brushes, brush_offset + 8);
            const auto first_side = i32(brushes, brush_offset);
            const auto side_total = i32(brushes, brush_offset + 4);
            if (first_side < 0 || side_total < 4 ||
                static_cast<std::uint64_t>(first_side) + static_cast<std::uint64_t>(side_total) > side_count)
                throw std::runtime_error("BSP brush references sides outside the brush-side lump");
            brush.planes.reserve(static_cast<std::size_t>(side_total));
            for (std::int32_t i = 0; i < side_total; ++i) {
                const auto side_offset = (static_cast<std::size_t>(first_side) + static_cast<std::size_t>(i)) * 8;
                const auto plane_index = u16(sides, side_offset);
                if (plane_index >= plane_count) throw std::runtime_error("BSP brush side references an invalid plane");
                const auto plane_offset = static_cast<std::size_t>(plane_index) * 20;
                CollisionIndex::Plane plane{{f32(planes, plane_offset), f32(planes, plane_offset + 4),
                                             f32(planes, plane_offset + 8)}, f32(planes, plane_offset + 12)};
                const auto normal_length = std::hypot(plane.normal[0], plane.normal[1], plane.normal[2]);
                if (!std::all_of(plane.normal.begin(), plane.normal.end(), [](float v) { return std::isfinite(v); }) ||
                    !std::isfinite(plane.distance) || normal_length < 1.0e-6F)
                    throw std::runtime_error("BSP collision plane is invalid");
                brush.planes.push_back(plane);
            }

            brush.bounds.mins.fill(infinity);
            brush.bounds.maxs.fill(-infinity);
            for (std::size_t a = 0; a < brush.planes.size(); ++a) {
                for (std::size_t b = a + 1; b < brush.planes.size(); ++b) {
                    for (std::size_t c = b + 1; c < brush.planes.size(); ++c) {
                        const auto& p = brush.planes[a];
                        const auto& q = brush.planes[b];
                        const auto& r = brush.planes[c];
                        const std::array<double, 3> q_cross_r{
                            q.normal[1] * r.normal[2] - q.normal[2] * r.normal[1],
                            q.normal[2] * r.normal[0] - q.normal[0] * r.normal[2],
                            q.normal[0] * r.normal[1] - q.normal[1] * r.normal[0]};
                        const double determinant = p.normal[0] * q_cross_r[0] + p.normal[1] * q_cross_r[1] + p.normal[2] * q_cross_r[2];
                        if (std::abs(determinant) < 1.0e-7) continue;
                        const std::array<double, 3> r_cross_p{
                            r.normal[1] * p.normal[2] - r.normal[2] * p.normal[1],
                            r.normal[2] * p.normal[0] - r.normal[0] * p.normal[2],
                            r.normal[0] * p.normal[1] - r.normal[1] * p.normal[0]};
                        const std::array<double, 3> p_cross_q{
                            p.normal[1] * q.normal[2] - p.normal[2] * q.normal[1],
                            p.normal[2] * q.normal[0] - p.normal[0] * q.normal[2],
                            p.normal[0] * q.normal[1] - p.normal[1] * q.normal[0]};
                        std::array<double, 3> point{};
                        for (std::size_t axis = 0; axis < 3; ++axis)
                            point[axis] = (p.distance * q_cross_r[axis] + q.distance * r_cross_p[axis] +
                                           r.distance * p_cross_q[axis]) / determinant;
                        bool inside = true;
                        for (const auto& side : brush.planes) {
                            const double signed_distance = side.normal[0] * point[0] + side.normal[1] * point[1] +
                                                           side.normal[2] * point[2] - side.distance;
                            if (signed_distance > 0.1) { inside = false; break; }
                        }
                        if (!inside) continue;
                        for (std::size_t axis = 0; axis < 3; ++axis) {
                            brush.bounds.mins[axis] = std::min(brush.bounds.mins[axis], static_cast<float>(point[axis]));
                            brush.bounds.maxs[axis] = std::max(brush.bounds.maxs[axis], static_cast<float>(point[axis]));
                        }
                    }
                }
            }
            if (!std::isfinite(brush.bounds.mins[0])) {
                if (has_leaf_bounds[brush_index]) brush.bounds = leaf_bounds[brush_index];
                else {
                    brush.bounds.mins.fill(-32768.0F);
                    brush.bounds.maxs.fill(32768.0F);
                }
            } else {
                for (std::size_t axis = 0; axis < 3; ++axis) {
                    brush.bounds.mins[axis] -= 0.5F;
                    brush.bounds.maxs[axis] += 0.5F;
                }
            }
            index->brushes.push_back(std::move(brush));
        }
        if (index->brushes.empty()) return;
        index->order.resize(index->brushes.size());
        for (std::size_t i = 0; i < index->order.size(); ++i) index->order[i] = i;
        std::function<std::size_t(std::size_t, std::size_t)> build_node = [&](std::size_t begin, std::size_t end) {
            const auto node_index = index->nodes.size();
            index->nodes.emplace_back();
            auto& node = index->nodes.back();
            node.bounds.mins.fill(infinity);
            node.bounds.maxs.fill(-infinity);
            for (std::size_t i = begin; i < end; ++i) {
                const auto& bounds = index->brushes[index->order[i]].bounds;
                for (std::size_t axis = 0; axis < 3; ++axis) {
                    node.bounds.mins[axis] = std::min(node.bounds.mins[axis], bounds.mins[axis]);
                    node.bounds.maxs[axis] = std::max(node.bounds.maxs[axis], bounds.maxs[axis]);
                }
            }
            if (end - begin <= 8) {
                node.first = begin;
                node.count = end - begin;
                return node_index;
            }
            std::size_t axis = 0;
            for (std::size_t a = 1; a < 3; ++a)
                if (node.bounds.maxs[a] - node.bounds.mins[a] > node.bounds.maxs[axis] - node.bounds.mins[axis]) axis = a;
            const auto middle = begin + (end - begin) / 2;
            std::nth_element(index->order.begin() + static_cast<std::ptrdiff_t>(begin),
                             index->order.begin() + static_cast<std::ptrdiff_t>(middle),
                             index->order.begin() + static_cast<std::ptrdiff_t>(end),
                [&](std::size_t lhs, std::size_t rhs) {
                    return index->brushes[lhs].bounds.mins[axis] + index->brushes[lhs].bounds.maxs[axis] <
                           index->brushes[rhs].bounds.mins[axis] + index->brushes[rhs].bounds.maxs[axis];
                });
            const auto left = build_node(begin, middle);
            const auto right = build_node(middle, end);
            index->nodes[node_index].left = left;
            index->nodes[node_index].right = right;
            return node_index;
        };
        (void)build_node(0, index->order.size());
    });
}

TraceResult Map::trace_hull(const std::array<float, 3>& start, const std::array<float, 3>& end,
                            const std::array<float, 3>& mins, const std::array<float, 3>& maxs,
                            std::uint32_t contents_mask, float collision_epsilon) const {
    const auto finite_vector = [](const auto& value) {
        return std::all_of(value.begin(), value.end(), [](float component) { return std::isfinite(component); });
    };
    if (!finite_vector(start) || !finite_vector(end) || !finite_vector(mins) || !finite_vector(maxs) ||
        !std::isfinite(collision_epsilon) || collision_epsilon < 0.0F)
        throw std::invalid_argument("BSP hull trace requires finite coordinates and a non-negative epsilon");
    for (std::size_t axis = 0; axis < 3; ++axis)
        if (mins[axis] > maxs[axis]) throw std::invalid_argument("BSP hull trace mins must not exceed maxs");

    TraceResult result;
    result.end_position = end;
    if (!collision_index_) return result;
    prepare_collision_index();
    const auto& index = *collision_index_;
    if (index.nodes.empty()) return result;

    const float epsilon = collision_epsilon;
    CollisionIndex::Bounds swept_bounds;
    for (std::size_t axis = 0; axis < 3; ++axis) {
        swept_bounds.mins[axis] = std::min(start[axis], end[axis]) + mins[axis] - epsilon;
        swept_bounds.maxs[axis] = std::max(start[axis], end[axis]) + maxs[axis] + epsilon;
    }
    const auto overlaps = [](const CollisionIndex::Bounds& a, const CollisionIndex::Bounds& b) {
        for (std::size_t axis = 0; axis < 3; ++axis)
            if (a.maxs[axis] < b.mins[axis] || a.mins[axis] > b.maxs[axis]) return false;
        return true;
    };
    std::vector<std::size_t> candidates;
    std::vector<std::size_t> pending{0};
    while (!pending.empty()) {
        const auto node_index = pending.back();
        pending.pop_back();
        const auto& node = index.nodes[node_index];
        if (!overlaps(node.bounds, swept_bounds)) continue;
        if (node.count != 0) {
            for (std::size_t i = 0; i < node.count; ++i) candidates.push_back(index.order[node.first + i]);
        } else {
            pending.push_back(node.left);
            pending.push_back(node.right);
        }
    }

    for (const auto brush_index : candidates) {
        const auto& brush = index.brushes[brush_index];
        if ((brush.contents & contents_mask) == 0) continue;
        float enter_fraction = 0.0F;
        float leave_fraction = 1.0F;
        std::array<float, 3> enter_normal{};
        bool start_inside = true;
        bool entered = false;
        bool rejected = false;
        for (const auto& plane : brush.planes) {
            float hull_min_projection = 0.0F;
            for (std::size_t axis = 0; axis < 3; ++axis)
                hull_min_projection += plane.normal[axis] * (plane.normal[axis] >= 0.0F ? mins[axis] : maxs[axis]);
            const float expanded_distance = plane.distance - hull_min_projection;
            const float start_distance = plane.normal[0] * start[0] + plane.normal[1] * start[1] +
                                         plane.normal[2] * start[2] - expanded_distance;
            const float end_distance = plane.normal[0] * end[0] + plane.normal[1] * end[1] +
                                       plane.normal[2] * end[2] - expanded_distance;
            if (start_distance >= -epsilon) start_inside = false;
            if (start_distance > epsilon && end_distance > epsilon) {
                rejected = true;
                break;
            }
            if (start_distance >= -epsilon && end_distance < start_distance) {
                const float fraction = std::max(0.0F, start_distance / (start_distance - end_distance));
                if (!entered || fraction > enter_fraction) {
                    enter_fraction = fraction;
                    enter_normal = plane.normal;
                }
                entered = true;
            } else if (end_distance >= -epsilon && start_distance < end_distance) {
                const float fraction = start_distance / (start_distance - end_distance);
                leave_fraction = std::min(leave_fraction, fraction);
            }
        }
        if (rejected) continue;
        if (start_inside) {
            result.hit = true;
            result.start_solid = true;
            result.fraction = 0.0F;
            result.end_position = start;
            result.contents = brush.contents;
            result.brush_index = brush.source_index;
            return result;
        }
        if (entered && enter_fraction <= leave_fraction && enter_fraction < result.fraction) {
            result.hit = true;
            result.fraction = std::clamp(enter_fraction, 0.0F, 1.0F);
            result.plane_normal = enter_normal;
            result.contents = brush.contents;
            result.brush_index = brush.source_index;
        }
    }

    if (result.hit && !result.start_solid)
        for (std::size_t axis = 0; axis < 3; ++axis)
            result.end_position[axis] = start[axis] + (end[axis] - start[axis]) * result.fraction;
    return result;
}

std::span<const std::uint8_t> Map::lump_bytes(std::size_t index) const {
    if (index >= lumps_.size()) throw std::out_of_range("BSP lump index is out of range");
    const auto& lump = lumps_[index];
    if (lump.four_cc != 0) {
#ifdef LIBRESOURCE_HAS_LZMA
        return decoded_lumps_[index];
#else
        throw std::runtime_error("compressed BSP lump requires a build with liblzma: " + lump.name);
#endif
    }
    if (lump.length == 0) return {};
    return {file_bytes_.data() + lump.offset, lump.length};
}

std::vector<std::string> Map::face_materials() const {
    const auto texdata = lump_bytes(2);
    const auto texinfo = lump_bytes(6);
    const auto faces = lump_bytes(7);
    const auto string_data = lump_bytes(43);
    const auto string_table = lump_bytes(44);
    if (texdata.size() % 32 != 0 || texinfo.size() % 72 != 0 || faces.size() % 56 != 0 || string_table.size() % 4 != 0)
        throw std::runtime_error("malformed BSP material-related lump size");
    const auto read_u16 = [](const std::uint8_t* p) {
        return static_cast<std::uint16_t>(p[0] | (static_cast<std::uint16_t>(p[1]) << 8U));
    };
    const auto read_u32 = [](const std::uint8_t* p) {
        return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8U) |
            (static_cast<std::uint32_t>(p[2]) << 16U) | (static_cast<std::uint32_t>(p[3]) << 24U);
    };
    const auto read_i32 = [&](const std::uint8_t* p) { return std::bit_cast<std::int32_t>(read_u32(p)); };
    const auto read_i16 = [&](const std::uint8_t* p) { return std::bit_cast<std::int16_t>(read_u16(p)); };
    const auto face_count = faces.size() / 56;
    std::vector<std::string> result(face_count);
    for (std::size_t face_index = 0; face_index < face_count; ++face_index) {
        const auto* face = faces.data() + face_index * 56;
        const auto texinfo_id = read_i16(face + 10);
        if (texinfo_id < 0) continue;
        const auto texinfo_offset = static_cast<std::size_t>(texinfo_id) * 72;
        if (texinfo_offset + 72 > texinfo.size()) throw std::runtime_error("BSP face references a missing texinfo record");
        const auto texdata_id = read_i32(texinfo.data() + texinfo_offset + 68);
        if (texdata_id < 0) continue;
        const auto texdata_offset = static_cast<std::size_t>(texdata_id) * 32;
        if (texdata_offset + 32 > texdata.size()) throw std::runtime_error("BSP texinfo references a missing texdata record");
        const auto string_id = read_i32(texdata.data() + texdata_offset + 12);
        if (string_id < 0) throw std::runtime_error("BSP texdata has a negative string-table index");
        const auto string_offset = static_cast<std::size_t>(string_id) * 4;
        if (string_offset + 4 > string_table.size()) throw std::runtime_error("BSP texdata references a missing string-table entry");
        const auto name_offset = read_i32(string_table.data() + string_offset);
        if (name_offset < 0 || static_cast<std::size_t>(name_offset) >= string_data.size())
            throw std::runtime_error("BSP material string offset is outside string data");
        const auto begin = string_data.begin() + name_offset;
        const auto end = std::find(begin, string_data.end(), 0);
        if (end == string_data.end()) throw std::runtime_error("unterminated BSP material name");
        std::string name(begin, end);
        std::replace(name.begin(), name.end(), '\\', '/');
        if (name.starts_with("materials/")) name.erase(0, 10);
        if (name.ends_with(".vmt")) name.resize(name.size() - 4);
        if (name.empty() || name.front() == '/' || name.find(':') != std::string::npos)
            throw std::runtime_error("invalid BSP material name");
        std::size_t path_cursor = 0;
        while (path_cursor <= name.size()) {
            const auto separator = name.find('/', path_cursor);
            if (name.substr(path_cursor, separator == std::string::npos ? name.size() - path_cursor : separator - path_cursor) == "..")
                throw std::runtime_error("BSP material name contains parent traversal");
            if (separator == std::string::npos) break;
            path_cursor = separator + 1;
        }
        result[face_index] = std::move(name);
    }
    return result;
}

std::vector<MaterialReference> Map::materials() const {
    std::map<std::string, MaterialReference> references;
    for (auto name : face_materials()) {
        if (name.empty()) continue;
        std::string key = name;
        std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        auto [it, inserted] = references.try_emplace(key, MaterialReference{name, "materials/" + name + ".vmt", 0});
        (void)inserted;
        ++it->second.face_count;
    }
    std::vector<MaterialReference> result;
    result.reserve(references.size());
    for (auto& [key, reference] : references) { (void)key; result.push_back(std::move(reference)); }
    return result;
}

const char* static_prop_status_name(StaticPropStatus status) noexcept {
    switch (status) {
    case StaticPropStatus::parsed: return "parsed";
    case StaticPropStatus::no_game_lump: return "no_game_lump";
    case StaticPropStatus::no_static_props_entry: return "no_static_props_entry";
    case StaticPropStatus::empty_static_props: return "empty_static_props";
    case StaticPropStatus::unsupported_version: return "unsupported_version";
    case StaticPropStatus::unsupported_compression: return "unsupported_compression";
    case StaticPropStatus::unsupported_record_layout: return "unsupported_record_layout";
    case StaticPropStatus::invalid_directory: return "invalid_directory";
    case StaticPropStatus::invalid_dictionary: return "invalid_dictionary";
    case StaticPropStatus::invalid_leaf_data: return "invalid_leaf_data";
    case StaticPropStatus::invalid_records: return "invalid_records";
    case StaticPropStatus::invalid_model_references: return "invalid_model_references";
    case StaticPropStatus::decode_failure: break;
    }
    return "decode_failure";
}

namespace {
std::string hex_value(std::uint64_t value, int nibble_width) {
    static constexpr char kDigits[] = "0123456789abcdef";
    std::string text = "0x";
    for (int nibble = nibble_width - 1; nibble >= 0; --nibble)
        text.push_back(kDigits[(value >> (nibble * 4)) & 0xFU]);
    return text;
}

// Game-lump IDs are stored as little-endian integers whose value equals the
// conventional multi-character fourCC, e.g. GCC/MSVC 'sprp' == 0x73707270
// (physical file bytes 70 72 70 73).
std::string game_lump_logical_id(std::uint32_t numeric_id) {
    std::string id;
    for (unsigned shift : {24U, 16U, 8U, 0U}) {
        const auto ch = static_cast<char>((numeric_id >> shift) & 0xFFU);
        id.push_back(std::isprint(static_cast<unsigned char>(ch)) ? ch : '.');
    }
    return id;
}

// Thrown for structural static-prop failures; the inspection status and message
// are recorded before the exception leaves the parser.
struct StaticPropParseError : std::runtime_error {
    StaticPropStatus status;
    StaticPropParseError(StaticPropStatus status_in, const std::string& message)
        : std::runtime_error(message), status(status_in) {}
};
} // namespace

std::string StaticPropInspection::describe() const {
    std::ostringstream out;
    out << "[BSP] Game lump entries: " << game_lump_entry_count << '\n';
    for (const auto& entry : game_lump_entries) {
        out << "[GameLump] id=" << entry.logical_id
            << " numeric=" << hex_value(entry.numeric_id, 8)
            << " flags=" << hex_value(entry.flags, 4)
            << " version=" << entry.version
            << " offset=" << entry.file_offset
            << " length=" << entry.file_length;
        if (!entry.offset_in_bounds) out << " [offset out of file bounds]";
        out << '\n';
    }
    out << "[StaticProps] Status: " << static_prop_status_name(status) << '\n';
    if (!message.empty()) out << "[StaticProps] Detail: " << message << '\n';
    if (static_props_entry_found) {
        out << "[StaticProps] Flags: " << hex_value(static_props_flags, 4) << '\n'
            << "[StaticProps] Version: " << static_props_version << '\n'
            << "[StaticProps] Record stride: " << record_stride << '\n'
            << "[StaticProps] Dictionary entries: " << dictionary_entries << '\n'
            << "[StaticProps] Leaf references: " << leaf_references << '\n'
            << "[StaticProps] Declared instances: " << declared_instances << '\n'
            << "[StaticProps] Parsed instances: " << parsed_instances << '\n'
            << "[StaticProps] Rejected instances: " << rejected_instances << '\n';
    }
    return out.str();
}

std::vector<StaticPropInstance> Map::static_props(std::optional<std::uint32_t> visibility_cluster,
                                                  StaticPropInspection* inspection) const {
    StaticPropInspection scratch;
    StaticPropInspection& info = inspection ? *inspection : scratch;
    info = StaticPropInspection{};
    bool status_recorded = false;
    const auto fail = [&](StaticPropStatus status, const std::string& message) {
        info.status = status;
        info.message = message;
        status_recorded = true;
        return StaticPropParseError(status, message);
    };
    std::vector<StaticPropInstance> result;
    try {
        const auto directory = lump_bytes(35);
        if (directory.empty()) {
            info.status = StaticPropStatus::no_game_lump;
            info.message = "BSP contains no Game Lump";
            status_recorded = true;
            return {};
        }
        info.game_lump_present = true;
        const auto read_u16 = [](std::span<const std::uint8_t> bytes, std::size_t offset, const char* context) {
            if (offset > bytes.size() || bytes.size() - offset < 2) throw std::runtime_error(std::string("truncated ") + context);
            return static_cast<std::uint16_t>(bytes[offset] | (static_cast<std::uint16_t>(bytes[offset + 1]) << 8U));
        };
        const auto read_u32 = [](std::span<const std::uint8_t> bytes, std::size_t offset, const char* context) {
            if (offset > bytes.size() || bytes.size() - offset < 4) throw std::runtime_error(std::string("truncated ") + context);
            return static_cast<std::uint32_t>(bytes[offset]) |
                (static_cast<std::uint32_t>(bytes[offset + 1]) << 8U) |
                (static_cast<std::uint32_t>(bytes[offset + 2]) << 16U) |
                (static_cast<std::uint32_t>(bytes[offset + 3]) << 24U);
        };
        const auto read_float = [](std::span<const std::uint8_t> bytes, std::size_t offset, const char* context) {
            if (offset > bytes.size() || bytes.size() - offset < 4) throw std::runtime_error(std::string("truncated ") + context);
            const auto bits = static_cast<std::uint32_t>(bytes[offset]) |
                (static_cast<std::uint32_t>(bytes[offset + 1]) << 8U) |
                (static_cast<std::uint32_t>(bytes[offset + 2]) << 16U) |
                (static_cast<std::uint32_t>(bytes[offset + 3]) << 24U);
            return std::bit_cast<float>(bits);
        };
        // 'sprp' as the conventional multi-character fourCC value.
        constexpr std::uint32_t kStaticPropsId =
            (static_cast<std::uint32_t>('s') << 24U) | (static_cast<std::uint32_t>('p') << 16U) |
            (static_cast<std::uint32_t>('r') << 8U) | static_cast<std::uint32_t>('p');
        if (directory.size() < 4)
            throw fail(StaticPropStatus::invalid_directory, "truncated BSP game-lump directory");
        const auto game_lump_count = read_u32(directory, 0, "BSP game-lump count");
        if (game_lump_count > (directory.size() - 4) / 16)
            throw fail(StaticPropStatus::invalid_directory, "BSP game-lump directory exceeds its lump bounds");
        info.game_lump_entry_count = game_lump_count;
        std::optional<std::size_t> sprp_entry_index;
        for (std::uint32_t lump_index = 0; lump_index < game_lump_count; ++lump_index) {
            const auto entry = 4 + static_cast<std::size_t>(lump_index) * 16;
            const auto id = read_u32(directory, entry, "BSP game-lump entry");
            GameLumpEntryInfo entry_info;
            entry_info.logical_id = game_lump_logical_id(id);
            entry_info.numeric_id = id;
            entry_info.flags = read_u16(directory, entry + 4, "BSP game-lump entry");
            entry_info.version = read_u16(directory, entry + 6, "BSP game-lump entry");
            entry_info.file_offset = read_u32(directory, entry + 8, "BSP game-lump entry");
            entry_info.file_length = read_u32(directory, entry + 12, "BSP game-lump entry");
            entry_info.offset_in_bounds =
                static_cast<std::uint64_t>(entry_info.file_offset) + entry_info.file_length <= file_bytes_.size();
            info.game_lump_entries.push_back(entry_info);
            if (id == kStaticPropsId && !sprp_entry_index) sprp_entry_index = info.game_lump_entries.size() - 1;
        }
        if (!sprp_entry_index) {
            info.status = StaticPropStatus::no_static_props_entry;
            info.message = "Game Lump contains no sprp static-prop entry (" +
                std::to_string(game_lump_count) + " entr" + (game_lump_count == 1 ? "y" : "ies") + " found)";
            status_recorded = true;
            return {};
        }
        const auto& sprp = info.game_lump_entries[*sprp_entry_index];
        info.static_props_entry_found = true;
        info.static_props_flags = sprp.flags;
        info.static_props_version = sprp.version;
        if (sprp.flags != 0)
            throw fail(StaticPropStatus::unsupported_compression,
                       "compressed or flagged static-prop game lump is unsupported (flags=" +
                           hex_value(sprp.flags, 4) + ")");
        if (!sprp.offset_in_bounds)
            throw fail(StaticPropStatus::invalid_directory,
                       "static-prop payload (offset " + std::to_string(sprp.file_offset) + ", length " +
                           std::to_string(sprp.file_length) + ") exceeds file bounds");
        const auto data = std::span<const std::uint8_t>(file_bytes_).subspan(sprp.file_offset, sprp.file_length);
        std::uint32_t record_size = 0;
        switch (sprp.version) {
        case 4: record_size = 56; break;
        case 5: record_size = 60; break;
        case 6: record_size = 64; break;
        case 10: record_size = 72; break;
        default: break;
        }
        if (record_size == 0)
            throw fail(StaticPropStatus::unsupported_version,
                       "unsupported static-prop game-lump version " + std::to_string(sprp.version) +
                           " (supported: 4, 5, 6, 10)");
        info.record_stride = record_size;
        std::size_t cursor = 0;
        const auto read_count = [&](const char* name, StaticPropStatus status) {
            if (cursor > data.size() || data.size() - cursor < 4)
                throw fail(status, std::string("truncated static-prop count in ") + name);
            const auto value = static_cast<std::int32_t>(read_u32(data, cursor, name));
            cursor += 4;
            if (value < 0 || value > 1'000'000)
                throw fail(status, std::string("invalid count in ") + name);
            return static_cast<std::uint32_t>(value);
        };
        const auto dictionary_count =
            read_count("static-prop model dictionary", StaticPropStatus::invalid_dictionary);
        if (dictionary_count > (data.size() - cursor) / 128)
            throw fail(StaticPropStatus::invalid_dictionary, "static-prop model dictionary exceeds lump bounds");
        std::vector<std::string> model_names;
        model_names.reserve(dictionary_count);
        for (std::uint32_t i = 0; i < dictionary_count; ++i) {
            const auto* name = data.data() + cursor;
            const auto* terminator = std::find(name, name + 128, 0);
            if (terminator == name + 128)
                throw fail(StaticPropStatus::invalid_dictionary,
                           "unterminated model path in static-prop dictionary entry " + std::to_string(i));
            std::string path(reinterpret_cast<const char*>(name), static_cast<std::size_t>(terminator - name));
            std::replace(path.begin(), path.end(), '\\', '/');
            model_names.push_back(std::move(path));
            cursor += 128;
        }
        info.dictionary_entries = dictionary_count;
        const auto leaf_count = read_count("static-prop leaf list", StaticPropStatus::invalid_leaf_data);
        if (leaf_count > (data.size() - cursor) / 2)
            throw fail(StaticPropStatus::invalid_leaf_data, "static-prop leaf list exceeds lump bounds");
        const auto leaf_list_offset = cursor;
        cursor += static_cast<std::size_t>(leaf_count) * 2;
        info.leaf_references = leaf_count;
        std::vector<std::uint8_t> visible_clusters;
        std::span<const std::uint8_t> bsp_leaves;
        if (visibility_cluster) {
            const auto visibility = Visibility::parse(lump_bytes(4));
            if (*visibility_cluster >= visibility.cluster_count())
                throw fail(StaticPropStatus::decode_failure,
                           "visibility cluster index is outside the BSP visibility table");
            visible_clusters.assign(visibility.cluster_count(), 0);
            for (const auto visible : visibility.visible_clusters(*visibility_cluster)) visible_clusters[visible] = 1;
            bsp_leaves = lump_bytes(10);
            if (bsp_leaves.size() % 32 != 0)
                throw fail(StaticPropStatus::decode_failure, "malformed BSP leaf lump while filtering static props");
        }
        const auto prop_count = read_count("static-prop instance list", StaticPropStatus::invalid_records);
        info.declared_instances = prop_count;
        const auto remaining = data.size() - cursor;
        const auto expected_bytes = static_cast<std::uint64_t>(prop_count) * record_size;
        if (expected_bytes > remaining)
            throw fail(StaticPropStatus::invalid_records,
                       "static-prop records exceed lump bounds (declared " + std::to_string(prop_count) +
                           " x " + std::to_string(record_size) + " bytes, only " +
                           std::to_string(remaining) + " bytes remain)");
        if (expected_bytes < remaining)
            throw fail(StaticPropStatus::unsupported_record_layout,
                       "static-prop payload exceeds declared " + std::to_string(prop_count) +
                           " x " + std::to_string(record_size) + " bytes (" +
                           std::to_string(remaining - expected_bytes) + " trailing bytes)");
        result.reserve(result.size() + prop_count);
        std::uint32_t parsed_instances = 0;
        std::uint32_t rejected_instances = 0;
        std::uint32_t rejected_model = 0;
        std::uint32_t rejected_leaf = 0;
        std::uint32_t rejected_transform = 0;
        std::string first_rejection;
        for (std::uint32_t prop_index = 0; prop_index < prop_count; ++prop_index) {
            const auto record = cursor;
            const auto model_index = read_u16(data, record + 24, "static-prop model index");
            const auto first_leaf = read_u16(data, record + 26, "static-prop first leaf");
            const auto prop_leaf_count = read_u16(data, record + 28, "static-prop leaf count");
            bool rejected = false;
            if (model_index >= model_names.size()) {
                ++rejected_model;
                rejected = true;
                if (first_rejection.empty())
                    first_rejection = "record " + std::to_string(prop_index) + " references dictionary index " +
                        std::to_string(model_index) + " but the dictionary holds " +
                        std::to_string(model_names.size()) + " entries";
            } else if (static_cast<std::uint32_t>(first_leaf) + prop_leaf_count > leaf_count) {
                ++rejected_leaf;
                rejected = true;
                if (first_rejection.empty())
                    first_rejection = "record " + std::to_string(prop_index) + " leaf range [" +
                        std::to_string(first_leaf) + ", " +
                        std::to_string(static_cast<std::uint32_t>(first_leaf) + prop_leaf_count) +
                        ") exceeds the leaf list of " + std::to_string(leaf_count);
            }
            bool prop_visible = !visibility_cluster || prop_leaf_count == 0;
            if (!rejected && visibility_cluster && prop_leaf_count != 0) {
                for (std::uint32_t local_leaf = 0; local_leaf < prop_leaf_count; ++local_leaf) {
                    const auto bsp_leaf = read_u16(data, leaf_list_offset + static_cast<std::size_t>(first_leaf + local_leaf) * 2,
                                                   "static-prop BSP leaf index");
                    if (static_cast<std::size_t>(bsp_leaf) * 32 + 6 > bsp_leaves.size())
                        throw fail(StaticPropStatus::decode_failure,
                                   "static prop references a BSP leaf outside the leaf lump");
                    const auto cluster = std::bit_cast<std::int16_t>(read_u16(bsp_leaves, static_cast<std::size_t>(bsp_leaf) * 32 + 4,
                                                                              "static-prop leaf cluster"));
                    if (cluster >= 0 && static_cast<std::size_t>(cluster) < visible_clusters.size() && visible_clusters[static_cast<std::size_t>(cluster)] != 0) {
                        prop_visible = true;
                        break;
                    }
                }
            }
            StaticPropInstance prop;
            bool finite = true;
            for (std::size_t axis = 0; axis < 3; ++axis) {
                prop.origin[axis] = read_float(data, record + axis * 4, "static-prop origin");
                finite = finite && std::isfinite(prop.origin[axis]);
            }
            for (std::size_t axis = 0; axis < 3; ++axis) {
                prop.angles[axis] = read_float(data, record + 12 + axis * 4, "static-prop angles");
                finite = finite && std::isfinite(prop.angles[axis]);
            }
            if (!finite) {
                ++rejected_transform;
                rejected = true;
                if (first_rejection.empty())
                    first_rejection = "record " + std::to_string(prop_index) + " has a non-finite origin or angles";
            }
            if (!rejected) {
                prop.skin = static_cast<std::int32_t>(read_u32(data, record + 32, "static-prop skin"));
                prop.model_path = model_names[model_index];
                if (prop_leaf_count != 0)
                    prop.lighting.fallback_leaf = read_u16(data, leaf_list_offset + 2U * first_leaf,
                                                           "static-prop lighting leaf");
                constexpr std::uint8_t use_lighting_origin = 0x02;
                if (data[record + 31] & use_lighting_origin) {
                    std::array<float, 3> anchor{};
                    for (std::size_t axis = 0; axis < 3; ++axis)
                        anchor[axis] = read_float(data, record + 44 + axis * 4, "static-prop lighting origin");
                    if (std::all_of(anchor.begin(), anchor.end(), [](float v) { return std::isfinite(v); }))
                        prop.lighting.origin = anchor;
                }
                ++parsed_instances;
                if (prop_visible) result.push_back(std::move(prop));
            } else {
                ++rejected_instances;
            }
            cursor += record_size;
        }
        info.parsed_instances = parsed_instances;
        info.rejected_instances = rejected_instances;
        if (prop_count == 0) {
            info.status = StaticPropStatus::empty_static_props;
            info.message = "sprp declares zero static-prop records";
            status_recorded = true;
            return {};
        }
        if (rejected_instances == prop_count) {
            StaticPropStatus overall = StaticPropStatus::invalid_records;
            if (rejected_model >= rejected_leaf && rejected_model >= rejected_transform)
                overall = StaticPropStatus::invalid_model_references;
            else if (rejected_leaf >= rejected_transform)
                overall = StaticPropStatus::invalid_leaf_data;
            throw fail(overall, "all " + std::to_string(prop_count) + " static-prop records were rejected: " +
                                    first_rejection);
        }
        if (rejected_instances > 0)
            info.message = "rejected " + std::to_string(rejected_instances) + " of " +
                std::to_string(prop_count) + " records: " + first_rejection;
        info.status = StaticPropStatus::parsed;
        status_recorded = true;
        return result;
    } catch (const StaticPropParseError&) {
        throw;
    } catch (const std::exception& error) {
        if (!status_recorded) {
            info.status = StaticPropStatus::decode_failure;
            info.message = error.what();
        }
        throw;
    }
}

StaticPropInspection Map::inspect_static_props() const {
    StaticPropInspection info;
    try {
        (void)static_props(std::nullopt, &info);
    } catch (const std::exception&) {
        // static_props already recorded the structured status and message.
    }
    return info;
}

std::vector<std::uint32_t> Map::visible_faces(std::uint32_t cluster) const {
    const auto visibility = Visibility::parse(lump_bytes(4));
    const auto pvs = visibility.pvs(cluster);
    const auto leaves = lump_bytes(10);
    const auto leaf_faces = lump_bytes(16);
    if (leaves.size() % 32 != 0 || leaf_faces.size() % 2 != 0)
        throw std::runtime_error("malformed BSP leaf or leaf-face lump");
    const auto face_count = lumps_[7].record_count();
    std::vector<std::uint8_t> seen(face_count, 0);
    const auto read_u16 = [](const std::uint8_t* p) {
        return static_cast<std::uint16_t>(p[0] | (static_cast<std::uint16_t>(p[1]) << 8U));
    };
    for (std::size_t leaf_index = 0; leaf_index < leaves.size() / 32; ++leaf_index) {
        const auto* leaf = leaves.data() + leaf_index * 32;
        const auto leaf_cluster = std::bit_cast<std::int16_t>(read_u16(leaf + 4));
        if (leaf_cluster < 0 || static_cast<std::uint32_t>(leaf_cluster) >= visibility.cluster_count()) continue;
        const auto cluster_index = static_cast<std::uint32_t>(leaf_cluster);
        if ((pvs[cluster_index / 8] & (1U << (cluster_index % 8))) == 0) continue;
        const auto first_face = read_u16(leaf + 20);
        const auto count = read_u16(leaf + 22);
        if (static_cast<std::size_t>(first_face) + count > leaf_faces.size() / 2)
            throw std::runtime_error("BSP leaf references faces outside leaf-face lump");
        for (std::uint32_t local = 0; local < count; ++local) {
            const auto face = read_u16(leaf_faces.data() + (static_cast<std::size_t>(first_face) + local) * 2);
            if (face >= face_count) throw std::runtime_error("BSP leaf references a face outside faces lump");
            seen[face] = 1;
        }
    }
    std::vector<std::uint32_t> result;
    for (std::uint32_t face = 0; face < face_count; ++face) if (seen[face] != 0) result.push_back(face);
    return result;
}

Map Map::open(const std::filesystem::path& file) {
    return parse_owned(load_file(file), file);
}

Map Map::from_bytes(std::span<const std::uint8_t> bytes, const std::filesystem::path& source_name) {
    return parse_owned(std::vector<std::uint8_t>(bytes.begin(), bytes.end()), source_name);
}

Map Map::from_bytes(std::vector<std::uint8_t> bytes, const std::filesystem::path& source_name) {
    return parse_owned(std::move(bytes), source_name);
}

Map Map::parse_owned(std::vector<std::uint8_t> file_bytes, const std::filesystem::path& source_name) {
    Map map;
    map.collision_index_ = std::make_shared<CollisionIndex>();
    map.file_path_ = source_name;
    map.file_bytes_ = std::move(file_bytes);
    const auto& bytes = map.file_bytes_;
    if (bytes.size() < kHeaderSize) throw std::runtime_error("BSP header is truncated: " + source_name.string());
    ByteReader reader(bytes);
    if (reader.u32() != kIdentifier) throw std::runtime_error("invalid BSP identifier (expected VBSP): " + source_name.string());

    map.version_ = reader.u32();
    if (map.version_ < 17 || map.version_ > 21)
        throw std::runtime_error("unsupported Source BSP version " + std::to_string(map.version_));
    for (std::size_t index = 0; index < kLumpCount; ++index) {
        auto& lump = map.lumps_[index];
        lump.offset = reader.u32();
        lump.length = reader.u32();
        lump.version = reader.i32();
        lump.four_cc = reader.u32();
        lump.name = kLumpNames[index];
        lump.record_size = kRecordSizes[index];
        const auto start = static_cast<std::uint64_t>(lump.offset);
        const auto end = start + static_cast<std::uint64_t>(lump.length);
        if (lump.length != 0 && (start < kHeaderSize || end > bytes.size())) {
            throw std::runtime_error("BSP lump " + std::to_string(index) + " (" + lump.name + ") exceeds file bounds");
        }
    }
    map.revision_ = reader.i32();
    if (reader.position() != kHeaderSize) throw std::runtime_error("internal BSP header layout error");
#ifdef LIBRESOURCE_HAS_LZMA
    for (std::size_t index = 0; index < map.lumps_.size(); ++index) {
        const auto& lump = map.lumps_[index];
        if (lump.four_cc == 0) continue;
        const auto compressed = std::span<const std::uint8_t>(bytes).subspan(lump.offset, lump.length);
        map.decoded_lumps_[index] = decompress_source_lzma(compressed, lump.four_cc);
    }
#endif

    const auto entities_data = map.lump_bytes(0);
    if (!entities_data.empty()) {
        const auto* start = reinterpret_cast<const char*>(entities_data.data());
        std::string_view text(start, entities_data.size());
        if (const auto terminator = text.find('\0'); terminator != std::string_view::npos) text = text.substr(0, terminator);
        map.entities_ = parse_entities(text);
    }
    return map;
}
} // namespace libresource::bsp
