#include "libresource/bsp/map.hpp"
#include "libresource/bsp/visibility.hpp"

#include <algorithm>
#include <bit>
#include <cctype>
#include <fstream>
#include <limits>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string_view>

namespace libresource::bsp {
namespace {
constexpr std::uint32_t kIdentifier = 0x50534256U; // "VBSP" little-endian
constexpr std::size_t kHeaderSize = 4 + 4 + kLumpCount * 16 + 4;

constexpr std::array<std::string_view, kLumpCount> kLumpNames = {
    "Entities", "Planes", "TexData", "Vertices", "Visibility", "Nodes", "TexInfo", "Faces",
    "Lighting", "Occlusion", "Leaves", "FaceIDs", "Edges", "SurfEdges", "Models", "WorldLights",
    "LeafFaces", "LeafBrushes", "Brushes", "BrushSides", "Areas", "AreaPortals", "PropCollision", "PropHulls",
    "PropHullVertices", "PropTriangles", "DispInfo", "OriginalFaces", "PhysDisp", "PhysCollide", "VertexNormals",
    "VertexNormalIndices", "DispLightmapSamplePositions", "Unused33", "Unused34", "GameLump", "LeafWaterData",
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

std::span<const std::uint8_t> Map::lump_bytes(std::size_t index) const {
    if (index >= lumps_.size()) throw std::out_of_range("BSP lump index is out of range");
    const auto& lump = lumps_[index];
    if (lump.four_cc != 0) throw std::runtime_error("compressed BSP lump is not decoded: " + lump.name);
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
    Map map;
    map.file_path_ = file;
    map.file_bytes_ = load_file(file);
    const auto& bytes = map.file_bytes_;
    if (bytes.size() < kHeaderSize) throw std::runtime_error("BSP header is truncated: " + file.string());
    ByteReader reader(bytes);
    if (reader.u32() != kIdentifier) throw std::runtime_error("invalid BSP identifier (expected VBSP): " + file.string());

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

    const auto& entities = map.lumps_[0];
    if (entities.length > 0) {
        const auto* start = reinterpret_cast<const char*>(bytes.data() + entities.offset);
        std::string_view text(start, entities.length);
        if (const auto terminator = text.find('\0'); terminator != std::string_view::npos) text = text.substr(0, terminator);
        map.entities_ = parse_entities(text);
    }
    return map;
}
} // namespace libresource::bsp
