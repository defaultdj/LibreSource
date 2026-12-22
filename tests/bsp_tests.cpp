#include "libresource/bsp/geometry.hpp"
#include "libresource/bsp/map.hpp"
#include "libresource/bsp/ambient.hpp"
#include "libresource/model/scene.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>
#ifdef LIBRESOURCE_HAS_LZMA
#include <lzma.h>
#endif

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
void patch16(std::vector<std::uint8_t>& bytes, std::size_t at, std::uint16_t value) {
    bytes.at(at) = static_cast<std::uint8_t>(value);
    bytes.at(at + 1) = static_cast<std::uint8_t>(value >> 8U);
}
std::uint32_t get32(const std::vector<std::uint8_t>& bytes, std::size_t at) {
    return static_cast<std::uint32_t>(bytes.at(at)) |
        (static_cast<std::uint32_t>(bytes.at(at + 1)) << 8U) |
        (static_cast<std::uint32_t>(bytes.at(at + 2)) << 16U) |
        (static_cast<std::uint32_t>(bytes.at(at + 3)) << 24U);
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
#ifdef LIBRESOURCE_HAS_LZMA
std::vector<std::uint8_t> make_source_lzma_lump(const std::vector<std::uint8_t>& data) {
    lzma_options_lzma options{};
    require(!lzma_lzma_preset(&options, LZMA_PRESET_DEFAULT), "failed to set test LZMA options");
    lzma_filter filters[2]{{LZMA_FILTER_LZMA1, &options}, {LZMA_VLI_UNKNOWN, nullptr}};
    std::array<std::uint8_t, 5> properties{};
    require(lzma_properties_encode(&filters[0], properties.data()) == LZMA_OK, "failed to encode test LZMA properties");
    std::vector<std::uint8_t> compressed(data.size() + 1024);
    std::size_t compressed_size = 0;
    require(lzma_raw_buffer_encode(filters, nullptr, data.data(), data.size(), compressed.data(), &compressed_size,
                                  compressed.size()) == LZMA_OK, "failed to compress test BSP lump");
    compressed.resize(compressed_size);
    std::vector<std::uint8_t> lump{'L', 'Z', 'M', 'A'};
    put32(lump, static_cast<std::uint32_t>(data.size()));
    put32(lump, static_cast<std::uint32_t>(compressed.size()));
    lump.insert(lump.end(), properties.begin(), properties.end());
    lump.insert(lump.end(), compressed.begin(), compressed.end());
    return lump;
}
#endif
void test_ambient_lighting() {
    using namespace libresource;
    auto bytes = make_header();
    std::vector<std::uint8_t> leaves(64, 0);
    patch16(leaves, 14, 100);
    patch16(leaves, 32 + 8, static_cast<std::uint16_t>(-100));
    append_lump(bytes, 10, leaves);
    patch32(bytes, 8 + 10 * 16 + 8, 1);
    std::vector<std::uint8_t> models(48, 0), nodes(32, 0), planes(20, 0);
    patch32(nodes, 4, 0xffffffffU);
    patch32(nodes, 8, 0xfffffffeU);
    patch32(planes, 0, std::bit_cast<std::uint32_t>(1.0F));
    append_lump(bytes, 14, models);
    append_lump(bytes, 5, nodes);
    append_lump(bytes, 1, planes);
    std::vector<std::uint8_t> index;
    put16(index, 2); put16(index, 0);
    put16(index, 1); put16(index, 2);
    append_lump(bytes, 52, index);
    std::vector<std::uint8_t> probes(3 * 28, 0);
    for (std::size_t offset : {0U, 28U}) {
        probes[offset] = 128; probes[offset + 3] = 248; // +X red 0.5
        probes[offset + 4 + 1] = 64; probes[offset + 4 + 3] = 248; // -X green 0.25
        probes[offset + 8 + 2] = 1; // +Y blue 1
    }
    probes[28 + 24] = 255;
    probes[28 + 16] = 1; // +Z only on the second probe
    probes[56 + 1] = 1; // other leaf: +X green
    append_lump(bytes, 56, probes);
    patch32(bytes, 8 + 56 * 16 + 8, 1);
    const auto map = bsp::Map::from_bytes(bytes, "ambient.bsp");
    const bsp::LeafAmbientLighting lighting(map);
    const auto cube = lighting.sample({50, 0, 0});
    require(cube && std::abs(cube->faces[4][0] - 0.5F) < 1e-5F, "ambient midpoint interpolation failed");
    require(lighting.sample({99, 0, 0}).value().faces[4][0] > 0.99F, "ambient probe position ignored");
    require(cube->evaluate({-1, 1, 0}) == std::array<float, 3>{0, 0.125F, 0.5F},
            "ambient axes or squared normal weights are wrong");
    require(std::abs(cube->evaluate({0, 0, 0})[2] - 1.0F / 6.0F) < 1e-5F,
            "degenerate normal did not average the cube");

    auto shared = std::make_shared<model::StaticModel>();
    auto& part = shared->meshes.emplace_back();
    part.vertices.resize(3);
    for (auto& vertex : part.vertices) vertex.normal = {1, 0, 0};
    part.indices = {0, 1, 2};
    model::PlacedModel prop{"unit", {50, 0, 0}, {}, shared};
    auto rotated = prop;
    rotated.angles[1] = 90;
    auto anchored = prop;
    anchored.lighting.origin = std::array<float, 3>{-50, 0, 0};
    bsp::TriangleMesh scene;
    model::append_placed_models(scene, {prop, rotated, anchored}, &map);
    require(scene.vertices.at(0).light[0] == 0.5F && scene.vertices.at(3).light[2] > 0.99F &&
            scene.vertices.at(6).light[1] == 1 && scene.vertices.at(6).light[0] == 0 &&
            scene.vertices.at(6).lightmap_uv[0] < 0 && shared->meshes[0].vertices[0].normal[0] == 1,
            "instance lighting lost the world normal, anchor or shared model isolation");

    auto cyclic = bytes;
    patch32(cyclic, get32(cyclic, 8 + 5 * 16) + 4, 0);
    const auto broken_tree = bsp::Map::from_bytes(std::move(cyclic), "cycle.bsp");
    const bsp::LeafAmbientLighting fallback(broken_tree);
    require(!fallback.sample({50, 0, 0}) && fallback.sample({50, 0, 0}, 1).value().faces[0][1] == 1 &&
            !fallback.sample({50, 0, 0}, 2), "invalid BSP tree or fallback leaf was not handled");

    auto invalid = bytes;
    patch16(invalid, get32(invalid, 8 + 52 * 16) + 2, 0xffff);
    const auto bad_range = bsp::Map::from_bytes(invalid, "bad_probe.bsp");
    require(!bsp::LeafAmbientLighting(bad_range).sample({50, 0, 0}), "invalid probe range accepted");
    patch32(invalid, 12 + 56 * 16, 27);
    const auto truncated = bsp::Map::from_bytes(invalid, "incomplete_probe.bsp");
    bsp::TriangleMesh unlit;
    model::append_placed_models(unlit, {prop}, &truncated);
    require(unlit.vertices.at(0).light == std::array<float, 3>{1, 1, 1},
            "optional malformed lighting dropped or darkened a model");
}

void write_file(const std::filesystem::path& path, const std::vector<std::uint8_t>& bytes) {
    std::ofstream output(path, std::ios::binary);
    output.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}
}

