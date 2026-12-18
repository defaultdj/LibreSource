#include "libresource/bsp/geometry.hpp"
#include "libresource/bsp/map.hpp"

#include <bit>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
constexpr std::size_t header_size = 1036;
void put16(std::vector<std::uint8_t>& bytes, std::uint16_t value) {
    bytes.push_back(static_cast<std::uint8_t>(value)); bytes.push_back(static_cast<std::uint8_t>(value >> 8U));
}
void put32(std::vector<std::uint8_t>& bytes, std::uint32_t value) {
    for (unsigned shift = 0; shift < 32; shift += 8) bytes.push_back(static_cast<std::uint8_t>(value >> shift));
}
void patch32(std::vector<std::uint8_t>& bytes, std::size_t at, std::uint32_t value) {
    for (unsigned shift = 0; shift < 32; shift += 8) bytes.at(at + shift / 8) = static_cast<std::uint8_t>(value >> shift);
}
void append_lump(std::vector<std::uint8_t>& file, std::size_t index, const std::vector<std::uint8_t>& lump) {
    while (file.size() % 4 != 0) file.push_back(0);
    patch32(file, 8 + index * 16, static_cast<std::uint32_t>(file.size()));
    patch32(file, 12 + index * 16, static_cast<std::uint32_t>(lump.size()));
    file.insert(file.end(), lump.begin(), lump.end());
}
void add_float(std::vector<std::uint8_t>& bytes, float value) { put32(bytes, std::bit_cast<std::uint32_t>(value)); }
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
std::vector<std::uint8_t> make_header() {
    std::vector<std::uint8_t> bytes;
    put32(bytes, 0x50534256); put32(bytes, 20);
    for (std::size_t i = 0; i < 64; ++i) { put32(bytes, 0); put32(bytes, 0); put32(bytes, 0); put32(bytes, 0); }
    put32(bytes, 7);
    require(bytes.size() == header_size, "test header has wrong size");
    return bytes;
}
void write_file(const std::filesystem::path& path, const std::vector<std::uint8_t>& bytes) {
    std::ofstream output(path, std::ios::binary);
    output.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}
}