int main() {
    const auto path = std::filesystem::temp_directory_path() / "libresource-map-ok.bsp";
    const auto bad_path = std::filesystem::temp_directory_path() / "libresource-map-bad.bsp";
    const auto obj_path = std::filesystem::temp_directory_path() / "libresource-map-preview.obj";
    const auto mtl_path = std::filesystem::temp_directory_path() / "libresource-map-preview.mtl";
#ifdef LIBRESOURCE_HAS_LZMA
    const auto compressed_path = std::filesystem::temp_directory_path() / "libresource-map-compressed.bsp";
#endif
    try {
        test_ambient_lighting();
        const std::string entity_text = "{\n\"classname\" \"worldspawn\"\n\"skyname\" \"test_sky\"\n\"message\" \"Test \\\"Map\\\"\"\n}\n"
            "{\"classname\" \"light\" \"_light\" \"255 200 100 200\"}\n"
            "{\"classname\" \"info_player_start\" \"origin\" \"12.5 -34 56\" \"angles\" \"0 90 0\"}\n"
            "{\"classname\" \"INFO_PLAYER_DEATHMATCH\" \"origin\" \"1 2 3\" \"angle\" \"-45\"}\n";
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
        patch16(faces, 12, 0xffff); // no displacement
        faces[16] = 0; faces[17] = 255; faces[18] = 255; faces[19] = 255;
        patch32(faces, 20, 0); // light sample offset
        patch32(faces, 36, 1); patch32(faces, 40, 1); // 2x2 luxel sample grid
        append_lump(bytes, 7, faces);
        std::vector<std::uint8_t> lighting{
            0, 0, 0, 248,       // top left: black
            128, 0, 0, 255,     // top right: red
            0, 255, 0, 0,       // bottom left: green
            0, 0, 63, 2         // bottom right: blue
        };
        append_lump(bytes, 8, lighting);
        std::vector<std::uint8_t> visibility;
        put32(visibility, 2);
        put32(visibility, 20); put32(visibility, 21);
        put32(visibility, 22); put32(visibility, 23);
        visibility.insert(visibility.end(), {1, 1, 2, 2}); // isolated PVS/PAS rows for clusters 0 and 1
        append_lump(bytes, 4, visibility);
        std::vector<std::uint8_t> leaves(64, 0);
        patch32(leaves, 0, 0); // contents
        leaves[20] = 0; leaves[21] = 0; leaves[22] = 1; leaves[23] = 0;
        leaves[36] = 1; // second leaf belongs to cluster 1
        append_lump(bytes, 10, leaves);
        std::vector<std::uint8_t> leaf_faces;
        put16(leaf_faces, 0);
        append_lump(bytes, 16, leaf_faces);

        std::vector<std::uint8_t> game_directory;
        put32(game_directory, 1); // one game-lump entry
        // The sprp fourCC is written as the independently verified physical
        // bytes 70 72 70 73 (little-endian integer 0x73707270 == conventional
        // 'sprp'), NOT composed through the production FourCC helper, so this
        // fixture catches byte-order regressions in the parser.
        game_directory.insert(game_directory.end(), {0x70, 0x72, 0x70, 0x73});
        put16(game_directory, 0); put16(game_directory, 4); // flags, static-prop version
        put32(game_directory, 0); put32(game_directory, 0); // patched absolute offset and length
        append_lump(bytes, 35, game_directory);
        std::vector<std::uint8_t> static_props;
        put32(static_props, 1); // model dictionary count
        const std::string prop_model = "models/test_prop.mdl";
        static_props.insert(static_props.end(), prop_model.begin(), prop_model.end());
        static_props.resize(static_props.size() + (128 - prop_model.size()), 0);
        put32(static_props, 2); // leaf count
        put16(static_props, 0); put16(static_props, 1);
        put32(static_props, 2); // instance count
        const auto append_prop = [&](float x, std::uint16_t first_leaf, std::int32_t skin) {
            add_float(static_props, x); add_float(static_props, 20); add_float(static_props, 30);
            add_float(static_props, 0); add_float(static_props, 90); add_float(static_props, 0);
            put16(static_props, 0); put16(static_props, first_leaf); put16(static_props, 1); // model, first leaf, leaf count
            static_props.push_back(1); static_props.push_back(0); // solid, flags
            put32(static_props, static_cast<std::uint32_t>(skin));
            add_float(static_props, 1000); add_float(static_props, 2000);
            add_float(static_props, 10); add_float(static_props, 20); add_float(static_props, 30); // lighting origin
        };
        append_prop(10, 0, 3);
        append_prop(40, 1, 4);
        static_props[static_props.size() - 56 + 31] = 2; // second prop has an explicit lighting origin
        require(static_props.size() == 4 + 128 + 4 + 4 + 4 + 112, "static-prop fixture has wrong record size");
        const auto game_directory_offset = static_cast<std::size_t>(bytes[8 + 35 * 16]) |
            (static_cast<std::size_t>(bytes[9 + 35 * 16]) << 8U) |
            (static_cast<std::size_t>(bytes[10 + 35 * 16]) << 16U) |
            (static_cast<std::size_t>(bytes[11 + 35 * 16]) << 24U);
        const auto static_props_offset = static_cast<std::uint32_t>(bytes.size());
        patch32(bytes, game_directory_offset + 4 + 8, static_props_offset);
        patch32(bytes, game_directory_offset + 4 + 12, static_cast<std::uint32_t>(static_props.size()));
        bytes.insert(bytes.end(), static_props.begin(), static_props.end());
        write_file(path, bytes);
#ifdef LIBRESOURCE_HAS_LZMA
        const std::string compressed_entity_text = R"({"classname" "worldspawn"})";
        std::vector<std::uint8_t> compressed_entity_bytes(compressed_entity_text.begin(), compressed_entity_text.end());
        compressed_entity_bytes.push_back(0);
        auto compressed_bsp = make_header();
        const auto compressed_lump = make_source_lzma_lump(compressed_entity_bytes);
        append_lump(compressed_bsp, 0, compressed_lump);
        patch32(compressed_bsp, 8 + 12, static_cast<std::uint32_t>(compressed_entity_bytes.size()));
        write_file(compressed_path, compressed_bsp);
        const auto compressed_map = libresource::bsp::Map::open(compressed_path);
        require(compressed_map.entities().size() == 1 && compressed_map.entities()[0].value("classname") == "worldspawn",
                "Source LZMA-compressed entity lump was not decoded");
        require(std::equal(compressed_map.lump_bytes(0).begin(), compressed_map.lump_bytes(0).end(),
                           compressed_entity_bytes.begin(), compressed_entity_bytes.end()),
                "decoded BSP lump bytes differ from original data");
#endif

        const auto map = libresource::bsp::Map::open(path);
        const auto memory_map = libresource::bsp::Map::from_bytes(bytes, "maps/packed_test.bsp");
        require(memory_map.version() == map.version() && memory_map.file_path() == "maps/packed_test.bsp" &&
                memory_map.entities().size() == map.entities().size(), "in-memory BSP parsing differs from file parsing");
        require(map.visible_faces(0) == std::vector<std::uint32_t>({0}), "PVS leaf-to-face mapping failed");
        require(map.version() == 20, "wrong BSP version");
        require(map.revision() == 7, "wrong BSP revision");
        require(map.entities().size() == 4, "wrong entity count");
        require(map.entities()[0].value("classname") == "worldspawn", "worldspawn was not parsed");
        require(map.entities()[0].value("message") == "Test \"Map\"", "quoted entity value was not unescaped");
        require(map.entities()[1].value("classname") == "light", "second entity was not parsed");
        const auto spawn_points = map.player_spawn_points();
        require(spawn_points.size() == 2, "player spawn entities were not collected");
        require(spawn_points[0].origin == std::array<float, 3>{12.5F, -34.0F, 56.0F} &&
                spawn_points[0].yaw_degrees == 90.0F && spawn_points[0].classname == "info_player_start",
                "info_player_start transform was parsed incorrectly");
        require(spawn_points[1].origin == std::array<float, 3>{1.0F, 2.0F, 3.0F} &&
                spawn_points[1].yaw_degrees == -45.0F && spawn_points[1].classname == "info_player_deathmatch",
                "case-insensitive deathmatch spawn with singular angle was parsed incorrectly");

        auto collision_bytes = make_header();
        std::vector<std::uint8_t> collision_planes;
        const std::array<std::pair<std::array<float, 3>, float>, 12> cube_planes{{
            {{{1, 0, 0}}, 64}, {{{-1, 0, 0}}, 64}, {{{0, 1, 0}}, 64},
            {{{0, -1, 0}}, 64}, {{{0, 0, 1}}, 128}, {{{0, 0, -1}}, 0},
            {{{1, 0, 0}}, 192}, {{{-1, 0, 0}}, -128}, {{{0, 1, 0}}, 64},
            {{{0, -1, 0}}, 64}, {{{0, 0, 1}}, 128}, {{{0, 0, -1}}, 0}
        }};
        for (const auto& [normal, distance] : cube_planes) {
            for (const auto component : normal) add_float(collision_planes, component);
            add_float(collision_planes, distance);
            put32(collision_planes, 0);
        }
        append_lump(collision_bytes, 1, collision_planes);
        std::vector<std::uint8_t> collision_brushes;
        put32(collision_brushes, 0); put32(collision_brushes, 6);
        put32(collision_brushes, libresource::bsp::kContentsSolid);
        put32(collision_brushes, 6); put32(collision_brushes, 6);
        put32(collision_brushes, libresource::bsp::kContentsSolid);
        append_lump(collision_bytes, 18, collision_brushes);
        std::vector<std::uint8_t> collision_sides;
        for (std::uint16_t plane = 0; plane < 12; ++plane) {
            put16(collision_sides, plane); put16(collision_sides, 0xFFFFU);
            put16(collision_sides, 0xFFFFU); collision_sides.push_back(0); collision_sides.push_back(0);
        }
        append_lump(collision_bytes, 19, collision_sides);
        std::vector<std::uint8_t> world_model;
        for (int i = 0; i < 9; ++i) add_float(world_model, 0.0F);
        put32(world_model, 0); put32(world_model, 0); put32(world_model, 0);
        append_lump(collision_bytes, 14, world_model);
        std::vector<std::uint8_t> world_nodes;
        put32(world_nodes, 0); put32(world_nodes, 0xFFFFFFFFU); put32(world_nodes, 0xFFFFFFFFU);
        for (int i = 0; i < 6; ++i) put16(world_nodes, 0);
        put16(world_nodes, 0); put16(world_nodes, 0); put16(world_nodes, 0); put16(world_nodes, 0);
        append_lump(collision_bytes, 5, world_nodes);
        std::vector<std::uint8_t> world_leaves;
        put32(world_leaves, 0); put16(world_leaves, 0); put16(world_leaves, 0);
        for (int i = 0; i < 6; ++i) put16(world_leaves, 0);
        put16(world_leaves, 0); put16(world_leaves, 0); put16(world_leaves, 0); put16(world_leaves, 1);
        put16(world_leaves, 0); put16(world_leaves, 0);
        append_lump(collision_bytes, 10, world_leaves);
        std::vector<std::uint8_t> world_leaf_brushes;
        put16(world_leaf_brushes, 0);
        append_lump(collision_bytes, 17, world_leaf_brushes);
        const auto collision_map = libresource::bsp::Map::from_bytes(std::move(collision_bytes), "collision_fixture.bsp");
        const auto point_trace = collision_map.trace_hull({100, 0, 10}, {0, 0, 10}, {0, 0, 0}, {0, 0, 0});
        require(point_trace.hit && !point_trace.start_solid && point_trace.plane_normal == std::array<float, 3>{1, 0, 0} &&
                std::abs(point_trace.end_position[0] - 64.0F) < 0.1F,
                "point trace did not stop at the first solid brush plane");
        const auto player_trace = collision_map.trace_hull({100, 0, 0}, {0, 0, 0},
            {-16, -16, 0}, {16, 16, 72});
        require(player_trace.hit && std::abs(player_trace.end_position[0] - 80.0F) < 0.1F,
                "player hull trace did not account for its width");
        const auto embedded_trace = collision_map.trace_hull({0, 0, 10}, {100, 0, 10}, {0, 0, 0}, {0, 0, 0});
        require(embedded_trace.hit && embedded_trace.start_solid && embedded_trace.fraction == 0.0F,
                "trace starting inside a solid brush was not reported");
        const auto clear_trace = collision_map.trace_hull({100, 100, 10}, {200, 100, 10}, {0, 0, 0}, {0, 0, 0});
        require(!clear_trace.hit && clear_trace.fraction == 1.0F && clear_trace.end_position == std::array<float, 3>{200, 100, 10},
                "clear collision trace was incorrectly blocked");
        const auto submodel_trace = collision_map.trace_hull({300, 0, 10}, {150, 0, 10}, {0, 0, 0}, {0, 0, 0});
        require(!submodel_trace.hit,
                "brush-model collision was incorrectly treated as worldspawn geometry");

        require(map.lumps()[3].name == "Vertices", "lump table name mismatch");
        const auto props = map.static_props();
        require(props.size() == 2 && props[0].model_path == "models/test_prop.mdl", "static-prop dictionary was not parsed");
        require(props[0].origin == std::array<float, 3>{10, 20, 30} &&
                props[0].angles == std::array<float, 3>{0, 90, 0} && props[0].skin == 3,
                "static-prop transform or skin metadata is wrong");
        require(!props[0].lighting.origin && props[0].lighting.fallback_leaf == 0 &&
                props[1].lighting.origin == std::array<float, 3>{10, 20, 30} && props[1].lighting.fallback_leaf == 1,
                "static prop lighting metadata was not preserved");
        require(map.static_props(0).size() == 1 && map.static_props(0)[0].skin == 3,
                "PVS filtering did not keep the visible static prop");
        require(map.static_props(1).size() == 1 && map.static_props(1)[0].skin == 4,
                "PVS filtering did not select the other cluster's static prop");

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
        auto entity_model_bytes = bytes;
        const auto original_faces_offset = get32(entity_model_bytes, 8 + 7 * 16);
        std::vector<std::uint8_t> world_and_entity_faces(
            entity_model_bytes.begin() + original_faces_offset,
            entity_model_bytes.begin() + original_faces_offset + 56);
        world_and_entity_faces.insert(world_and_entity_faces.end(),
            entity_model_bytes.begin() + original_faces_offset,
            entity_model_bytes.begin() + original_faces_offset + 56);
        append_lump(entity_model_bytes, 7, world_and_entity_faces);
        const auto pair_map = libresource::bsp::Map::from_bytes(entity_model_bytes, "maps/atlas.bsp");
        const auto atlas_mesh = libresource::bsp::build_triangle_mesh(pair_map, std::nullopt, {}, 8);
        const auto& atlas = atlas_mesh.lightmap;
        require(mesh.lightmap.rgba.empty() && mesh.vertices[0].lightmap_uv[0] < 0,
                "default geometry unexpectedly enabled atlas lighting");
        require(atlas.width == 8 && atlas.height == 4 && atlas.packed_faces == 2 &&
                atlas.overflow_faces == 0 && atlas.rgba.size() == 128,
                "two adjacent lightmap patches did not fit");
        require(atlas_mesh.vertices[0].lightmap_uv == std::array<float, 2>{1.5F / 8, 1.5F / 4} &&
                atlas_mesh.vertices[6].lightmap_uv == std::array<float, 2>{6.5F / 8, 2.5F / 4},
                "lightmap UVs do not address luxel centers");
        require(atlas.rgba[3 * 4] == 64 && atlas.rgba[4 * 4] == 0 &&
                atlas.rgba[(3 * 8 + 3) * 4 + 2] == 252 && atlas.rgba[(3 * 8 + 4) * 4 + 1] == 255,
                "adjacent lightmap borders or corners crossed patch boundaries");
        const auto limited = libresource::bsp::build_triangle_mesh(pair_map, std::nullopt, {}, 4);
        require(limited.lightmap.packed_faces == 1 && limited.lightmap.overflow_faces == 1 &&
                limited.vertices[5].lightmap_uv[0] < 0 && limited.vertices[5].light == mesh.vertices[1].light,
                "atlas overflow lost vertex lighting");
        std::vector<std::uint8_t> models(2 * 48, 0);
        patch32(models, 40, 0); patch32(models, 44, 1); // world model owns face zero
        patch32(models, 48 + 40, 1); patch32(models, 48 + 44, 1); // brush entity owns face one
        append_lump(entity_model_bytes, 14, models);
        const auto brush_scene = [&](const std::string& text, std::vector<std::uint8_t> records) {
            auto file = entity_model_bytes;
            append_lump(file, 14, records);
            std::vector<std::uint8_t> data(text.begin(), text.end());
            data.push_back(0);
            append_lump(file, 0, data);
            auto source = libresource::bsp::Map::from_bytes(std::move(file), "maps/brush.bsp");
            return libresource::bsp::build_render_mesh(source);
        };
        const std::string brush = R"({"classname" "func_brush" "model" "*1" "origin" "10 20 30"
            "angles" "0 90 0" "StartDisabled" "1" "targetname" "Gate"})";
        const std::string logic = R"({"classname" "logic_auto"
            "OnMapSpawn" "gate,Disable,,1,-1" "OnMapSpawn" "Gate,Toggle,,1,1"
            "OnMapSpawn" "gate,Enable,,0,-1" "OnMapSpawn" "gate,Kill,,2,-1"
            "OnMapSpawn" "gate,Enable,,3,1" "OnMapSpawn" "gate,Kill,,nan,1"})";
        auto scene = brush_scene(brush + logic, models);
        auto& state = scene.entities;
        require(scene.stats.brush_models == 1 && scene.stats.brush_faces == 1 &&
                scene.faces.size() == 2 && scene.faces[0].owner == 0 && scene.faces[1].owner == 1,
                "brush model binding lost or duplicated a world face");
        require(scene.vertices[4].position == std::array<float, 3>{10, 20, 30} &&
                std::abs(scene.vertices[5].position[1] - (20 + mesh.vertices[1].position[0])) < 1e-4F &&
                scene.vertices[6].uv == mesh.vertices[2].uv && scene.lightmap.packed_faces == 2 &&
                scene.vertices[6].light == mesh.vertices[2].light,
                "brush transform must follow local UV and lighting evaluation");
        require(state.pending() == 4 && state.visible(1, nullptr), "map spawn lost repeated or zero-time outputs");
        state.advance(1);
        require(state.visible(1, nullptr) && state.pending() == 2, "equal-time inputs ran out of order");
        state.advance(2);
        require(!state.visible(1, nullptr) && !state.get(1).alive && state.visible(0, nullptr),
                "killed entity was resurrected or world faces disappeared");
        require(!brush_scene(brush, models).entities.visible(1, nullptr), "StartDisabled ignored");
        const std::string escaped = "{\"classname\" \"logic_auto\" \"OnMapSpawn\" \"gate\033Enable\033\0330\033-1\"}";
        require(brush_scene(brush + escaped, models).entities.visible(1, nullptr), "escaped output separator ignored");
        require(!brush_scene(brush + R"({"classname" "logic_auto" "GlobalState" "condition"
                "OnMapSpawn" "gate,Enable,,0,-1"})", models).entities.visible(1, nullptr),
                "conditional logic_auto fired without global state");
        for (const auto& invalid : {
            R"({"classname" "trigger_once" "model" "*1"})",
            R"({"classname" "func_areaportal" "model" "*1"})",
            R"({"classname" "func_illusionary" "model" "*1" "rendermode" "10"})",
            R"({"classname" "func_brush" "model" "*0"})",
            R"({"classname" "func_brush" "model" "*2"})",
            R"({"classname" "func_brush" "model" "*1junk"})",
            R"({"classname" "func_brush" "model" "*1" "origin" "0 nan 0"})"})
            require(brush_scene(invalid, models).faces.size() == 1, "invalid or invisible brush entered scene");
        auto door = brush_scene(R"({"classname" "func_door_rotating" "model" "*1" "targetname" "door"}
            {"classname" "logic_auto" "OnMapSpawn" "door,Toggle,,0.5,-1" "OnMapSpawn" "door,Kill,,1,-1"})", models);
        door.entities.advance(0.5);
        require(!door.entities.get(1).enabled && door.entities.visible(1, nullptr),
                "toggling a moving brush must not hide it");
        door.entities.advance(0.5);
        require(!door.entities.visible(1, nullptr), "killed door remained visible");
        const auto proxy = brush_scene(brush + R"({"classname" "func_areaportalwindow" "target" "GATE"})", models);
        require(proxy.faces.size() == 1, "portal proxy permanently sealed the opening");
        const auto frames = brush_scene(R"({"classname" "prop_dynamic" "model" "models/frame.mdl"
            "angles" "0 270 0" "origin" "10 20 30" "skin" "2"}
            {"classname" "prop_dynamic" "model" "models/child.mdl" "parentname" "window"}
            {"classname" "prop_dynamic" "model" "models/moving.mdl" "DefaultAnim" "open"}
            {"classname" "prop_dynamic" "model" "models/scaled.mdl" "modelscale" "2"})", models);
        require(frames.entity_models.size() == 1 && frames.entity_models[0].owner == 1 &&
                frames.entity_models[0].origin[2] == 30 && frames.entity_models[0].angles[1] == 270 &&
                frames.entity_models[0].skin == 2, "rigid entity placement lost pose, skin or ownership");
        auto overlap = models;
        patch32(overlap, 48 + 40, 0);
        require(brush_scene(brush, overlap).faces.size() == 1, "submodel claimed a world face");
        patch32(overlap, 48 + 40, 0x7fffffff);
        require(brush_scene(brush, overlap).faces.size() == 1, "invalid model range claimed a face");
        auto grouped = brush_scene(brush + brush, models);
        require(grouped.faces.size() == 2 && grouped.entities.send("gate", libresource::runtime::Input::enable) == 2,
                "shared targets or duplicate brush references failed");
        auto lod_models = models;
        patch32(lod_models, 48, std::bit_cast<std::uint32_t>(90.0F));
        patch32(lod_models, 60, std::bit_cast<std::uint32_t>(110.0F));
        const auto lod = brush_scene(R"({"classname" "func_lod" "model" "*1" "DisappearDist" "50"})", lod_models);
        const std::array<float, 3> near_eye{150, 0, 0}, far_eye{151, 0, 0};
        require(lod.entities.visible(1, &near_eye) && !lod.entities.visible(1, &far_eye) &&
                lod.entities.visible(1, nullptr), "func_lod must use model bounds and preserve orbit views");

        const auto entity_model_map = libresource::bsp::Map::from_bytes(
            std::move(entity_model_bytes), "maps/entity_model_test.bsp");
        const auto world_only_mesh = libresource::bsp::build_triangle_mesh(entity_model_map);
        require(world_only_mesh.stats.source_faces == 2 && world_only_mesh.stats.rendered_faces == 1 &&
                world_only_mesh.stats.skipped_faces == 1 && world_only_mesh.stats.triangles == 2,
                "brush-entity model faces leaked into the world-only BSP preview");
        require(mesh.vertices[0].light[0] == 0.0F && std::abs(mesh.vertices[1].light[0] - 64.0F / 255) < 1e-6F &&
                std::abs(mesh.vertices[2].light[2] - 252.0F / 255) < 1e-6F && mesh.vertices[3].light[1] > 0.99F,
                "RGBExp32 per-vertex lightmap sampling was not decoded");

        const auto texinfo_offset = get32(bytes, 8 + 6 * 16);
        auto no_light_bytes = bytes;
        patch32(no_light_bytes, texinfo_offset + 2 * 72 + 64, 0x0400U);
        const auto no_light_mesh = libresource::bsp::build_render_mesh(
            libresource::bsp::Map::from_bytes(std::move(no_light_bytes), "maps/no_light.bsp"));
        require(no_light_mesh.lightmap.rgba.empty() && no_light_mesh.vertices.at(0).lightmap_uv[0] < 0,
                "SURF_NOLIGHT unexpectedly used the atlas");
        for (const auto surface_flag : {0x0002U, 0x0004U, 0x0080U, 0x0200U}) {
            auto flagged_surface_bytes = bytes;
            patch32(flagged_surface_bytes, texinfo_offset + 2 * 72 + 64, surface_flag);
            const auto flagged_surface_map = libresource::bsp::Map::from_bytes(
                std::move(flagged_surface_bytes), "maps/flagged_surface_test.bsp");
            const auto flagged_surface_mesh = libresource::bsp::build_render_mesh(flagged_surface_map);
            require(flagged_surface_mesh.lightmap.rgba.empty(), "hidden or sky surface used atlas space");
            require(flagged_surface_mesh.faces.empty() && flagged_surface_mesh.indices.empty() &&
                    flagged_surface_mesh.stats.skipped_faces == 1 && flagged_surface_mesh.stats.rendered_faces == 0,
                    "non-renderable BSP surface flag was emitted as ordinary world geometry");
            const auto& sky = flagged_surface_mesh.sky;
            if ((surface_flag & 6U) != 0) {
                require(sky.name == "test_sky" && sky.face_count == 1 && sky.positions.size() == 6,
                        "SKY and SKY2D must retain the worldspawn name and both triangles");
                require(sky.positions[0] == sky.positions[3] && sky.positions[2] == sky.positions[4] &&
                        sky.positions[5] == std::array<float, 3>{0, 128, 0}, "sky fan has wrong positions");
            } else require(sky.positions.empty(), "NODRAW or SKIP leaked into the sky");
        }

        auto displacement_bytes = bytes;
        const auto face_offset = get32(displacement_bytes, 8 + 7 * 16);
        patch16(displacement_bytes, face_offset + 12, 0);
        std::vector<std::uint8_t> dispinfo(176, 0);
        patch32(dispinfo, 20, 2); // power 2: 5x5 grid
        patch16(dispinfo, 36, 0); // map face 0
        append_lump(displacement_bytes, 26, dispinfo);
        std::vector<std::uint8_t> dispverts;
        for (std::uint32_t i = 0; i < 25; ++i) {
            add_float(dispverts, 0); add_float(dispverts, 0);
            add_float(dispverts, i == 12 ? 1.0F : 0.0F);
            add_float(dispverts, i == 12 ? 8.0F : 0.0F);
            add_float(dispverts, i == 12 ? 0.25F : 0.0F);
        }
        append_lump(displacement_bytes, 33, dispverts);
        const auto displacement_map = libresource::bsp::Map::from_bytes(
            std::move(displacement_bytes), "maps/displacement_fixture.bsp");
        const auto displacement_mesh = libresource::bsp::build_triangle_mesh(displacement_map, std::nullopt, {}, 64);
        require(displacement_mesh.lightmap.rgba.empty() && displacement_mesh.vertices.at(0).lightmap_uv[0] < 0,
                "displacement received planar lightmap coordinates");
        require(displacement_map.lumps()[33].name == "DispVerts" &&
                displacement_map.lumps()[33].record_count() == 25,
                "displacement-vertex lump metadata is wrong");
        require(displacement_mesh.vertices.size() == 25 && displacement_mesh.indices.size() == 96 &&
                displacement_mesh.stats.triangles == 32 && displacement_mesh.stats.rendered_faces == 1 &&
                displacement_mesh.stats.displacement_faces == 1,
                "BSP displacement grid was not tessellated");
        require(std::equal(displacement_mesh.indices.begin(), displacement_mesh.indices.begin() + 12,
                           std::array<std::uint32_t, 12>{0, 5, 6, 0, 6, 1, 1, 6, 2, 2, 6, 7}.begin()),
                "BSP displacement cell diagonals do not match Source's alternating pattern");
        require(displacement_mesh.vertices[12].position == std::array<float, 3>{64, 64, 8} &&
                displacement_mesh.vertices[12].uv == std::array<float, 2>{0.5F, 0.5F} &&
                displacement_mesh.vertices[12].blend_alpha == 0.25F,
                "displacement vertex offset or texture coordinates are incorrect");
        libresource::bsp::write_triangle_mesh_obj(mesh, obj_path);
        std::ifstream obj_input(obj_path);
        const std::string obj_text((std::istreambuf_iterator<char>(obj_input)), std::istreambuf_iterator<char>());
        std::ifstream mtl_input(mtl_path);
        const std::string mtl_text((std::istreambuf_iterator<char>(mtl_input)), std::istreambuf_iterator<char>());
        require(obj_text.find("mtllib libresource-map-preview.mtl") != std::string::npos &&
                obj_text.find("vt 1 1") != std::string::npos && obj_text.find("f 1/1 2/2 3/3") != std::string::npos,
                "OBJ preview did not preserve UVs and indexed faces");
        require(mtl_text.find("newmtl bsp_material_") != std::string::npos,
                "OBJ preview material library was not written");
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
        std::filesystem::remove(obj_path); std::filesystem::remove(mtl_path);
#ifdef LIBRESOURCE_HAS_LZMA
        std::filesystem::remove(compressed_path);
#endif
        std::cout << "BSP geometry tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::filesystem::remove(path); std::filesystem::remove(bad_path);
        std::filesystem::remove(obj_path); std::filesystem::remove(mtl_path);
#ifdef LIBRESOURCE_HAS_LZMA
        std::filesystem::remove(compressed_path);
#endif
        std::cerr << "BSP geometry test failed: " << error.what() << '\n';
        return 1;
    }
}