int main() {
    const auto path = std::filesystem::temp_directory_path() / "libresource-map-ok.bsp";
    const auto bad_path = std::filesystem::temp_directory_path() / "libresource-map-bad.bsp";
    try {
        const std::string entity_text = "{\n\"classname\" \"worldspawn\"\n\"message\" \"Test \\\"Map\\\"\"\n}\n{\"classname\" \"light\" \"_light\" \"255 200 100 200\"}\n";
        auto bytes = make_header();
        std::vector<std::uint8_t> entities(entity_text.begin(), entity_text.end()); entities.push_back(0);
        append_lump(bytes, 0, entities);

        std::vector<std::uint8_t> vertices;
        for (const auto& position : std::vector<std::array<float, 3>>{{0, 0, 0}, {128, 0, 0}, {128, 128, 0}, {0, 128, 0}})
            for (const auto component : position) add_float(vertices, component);
        append_lump(bytes, 3, vertices);

        std::vector<std::uint8_t> edges;
        for (const auto pair : std::vector<std::array<std::uint16_t, 2>>{{0, 1}, {1, 2}, {2, 3}, {3, 0}}) {
            put16(edges, pair[0]); put16(edges, pair[1]);
        }
        append_lump(bytes, 12, edges);
        std::vector<std::uint8_t> surfedges;
        for (const std::uint32_t edge : {0U, 1U, 2U, 3U}) put32(surfedges, edge);
        append_lump(bytes, 13, surfedges);
        std::vector<std::uint8_t> texdata(32, 0);
        patch32(texdata, 16, 128); patch32(texdata, 20, 128);
        append_lump(bytes, 2, texdata);
        std::vector<std::uint8_t> texinfo(3 * 72, 0);
        patch32(texinfo, 2 * 72, std::bit_cast<std::uint32_t>(1.0F));
        patch32(texinfo, 2 * 72 + 20, std::bit_cast<std::uint32_t>(1.0F));
        patch32(texinfo, 2 * 72 + 32, std::bit_cast<std::uint32_t>(1.0F / 128.0F));
        patch32(texinfo, 2 * 72 + 52, std::bit_cast<std::uint32_t>(1.0F / 128.0F));
        patch32(texinfo, 2 * 72 + 68, 0);
        append_lump(bytes, 6, texinfo);
        std::vector<std::uint8_t> material_name{'b','r','i','c','k','/','w','a','l','l',0};
        append_lump(bytes, 43, material_name);
        std::vector<std::uint8_t> string_table;
        put32(string_table, 0);
        append_lump(bytes, 44, string_table);
        std::vector<std::uint8_t> faces;
        put16(faces, 0); faces.push_back(0); faces.push_back(0); put32(faces, 0);
        put16(faces, 4); put16(faces, 2); // edge count and texinfo
        faces.resize(56, 0);
        faces[16] = 0; faces[17] = 255; faces[18] = 255; faces[19] = 255;
        patch32(faces, 20, 0); // light sample offset
        patch32(faces, 36, 1); patch32(faces, 40, 1); // 2x2 luxel sample grid
        append_lump(bytes, 7, faces);
        std::vector<std::uint8_t> lighting{
            0, 0, 0, 248,       // top left: black
            255, 0, 0, 248,     // top right: red
            0, 255, 0, 248,     // bottom left: green
            0, 0, 255, 248      // bottom right: blue
        };
        append_lump(bytes, 8, lighting);
        std::vector<std::uint8_t> visibility;
        put32(visibility, 1); put32(visibility, 12); put32(visibility, 13);
        visibility.insert(visibility.end(), {1, 1});
        append_lump(bytes, 4, visibility);
        std::vector<std::uint8_t> leaves(32, 0);
        patch32(leaves, 0, 0); // contents
        leaves[20] = 0; leaves[21] = 0; leaves[22] = 1; leaves[23] = 0;
        append_lump(bytes, 10, leaves);
        std::vector<std::uint8_t> leaf_faces;
        put16(leaf_faces, 0);
        append_lump(bytes, 16, leaf_faces);
        write_file(path, bytes);

        const auto map = libresource::bsp::Map::open(path);
        require(map.visible_faces(0) == std::vector<std::uint32_t>({0}), "PVS leaf-to-face mapping failed");
        require(map.version() == 20, "wrong BSP version");
        require(map.revision() == 7, "wrong BSP revision");
        require(map.entities().size() == 2, "wrong entity count");
        require(map.entities()[0].value("classname") == "worldspawn", "worldspawn was not parsed");
        require(map.entities()[0].value("message") == "Test \"Map\"", "quoted entity value was not unescaped");
        require(map.entities()[1].value("classname") == "light", "second entity was not parsed");
        require(map.lumps()[3].name == "Vertices", "lump table name mismatch");

        const auto mesh = libresource::bsp::build_triangle_mesh(map);
        const auto pvs_mesh = libresource::bsp::build_triangle_mesh(map, 0);
        require(pvs_mesh.indices == mesh.indices, "PVS-based geometry filtering removed a visible face");
        require(mesh.vertices.size() == 4, "wrong BSP vertex count");
        require(mesh.indices == std::vector<std::uint32_t>({0, 1, 2, 0, 2, 3}), "face was not triangulated correctly");
        require(mesh.stats.triangles == 2 && mesh.stats.rendered_faces == 1, "wrong geometry stats");
        require(mesh.faces[0].texinfo == 2, "face texinfo reference lost");
        require(mesh.faces[0].material_index == 1, "face material index was not assigned");
        require(mesh.vertices[2].uv[0] == 1.0F && mesh.vertices[2].uv[1] == 1.0F,
                "BSP texinfo did not produce expected normalized UVs");
        require(mesh.vertices[0].light[0] == 0.0F && mesh.vertices[1].light[0] > 0.99F &&
                mesh.vertices[2].light[2] > 0.99F && mesh.vertices[3].light[1] > 0.99F,
                "RGBExp32 per-vertex lightmap sampling was not decoded");
        const auto materials = map.materials();
        require(materials.size() == 1 && materials[0].name == "brick/wall", "BSP material name resolution failed");
        require(materials[0].game_path == "materials/brick/wall.vmt" && materials[0].face_count == 1,
                "BSP material reference metadata is wrong");

        auto malformed = bytes;
        patch32(malformed, 8, 0xfffffff0U);
        write_file(bad_path, malformed);
        bool rejected = false;
        try { (void)libresource::bsp::Map::open(bad_path); }
        catch (const std::runtime_error&) { rejected = true; }
        require(rejected, "out-of-bounds lump was not rejected");
        std::filesystem::remove(path); std::filesystem::remove(bad_path);
        std::cout << "BSP geometry tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::filesystem::remove(path); std::filesystem::remove(bad_path);
        std::cerr << "BSP geometry test failed: " << error.what() << '\n';
        return 1;
    }
}
