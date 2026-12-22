#include "libresource/model/studio_model.hpp"
#include "libresource/model/scene.hpp"
#include "libresource/filesystem/game_filesystem.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <iterator>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

namespace {
using Bytes = std::vector<std::uint8_t>;

void require(bool condition) {
    if (!condition) throw std::runtime_error("test requirement failed");
}

void put_u16(Bytes& bytes, std::size_t offset, std::uint16_t value) {
    bytes.at(offset) = static_cast<std::uint8_t>(value & 0xffU);
    bytes.at(offset + 1) = static_cast<std::uint8_t>(value >> 8U);
}
void put_u32(Bytes& bytes, std::size_t offset, std::uint32_t value) {
    for (std::size_t i = 0; i < 4; ++i) bytes.at(offset + i) = static_cast<std::uint8_t>((value >> (i * 8U)) & 0xffU);
}
void put_f32(Bytes& bytes, std::size_t offset, float value) {
    std::uint32_t bits{};
    static_assert(sizeof(bits) == sizeof(value));
    std::memcpy(&bits, &value, sizeof(bits));
    put_u32(bytes, offset, bits);
}
void write(const std::filesystem::path& path, const Bytes& bytes) {
    std::ofstream file(path, std::ios::binary);
    file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    require(file.good());
}

void make_files(const std::filesystem::path& dir) {
    constexpr std::uint32_t checksum = 0x12345678U;
    Bytes mdl(676, 0);
    put_u32(mdl, 0, 0x54534449U); put_u32(mdl, 4, 48); put_u32(mdl, 8, checksum); put_u32(mdl, 76, static_cast<std::uint32_t>(mdl.size()));
    put_u32(mdl, 204, 2); put_u32(mdl, 208, 516); // two texture records
    put_u32(mdl, 212, 1); put_u32(mdl, 216, 656); // one texture search directory
    put_u32(mdl, 220, 1); put_u32(mdl, 224, 2); put_u32(mdl, 228, 672); // one slot, two skin families
    put_u32(mdl, 232, 1); put_u32(mdl, 236, 240);
    put_u32(mdl, 240 + 4, 1); put_u32(mdl, 240 + 12, 16);
    const std::size_t model = 256;
    const std::string name = "triangle";
    std::copy(name.begin(), name.end(), mdl.begin() + static_cast<std::ptrdiff_t>(model));
    put_u32(mdl, model + 72, 1); put_u32(mdl, model + 76, 148);
    put_u32(mdl, model + 80, 3); put_u32(mdl, model + 84, 0);
    put_u32(mdl, model + 148 + 8, 3); put_u32(mdl, model + 148 + 12, 0);
    put_u32(mdl, 516, 128); put_u32(mdl, 580, 68);
    std::copy_n("red", 3, mdl.begin() + 644);
    std::copy_n("blue", 4, mdl.begin() + 648);
    put_u32(mdl, 656, 660);
    std::copy_n("models/test", 11, mdl.begin() + 660);
    put_u16(mdl, 672, 0); put_u16(mdl, 674, 1);
    write(dir / "tiny.mdl", mdl);

    Bytes vvd(64 + 12 + 3 * 48, 0);
    put_u32(vvd, 0, 0x56534449U); put_u32(vvd, 4, 4); put_u32(vvd, 8, checksum);
    put_u32(vvd, 12, 1); put_u32(vvd, 16, 3); put_u32(vvd, 48, 1); put_u32(vvd, 52, 64);
    put_u32(vvd, 56, 76);
    put_u32(vvd, 64, 0); put_u32(vvd, 68, 0); put_u32(vvd, 72, 3);
    const std::array<std::array<float, 3>, 3> positions{{{{0,0,0}}, {{1,0,0}}, {{0,1,0}}}};
    const std::array<std::array<float, 2>, 3> uvs{{{{0,0}}, {{1,0}}, {{0,1}}}};
    for (std::size_t i = 0; i < 3; ++i) {
        const auto base = 76 + i * 48;
        for (std::size_t k = 0; k < 3; ++k) put_f32(vvd, base + 16 + k * 4, positions[i][k]);
        put_f32(vvd, base + 28, 0); put_f32(vvd, base + 32, 0); put_f32(vvd, base + 36, 1);
        put_f32(vvd, base + 40, uvs[i][0]); put_f32(vvd, base + 44, uvs[i][1]);
    }
    write(dir / "tiny.vvd", vvd);

    Bytes vtx(131 + 27, 0);
    put_u32(vtx, 0, 7); put_u32(vtx, 16, checksum); put_u32(vtx, 20, 1);
    put_u32(vtx, 28, 1); put_u32(vtx, 32, 36);
    put_u32(vtx, 36, 1); put_u32(vtx, 40, 8);
    put_u32(vtx, 44, 1); put_u32(vtx, 48, 8);
    put_u32(vtx, 52, 1); put_u32(vtx, 56, 12);
    put_u32(vtx, 64, 1); put_u32(vtx, 68, 9);
    put_u32(vtx, 73, 3); put_u32(vtx, 77, 25);
    put_u32(vtx, 81, 3); put_u32(vtx, 85, 52);
    put_u32(vtx, 89, 1); put_u32(vtx, 93, 58);
    const std::array<std::size_t, 3> original_ids{0, 1, 2};
    for (std::size_t i = 0; i < 3; ++i) put_u16(vtx, 98 + i * 9 + 4, static_cast<std::uint16_t>(original_ids[i]));
    put_u16(vtx, 125, 0); put_u16(vtx, 127, 1); put_u16(vtx, 129, 2);
    put_u32(vtx, 131, 3); put_u32(vtx, 135, 0); put_u32(vtx, 139, 3); put_u32(vtx, 143, 0);
    vtx[131 + 18] = 1; // triangle list
    write(dir / "tiny.dx90.vtx", vtx);
}
}

// ---------------------------------------------------------------------------
// LS-004 regression tests: multi-mesh decoding (mesh stride 116), categorized
// load failures, VVD fixup reconstruction, instance transforms, and model
// path resolution rules. All fixtures are synthetic and built from the
// documented MDL/VVD/VTX layouts.
// ---------------------------------------------------------------------------
namespace {
void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

template <typename Function>
void expect_load_error(Function&& function, const char* expected_category) {
    try {
        function();
    } catch (const libresource::model::LoadError& error) {
        require(error.category() == expected_category,
                std::string("expected LoadError category '") + expected_category +
                    "' but got '" + error.category() + "' (" + error.what() + ")");
        return;
    } catch (const std::exception& error) {
        throw std::runtime_error(std::string("expected LoadError('") + expected_category +
                                 "') but caught std::runtime_error: " + error.what());
    }
    throw std::runtime_error(std::string("expected LoadError('") + expected_category +
                             "') but nothing was thrown");
}

// Two-mesh model: exercises the 116-byte mstudiomesh_t stride. With the old
// 112-byte figure the second mesh would be read from the wrong offset and the
// material/vertex assertions below fail silently.
void make_multi_mesh_files(const std::filesystem::path& dir) {
    constexpr std::uint32_t checksum = 0x12345678U;
    Bytes mdl(797, 0);
    put_u32(mdl, 0, 0x54534449U); put_u32(mdl, 4, 48); put_u32(mdl, 8, checksum);
    put_u32(mdl, 76, static_cast<std::uint32_t>(mdl.size()));
    put_u32(mdl, 204, 2); put_u32(mdl, 208, 636);   // textures
    put_u32(mdl, 212, 1); put_u32(mdl, 216, 764);   // one cdtexture entry
    put_u32(mdl, 220, 2); put_u32(mdl, 224, 2); put_u32(mdl, 228, 768); // 2 skinref, 2 families
    put_u32(mdl, 232, 1); put_u32(mdl, 236, 240);   // one body part
    // Body part @240: nummodels@4=1, modelindex@12=16 -> model @256.
    put_u32(mdl, 244, 1); put_u32(mdl, 252, 16);
    // Model @256: nummeshes@72=2, meshindex@76=148 -> meshes @404.
    const std::string model_name_text = "mesh2";
    std::copy(model_name_text.begin(), model_name_text.end(), mdl.begin() + 256);
    put_u32(mdl, 256 + 72, 2); put_u32(mdl, 256 + 76, 148);
    put_u32(mdl, 256 + 80, 6); put_u32(mdl, 256 + 84, 0);
    // Mesh 0 @404, mesh 1 @404+116=520 (116-byte stride).
    put_u32(mdl, 404, 0); put_u32(mdl, 404 + 8, 3); put_u32(mdl, 404 + 12, 0);
    put_u32(mdl, 520, 1); put_u32(mdl, 520 + 8, 3); put_u32(mdl, 520 + 12, 3);
    // Texture records @636 (name offset 140 -> "red") and @700 (offset 80 -> "blue").
    put_u32(mdl, 636, 140); put_u32(mdl, 700, 80);
    // cdtexture pointer array @764 -> string @785 ("models/test").
    put_u32(mdl, 764, 785);
    // Skin table @768: family 0 = {0, 1}, family 1 = {1, 0}.
    put_u16(mdl, 768, 0); put_u16(mdl, 770, 1);
    put_u16(mdl, 772, 1); put_u16(mdl, 774, 0);
    std::copy_n("red", 4, mdl.begin() + 776);
    std::copy_n("blue", 5, mdl.begin() + 780);
    std::copy_n("models/test", 12, mdl.begin() + 785);
    write(dir / "mesh2.mdl", mdl);

    // VVD: six vertices, no fixups, vertex data @64.
    Bytes vvd(64 + 6 * 48, 0);
    put_u32(vvd, 0, 0x56534449U); put_u32(vvd, 4, 4); put_u32(vvd, 8, checksum);
    put_u32(vvd, 12, 1); put_u32(vvd, 16, 6); put_u32(vvd, 48, 0);
    put_u32(vvd, 52, 0); put_u32(vvd, 56, 64); put_u32(vvd, 60, 64 + 6 * 48);
    const std::array<std::array<float, 3>, 6> positions{{{{0, 0, 0}}, {{1, 0, 0}}, {{0, 1, 0}},
                                                          {{5, 0, 0}}, {{6, 0, 0}}, {{7, 0, 0}}}};
    for (std::size_t i = 0; i < positions.size(); ++i) {
        const auto base = 64 + i * 48;
        for (std::size_t axis = 0; axis < 3; ++axis) put_f32(vvd, base + 16 + axis * 4, positions[i][axis]);
        put_f32(vvd, base + 28, 0); put_f32(vvd, base + 32, 0); put_f32(vvd, base + 36, 1);
        put_f32(vvd, base + 40, static_cast<float>(i % 2)); put_f32(vvd, base + 44, static_cast<float>(i / 2));
    }
    write(dir / "mesh2.vvd", vvd);

    // VTX with two meshes; group/vertex/index/strip buffers are laid out so
    // every relative offset lands on its record (see layout comments).
    Bytes vtx(252, 0);
    put_u32(vtx, 0, 7); put_u32(vtx, 16, checksum); put_u32(vtx, 20, 1);
    put_u32(vtx, 28, 1); put_u32(vtx, 32, 36);
    put_u32(vtx, 36, 1); put_u32(vtx, 40, 8);   // body part -> model @44
    put_u32(vtx, 44, 1); put_u32(vtx, 48, 8);   // model -> LOD @52
    put_u32(vtx, 52, 2); put_u32(vtx, 56, 12);  // LOD: two meshes @64
    put_u32(vtx, 64, 1); put_u32(vtx, 68, 18);  // mesh 0: group @82
    put_u32(vtx, 73, 1); put_u32(vtx, 77, 34);  // mesh 1: group @107
    put_u32(vtx, 82, 3); put_u32(vtx, 86, 50);  // group 0 verts @132
    put_u32(vtx, 90, 3); put_u32(vtx, 94, 104); // group 0 indices @186
    put_u32(vtx, 98, 1); put_u32(vtx, 102, 116);// group 0 strips @198
    put_u32(vtx, 107, 3); put_u32(vtx, 111, 52);// group 1 verts @159
    put_u32(vtx, 115, 3); put_u32(vtx, 119, 85);// group 1 indices @192
    put_u32(vtx, 123, 1); put_u32(vtx, 127, 118);// group 1 strips @225
    for (std::size_t group = 0; group < 2; ++group) {
        const auto vertex_base = 132 + group * 27;
        const auto index_base = 186 + group * 6;
        for (std::size_t i = 0; i < 3; ++i) {
            put_u16(vtx, vertex_base + i * 9 + 4, static_cast<std::uint16_t>(i)); // original mesh vert ids
            put_u16(vtx, index_base + i * 2, static_cast<std::uint16_t>(i));
        }
    }
    for (std::size_t strip = 0; strip < 2; ++strip) {
        const auto base = 198 + strip * 27;
        put_u32(vtx, base, 3); put_u32(vtx, base + 4, 0);
        put_u32(vtx, base + 8, 3); put_u32(vtx, base + 12, 0);
        vtx[base + 18] = 1; // triangle list
    }
    write(dir / "mesh2.dx90.vtx", vtx);
}

void test_multi_mesh_decode(const std::filesystem::path& dir) {
    const auto model = libresource::model::load_static_model(
        dir / "mesh2.mdl", dir / "mesh2.vvd", dir / "mesh2.dx90.vtx");
    require(model.meshes.size() == 2, "two-mesh model must decode both meshes");
    require(model.triangles == 2, "two-mesh model must produce two triangles");
    require(model.source_meshes == 2, "source mesh count mismatch");
    // Mesh stride regression detector: with a 112-byte mstudiomesh_t the
    // second mesh would be read from offset 516 (inside mesh 0's padding) and
    // these assertions fail.
    require(model.meshes[0].material_name == "red", "mesh 0 must resolve to texture red");
    require(model.meshes[1].material_name == "blue", "mesh 1 must resolve to texture blue");
    require(model.meshes[1].vertices.size() == 3, "mesh 1 must decode three vertices");
    require(model.meshes[1].vertices[0].position[0] == 5.0F &&
            model.meshes[1].vertices[2].position[0] == 7.0F,
            "mesh 1 vertices must map to VVD vertices 3..5");
    require(model.meshes[0].vertices[1].position[0] == 1.0F,
            "mesh 0 vertices must map to VVD vertices 0..2");
    require(model.meshes[0].indices == std::vector<std::uint32_t>({0, 1, 2}) &&
            model.meshes[1].indices == std::vector<std::uint32_t>({0, 1, 2}),
            "per-mesh index buffers must stay local");
    require(model.meshes[0].material_vmt_path == "materials/models/test/red.vmt" &&
            model.meshes[1].material_vmt_path == "materials/models/test/blue.vmt",
            "material VMT paths mismatch");
    // Skin family 1 swaps the two textures.
    const auto swapped = libresource::model::load_static_model(
        dir / "mesh2.mdl", dir / "mesh2.vvd", dir / "mesh2.dx90.vtx", 1);
    require(swapped.meshes[0].material_name == "blue" && swapped.meshes[1].material_name == "red",
            "skin family 1 must swap material slots");
}

void test_mdl44(const std::filesystem::path& dir) {
    // Independent MDL: body at 408, model at 424, mesh at 572, textures at 688.
    Bytes mdl(900, 0);
    put_u32(mdl, 0, 0x54534449); put_u32(mdl, 4, 44);
    put_u32(mdl, 8, 0x12345678); put_u32(mdl, 76, 900);
    put_u32(mdl, 204, 2); put_u32(mdl, 208, 688);
    put_u32(mdl, 212, 2); put_u32(mdl, 216, 816);
    put_u32(mdl, 220, 1); put_u32(mdl, 224, 2); put_u32(mdl, 228, 824);
    put_u32(mdl, 232, 1); put_u32(mdl, 236, 408);
    put_u32(mdl, 412, 1); put_u32(mdl, 420, 16);
    put_u32(mdl, 496, 1); put_u32(mdl, 500, 148); put_u32(mdl, 504, 3);
    put_u32(mdl, 576, 0xffffff6cU); put_u32(mdl, 580, 3);
    put_u32(mdl, 688, 140); put_u32(mdl, 752, 80);
    put_u32(mdl, 816, 865); put_u32(mdl, 820, 874);
    put_u16(mdl, 826, 1);
    std::copy_n("red", 4, mdl.begin() + 828);
    const std::string qualified = "materials/models/test/blue.VMT";
    std::copy(qualified.begin(), qualified.end(), mdl.begin() + 832);
    std::copy_n("missing", 8, mdl.begin() + 865);
    std::copy_n("models/test", 12, mdl.begin() + 874);
    auto read = [&](const char* name) {
        std::ifstream in(dir / name, std::ios::binary);
        return Bytes(std::istreambuf_iterator<char>(in), {});
    };
    auto vvd = read("tiny.vvd");
    auto vtx = read("tiny.dx90.vtx");
    auto decode = [&](unsigned skin = 0) {
        return libresource::model::load_static_model(mdl, vvd, vtx, skin);
    };
    require(decode().triangles == 1, "MDL 44 geometry");
    require(decode(1).meshes.front().material_vmt_path == "materials/models/test/blue.vmt");
    require(decode(3).meshes.front().material_name == "red", "invalid skin must default to zero");
    write(dir / "legacy.mdl", mdl);
    write(dir / "legacy.vvd", vvd);
    write(dir / "legacy.dx90.vtx", vtx);
    libresource::filesystem::GameFileSystem files;
    files.mount_game_directory(dir);
    const auto placed = libresource::model::load_static_prop_models(files, {{"legacy.mdl", {}, {}, 0}});
    require(placed.size() == 1 && placed.front().model->meshes.front().material_vmt_path ==
            "materials/models/test/red.vmt", "second cdtexture directory");
    auto reject = [&](Bytes& data, unsigned offset, unsigned value, const char* category) {
        const auto saved = data;
        put_u32(data, offset, value);
        expect_load_error([&] { (void)decode(); }, category);
        data = saved;
    };
    reject(mdl, 412, 0xffffffffU, "invalid-mdl");
    reject(mdl, 76, 600, "invalid-mdl"); // mesh extends past declared length
    reject(vtx, 48, 0, "invalid-offset");
    reject(mdl, 0, 0, "invalid-mdl-signature");
    reject(mdl, 4, 45, "unsupported-mdl-version");
    reject(mdl, 76, 901, "invalid-mdl");
    reject(mdl, 824, 7, "invalid-material");
    reject(mdl, 500, 0xffffffffU, "invalid-offset");
    reject(vvd, 0, 0, "invalid-vvd-signature");
    reject(vvd, 64, 1, "invalid-fixup");
    reject(vtx, 16, 0, "checksum-mismatch");
    reject(vtx, 44, 0, "invalid-vtx");
    reject(vtx, 44, 2, "invalid-vtx");
    put_u32(vtx, 20, 2); // global maximum may exceed the local count
    require(decode().triangles == 1);
    vtx[149] = 2;
    require(decode().meshes.front().indices == std::vector<std::uint32_t>({0, 1, 2}));
    vtx[149] = 3;
    expect_load_error([&] { (void)decode(); }, "invalid-strip");

    // Relocate the strip, append a fourth index, then test alternating
    // winding and degenerate connector suppression with a nonzero model base.
    vtx.insert(vtx.begin() + 131, 2, 0);
    put_u32(vtx, 81, 4); put_u32(vtx, 93, 60);
    put_u32(vtx, 133, 4); vtx[151] = 2;
    vvd.insert(vvd.begin() + 76, 48, 0);
    put_u32(vvd, 16, 4); put_u32(vvd, 72, 4);
    put_u32(mdl, 508, 48);
    const auto strip = decode();
    require(strip.meshes.front().vertices[1].position[0] == 1.0F);
    require(strip.meshes.front().indices == std::vector<std::uint32_t>({0, 1, 2, 2, 1, 0}));
    put_u16(vtx, 131, 2);
    require(decode().triangles == 1);
}

void test_negative_model_cases(const std::filesystem::path& dir) {
    const auto mdl_bytes = std::filesystem::path(dir / "mesh2.mdl");
    const auto vvd_bytes = std::filesystem::path(dir / "mesh2.vvd");
    const auto vtx_bytes = std::filesystem::path(dir / "mesh2.dx90.vtx");
    {   // Unsupported MDL version.
        Bytes mdl;
        { std::ifstream in(mdl_bytes, std::ios::binary);
          mdl = Bytes(std::istreambuf_iterator<char>(in), {}); }
        put_u32(mdl, 4, 49);
        const auto path = dir / "bad_version.mdl";
        write(path, mdl);
        expect_load_error([&] { (void)libresource::model::load_static_model(path, vvd_bytes, vtx_bytes); },
                          "unsupported-mdl-version");
    }
    {   // Unsupported VTX version.
        Bytes vtx;
        { std::ifstream in(vtx_bytes, std::ios::binary);
          vtx = Bytes(std::istreambuf_iterator<char>(in), {}); }
        put_u32(vtx, 0, 6);
        const auto path = dir / "bad_version.dx90.vtx";
        write(path, vtx);
        expect_load_error([&] { (void)libresource::model::load_static_model(mdl_bytes, vvd_bytes, path); },
                          "unsupported-vtx-version");
    }
    {   // Checksum mismatch between MDL and VVD.
        Bytes vvd;
        { std::ifstream in(vvd_bytes, std::ios::binary);
          vvd = Bytes(std::istreambuf_iterator<char>(in), {}); }
        put_u32(vvd, 8, 0xdeadbeefU);
        const auto path = dir / "bad_checksum.vvd";
        write(path, vvd);
        expect_load_error([&] { (void)libresource::model::load_static_model(mdl_bytes, path, vtx_bytes); },
                          "checksum-mismatch");
    }
    {   // Truncated VVD vertex data.
        Bytes vvd;
        { std::ifstream in(vvd_bytes, std::ios::binary);
          vvd = Bytes(std::istreambuf_iterator<char>(in), {}); }
        vvd.resize(100);
        const auto path = dir / "truncated.vvd";
        write(path, vvd);
        expect_load_error([&] { (void)libresource::model::load_static_model(mdl_bytes, path, vtx_bytes); },
                          "invalid-vvd");
    }
    {   // Missing companions through the path-based API.
        expect_load_error([&] {
            (void)libresource::model::load_static_model(mdl_bytes, dir / "absent.vvd", vtx_bytes);
        }, "missing-vvd");
        expect_load_error([&] {
            (void)libresource::model::load_static_model(dir / "absent.mdl", vvd_bytes, vtx_bytes);
        }, "missing-mdl");
        expect_load_error([&] {
            (void)libresource::model::load_static_model(mdl_bytes, vvd_bytes, dir / "absent.vtx");
        }, "missing-vtx");
    }
    {   // Strip index beyond the strip group vertex buffer.
        Bytes vtx;
        { std::ifstream in(vtx_bytes, std::ios::binary);
          vtx = Bytes(std::istreambuf_iterator<char>(in), {}); }
        put_u16(vtx, 186, 9); // group 0 first index
        const auto path = dir / "bad_strip.dx90.vtx";
        write(path, vtx);
        expect_load_error([&] { (void)libresource::model::load_static_model(mdl_bytes, vvd_bytes, path); },
                          "invalid-strip");
    }
    {   // VTX vertex referencing a mesh vertex that does not exist.
        Bytes vtx;
        { std::ifstream in(vtx_bytes, std::ios::binary);
          vtx = Bytes(std::istreambuf_iterator<char>(in), {}); }
        put_u16(vtx, 132 + 4, 99); // group 0 vertex 0 original mesh vertex id
        const auto path = dir / "bad_vertex_ref.dx90.vtx";
        write(path, vtx);
        expect_load_error([&] { (void)libresource::model::load_static_model(mdl_bytes, vvd_bytes, path); },
                          "invalid-index");
    }
    {   // Material slot outside the skin reference table.
        Bytes mdl;
        { std::ifstream in(mdl_bytes, std::ios::binary);
          mdl = Bytes(std::istreambuf_iterator<char>(in), {}); }
        put_u32(mdl, 404, 5); // mesh 0 material slot (table has 2 entries)
        const auto path = dir / "bad_material.mdl";
        write(path, mdl);
        expect_load_error([&] { (void)libresource::model::load_static_model(path, vvd_bytes, vtx_bytes); },
                          "invalid-material");
    }
    {   // Negative mesh offset inside the model record.
        Bytes mdl;
        { std::ifstream in(mdl_bytes, std::ios::binary);
          mdl = Bytes(std::istreambuf_iterator<char>(in), {}); }
        put_u32(mdl, 256 + 76, static_cast<std::uint32_t>(-1));
        const auto path = dir / "bad_mesh_offset.mdl";
        write(path, mdl);
        expect_load_error([&] { (void)libresource::model::load_static_model(path, vvd_bytes, vtx_bytes); },
                          "invalid-offset");
    }
    {   // Geometry with no triangles at all.
        Bytes vtx;
        { std::ifstream in(vtx_bytes, std::ios::binary);
          vtx = Bytes(std::istreambuf_iterator<char>(in), {}); }
        put_u32(vtx, 198, 0); // strip 0 index count
        put_u32(vtx, 225, 0); // strip 1 index count
        const auto path = dir / "empty_geometry.dx90.vtx";
        write(path, vtx);
        expect_load_error([&] { (void)libresource::model::load_static_model(mdl_bytes, vvd_bytes, path); },
                          "empty-geometry");
    }
}

// Builds a VVD whose fixup table reorders the raw vertex block.
Bytes make_fixup_vvd(std::uint32_t checksum, int lod0_vertices,
                     const std::vector<std::array<int, 3>>& fixups,
                     const std::vector<std::array<float, 3>>& raw_positions) {
    Bytes vvd(64 + static_cast<std::size_t>(fixups.size()) * 12 + raw_positions.size() * 48, 0);
    put_u32(vvd, 0, 0x56534449U); put_u32(vvd, 4, 4); put_u32(vvd, 8, checksum);
    put_u32(vvd, 12, 1); put_u32(vvd, 16, static_cast<std::uint32_t>(lod0_vertices));
    put_u32(vvd, 48, static_cast<std::uint32_t>(fixups.size()));
    const auto fixup_offset = 64;
    put_u32(vvd, 52, static_cast<std::uint32_t>(fixup_offset));
    const auto vertex_offset = fixup_offset + static_cast<int>(fixups.size()) * 12;
    put_u32(vvd, 56, static_cast<std::uint32_t>(vertex_offset));
    for (std::size_t i = 0; i < fixups.size(); ++i) {
        put_u32(vvd, fixup_offset + i * 12, static_cast<std::uint32_t>(fixups[i][0]));
        put_u32(vvd, fixup_offset + i * 12 + 4, static_cast<std::uint32_t>(fixups[i][1]));
        put_u32(vvd, fixup_offset + i * 12 + 8, static_cast<std::uint32_t>(fixups[i][2]));
    }
    for (std::size_t i = 0; i < raw_positions.size(); ++i) {
        const auto base = vertex_offset + static_cast<int>(i) * 48;
        for (std::size_t axis = 0; axis < 3; ++axis)
            put_f32(vvd, base + 16 + axis * 4, raw_positions[i][axis]);
        put_f32(vvd, base + 36, 1);
    }
    return vvd;
}

void test_vvd_fixup_cases(const std::filesystem::path& dir) {
    constexpr std::uint32_t checksum = 0x12345678U;
    // Fixup records concatenate in table order: LOD0 vertex 0 comes from raw
    // vertex 2, vertices 1..2 from raw vertices 0..1. Uses the 3-vertex tiny
    // model so the model vertex budget stays satisfied.
    auto vvd = make_fixup_vvd(checksum, 3,
        {{0, 2, 1}, {1, 0, 2}},
        {{{0, 0, 0}}, {{1, 0, 0}}, {{2, 0, 0}}});
    put_u32(vvd, 12, 2); // the second fixup references LOD 1
    put_u32(vvd, 20, 2);
    auto bad_lod = vvd;
    put_u32(bad_lod, 20, 1);
    write(dir / "bad_lod.vvd", bad_lod);
    expect_load_error([&] {
        (void)libresource::model::load_static_model(dir / "tiny.mdl", dir / "bad_lod.vvd",
                                                    dir / "tiny.dx90.vtx");
    }, "invalid-fixup");
    auto overlap = vvd;
    put_u32(overlap, 68, 1); // source 1 repeated, source 2 missing
    write(dir / "overlap.vvd", overlap);
    expect_load_error([&] {
        (void)libresource::model::load_static_model(dir / "tiny.mdl", dir / "overlap.vvd",
                                                    dir / "tiny.dx90.vtx");
    }, "invalid-fixup");
    const auto path = dir / "fixup.vvd";
    write(path, vvd);
    const auto model = libresource::model::load_static_model(
        dir / "tiny.mdl", path, dir / "tiny.dx90.vtx");
    require(model.meshes[0].vertices[0].position[0] == 2.0F &&
            model.meshes[0].vertices[1].position[0] == 0.0F &&
            model.meshes[0].vertices[2].position[0] == 1.0F,
            "VVD fixups must reconstruct LOD0 vertices in table order");
    {   // Fixup source range beyond the vertex block.
        const auto bad = make_fixup_vvd(checksum, 3, {{0, 2, 2}},
            {{{0, 0, 0}}, {{1, 0, 0}}, {{2, 0, 0}}});
        const auto bad_path = dir / "fixup_range.vvd";
        write(bad_path, bad);
        expect_load_error([&] {
            (void)libresource::model::load_static_model(dir / "tiny.mdl", bad_path,
                                                        dir / "tiny.dx90.vtx");
        }, "invalid-fixup");
    }
    {   // Fixups that do not cover every LOD0 vertex. The LOD0 block must
        // still be present so the failure comes from coverage, not truncation.
        const auto bad = make_fixup_vvd(checksum, 4, {{0, 0, 2}},
            {{{0, 0, 0}}, {{1, 0, 0}}, {{2, 0, 0}}, {{3, 0, 0}}});
        const auto bad_path = dir / "fixup_coverage.vvd";
        write(bad_path, bad);
        expect_load_error([&] {
            (void)libresource::model::load_static_model(dir / "tiny.mdl", bad_path,
                                                        dir / "tiny.dx90.vtx");
        }, "invalid-fixup");
    }
}

void test_append_transforms() {
    using libresource::model::StaticModel;
    using libresource::model::Mesh;
    StaticModel unit;
    Mesh mesh;
    mesh.name = "unit";
    mesh.material_name = "unitmat";
    mesh.vertices = {
        {{1.0F, 0.0F, 0.0F}, {0.0F, 0.0F, 1.0F}, {0.0F, 0.0F}},
        {{0.0F, 1.0F, 0.0F}, {0.0F, 0.0F, 1.0F}, {0.0F, 0.0F}},
        {{0.0F, 0.0F, 1.0F}, {0.0F, 0.0F, 1.0F}, {0.0F, 0.0F}},
    };
    mesh.indices = {0, 1, 2};
    unit.meshes.push_back(mesh);
    unit.triangles = 1;
    unit.body_parts = 1;
    unit.source_meshes = 1;
    const auto shared = std::make_shared<const StaticModel>(unit);

    const auto place = [&](const std::array<float, 3>& origin,
                           const std::array<float, 3>& angles) {
        libresource::bsp::TriangleMesh world;
        libresource::model::append_placed_models(
            world, {libresource::model::PlacedModel{"unit", origin, angles, shared}});
        require(world.vertices.size() == 3, "placement must append the model vertices");
        return world.vertices;
    };

    {   // Identity.
        const auto vertices = place({0, 0, 0}, {0, 0, 0});
        require(vertices[0].position[0] == 1.0F && vertices[1].position[1] == 1.0F &&
                vertices[2].position[2] == 1.0F, "identity placement must not move vertices");
    }
    {   // Translation only.
        const auto vertices = place({10, 20, 30}, {0, 0, 0});
        require(vertices[0].position[0] == 11.0F && vertices[0].position[1] == 20.0F &&
                vertices[0].position[2] == 30.0F &&
                vertices[1].position[0] == 10.0F && vertices[1].position[1] == 21.0F &&
                vertices[2].position[2] == 31.0F, "translation must offset every axis");
    }
    {   // Yaw +90 degrees: +X turns to +Y, +Y turns to -X (Source AngleMatrix).
        const auto vertices = place({0, 0, 0}, {0, 90, 0});
        require(std::abs(vertices[0].position[0]) < 1.0e-5F &&
                std::abs(vertices[0].position[1] - 1.0F) < 1.0e-5F &&
                std::abs(vertices[0].position[2]) < 1.0e-5F, "yaw 90 must map +X to +Y");
        require(std::abs(vertices[1].position[0] + 1.0F) < 1.0e-5F &&
                std::abs(vertices[1].position[1]) < 1.0e-5F, "yaw 90 must map +Y to -X");
        require(std::abs(vertices[2].position[2] - 1.0F) < 1.0e-5F,
                "yaw 90 must keep +Z");
    }
    {   // Pitch +90 degrees: (x, y, z) -> (z, y, -x); +X points down (-Z).
        const auto vertices = place({0, 0, 0}, {90, 0, 0});
        require(std::abs(vertices[0].position[2] + 1.0F) < 1.0e-5F &&
                std::abs(vertices[0].position[0]) < 1.0e-5F,
                "pitch 90 must map +X to -Z");
        require(std::abs(vertices[2].position[0] - 1.0F) < 1.0e-5F,
                "pitch 90 must map +Z to +X");
    }
    {   // Roll +90 degrees: (x, y, z) -> (x, -z, y); +Y points up (+Z).
        const auto vertices = place({0, 0, 0}, {0, 0, 90});
        require(std::abs(vertices[1].position[2] - 1.0F) < 1.0e-5F &&
                std::abs(vertices[1].position[1]) < 1.0e-5F,
                "roll 90 must map +Y to +Z");
        require(std::abs(vertices[2].position[1] + 1.0F) < 1.0e-5F,
                "roll 90 must map +Z to -Y");
    }
    {   // Combined pitch/yaw/roll checked against an independent transcription
        // of the engine's AngleMatrix (source-sdk-2013 src/mathlib/
        // mathlib_base.cpp): matrix = (YAW * PITCH) * ROLL.
        const float pitch = 30.0F, yaw = 45.0F, roll = 15.0F;
        const auto rad = [](float degrees) { return degrees * 3.14159265358979323846F / 180.0F; };
        const float sp = std::sin(rad(pitch)), cp = std::cos(rad(pitch));
        const float sy = std::sin(rad(yaw)), cy = std::cos(rad(yaw));
        const float sr = std::sin(rad(roll)), cr = std::cos(rad(roll));
        const std::array<std::array<float, 4>, 3> matrix{{
            {{cp * cy, sp * sr * cy - cr * sy, sp * cr * cy + sr * sy, 0.0F}},
            {{cp * sy, sp * sr * sy + cr * cy, sp * cr * sy - sr * cy, 0.0F}},
            {{-sp, sr * cp, cr * cp, 0.0F}},
        }};
        const auto vertices = place({1, 2, 3}, {pitch, yaw, roll});
        const std::array<std::array<float, 3>, 3> inputs{{
            {{1, 0, 0}}, {{0, 1, 0}}, {{0, 0, 1}},
        }};
        for (std::size_t row = 0; row < 3; ++row) {
            for (std::size_t column = 0; column < 3; ++column) {
                const auto expected = matrix[column][0] * inputs[row][0] +
                    matrix[column][1] * inputs[row][1] + matrix[column][2] * inputs[row][2] +
                    (column == 0 ? 1.0F : column == 1 ? 2.0F : 3.0F);
                require(std::abs(vertices[row].position[column] - expected) < 1.0e-4F,
                        "combined rotation must match engine AngleMatrix");
            }
        }
    }
    {   // Two placements of the same shared model: indices rebased, shared
        // material deduplicated into a single slot.
        libresource::bsp::TriangleMesh world;
        libresource::model::append_placed_models(world, {
            libresource::model::PlacedModel{"a", {0, 0, 0}, {0, 0, 0}, shared},
            libresource::model::PlacedModel{"b", {5, 0, 0}, {0, 0, 0}, shared},
        });
        require(world.vertices.size() == 6 && world.faces.size() == 2,
                "both placements must be appended");
        require(world.faces[1].first_index == 3, "second placement indices must be rebased");
        require(world.indices == std::vector<std::uint32_t>({0, 1, 2, 3, 4, 5}),
                "appended index buffers must chain");
        require(world.materials.size() == 1 && world.materials[0].name == "unitmat",
                "identical model materials must share one slot");
        require(world.vertices[3].position[0] == 6.0F,
                "second placement must apply its own origin");
    }
    {   // A model material that already exists in the world reuses its slot.
        // Material slots dedupe by VMT path when present, otherwise by name.
        libresource::bsp::TriangleMesh world;
        world.materials.push_back({"unitmat", ""});
        libresource::model::append_placed_models(
            world, {libresource::model::PlacedModel{"a", {0, 0, 0}, {0, 0, 0}, shared}});
        require(world.materials.size() == 1 && world.faces[0].material_index == 0,
                "existing world material slot must be reused");
    }
}

void test_path_and_companion_resolution(const std::filesystem::path& dir) {
    namespace fs = std::filesystem;
    const auto root = dir / "game_root";
    fs::create_directories(root / "models");
    for (const char* suffix : {".mdl", ".vvd", ".dx90.vtx"})
        fs::copy_file(dir / (std::string("tiny") + suffix), root / "models" / (std::string("tiny") + suffix));
    libresource::filesystem::GameFileSystem files;
    files.mount_game_directory(root);

    const auto place_and_count = [&](const std::vector<libresource::bsp::StaticPropInstance>& props,
                                     libresource::model::StaticPropLoadStats* stats_out = nullptr) {
        libresource::model::StaticPropLoadStats stats;
        const auto placed = libresource::model::load_static_prop_models(files, props, {}, &stats);
        if (stats_out) *stats_out = stats;
        return placed;
    };
    {   // Missing "models/" prefix is retried.
        const std::vector<libresource::bsp::StaticPropInstance> props{
            {"tiny.mdl", {0, 0, 0}, {0, 0, 0}, 0}};
        libresource::model::StaticPropLoadStats stats;
        const auto placed = place_and_count(props, &stats);
        require(placed.size() == 1 && stats.unique_models_loaded == 1,
                "dictionary entry without models/ prefix must resolve");
    }
    {   // Missing extension is appended; backslash separators normalize.
        const std::vector<libresource::bsp::StaticPropInstance> props{
            {"models/tiny", {0, 0, 0}, {0, 0, 0}, 0},
            {"models\\tiny.mdl", {1, 0, 0}, {0, 0, 0}, 0}};
        libresource::model::StaticPropLoadStats stats;
        const auto placed = place_and_count(props, &stats);
        require(placed.size() == 2 && stats.unique_requests == 2 &&
                stats.unique_models_loaded == 2 && stats.skipped_instances == 0,
                "extension-less and backslash paths must both resolve");
    }
    {   // Wrong extension and doubled .mdl are rejected as invalid paths.
        for (const char* bad : {"models/tiny.phy", "models/tiny.mdl.mdl"}) {
            const std::vector<libresource::bsp::StaticPropInstance> props{
                {bad, {0, 0, 0}, {0, 0, 0}, 0}};
            libresource::model::StaticPropLoadStats stats;
            const auto placed = place_and_count(props, &stats);
            require(placed.empty() && stats.unique_models_failed == 1 && stats.skipped_instances == 1,
                    "invalid model path must fail its single request");
        }
    }
    {   // Partial failure accounting: every instance is either placed or skipped.
        const std::vector<libresource::bsp::StaticPropInstance> props{
            {"tiny.mdl", {0, 0, 0}, {0, 0, 0}, 0},
            {"missing_one.mdl", {1, 0, 0}, {0, 0, 0}, 0},
            {"missing_one.mdl", {2, 0, 0}, {0, 0, 0}, 0}, // duplicate request
            {"missing_two.mdl", {3, 0, 0}, {0, 0, 0}, 0}};
        libresource::model::StaticPropLoadStats stats;
        const auto placed = place_and_count(props, &stats);
        require(stats.instances_found == 4 && stats.unique_requests == 3,
                "request accounting mismatch");
        require(stats.unique_models_loaded == 1 && stats.unique_models_failed == 2,
                "unique model accounting mismatch");
        require(placed.size() == 1 && stats.placed_instances == 1 &&
                stats.skipped_instances == 3,
                "placed + skipped must account for every instance");
    }
    {   // VTX companion fallback: .dx70.vtx is accepted when .dx90 is absent.
        const auto fallback_root = dir / "fallback_root";
        fs::create_directories(fallback_root / "models");
        fs::copy_file(dir / "tiny.mdl", fallback_root / "models" / "tiny.mdl");
        fs::copy_file(dir / "tiny.vvd", fallback_root / "models" / "tiny.vvd");
        fs::copy_file(dir / "tiny.dx90.vtx", fallback_root / "models" / "tiny.dx70.vtx");
        libresource::filesystem::GameFileSystem fallback_files;
        fallback_files.mount_game_directory(fallback_root);
        const std::vector<libresource::bsp::StaticPropInstance> props{
            {"tiny.mdl", {0, 0, 0}, {0, 0, 0}, 0}};
        const auto placed = libresource::model::load_static_prop_models(fallback_files, props);
        require(placed.size() == 1, "dx70 VTX companion must be probed as a fallback");
    }
    {   // The VXD (sw) and plain .vtx suffixes are probed too.
        const auto sw_root = dir / "sw_root";
        fs::create_directories(sw_root / "models");
        fs::copy_file(dir / "tiny.mdl", sw_root / "models" / "tiny.mdl");
        fs::copy_file(dir / "tiny.vvd", sw_root / "models" / "tiny.vvd");
        fs::copy_file(dir / "tiny.dx90.vtx", sw_root / "models" / "tiny.sw.vtx");
        libresource::filesystem::GameFileSystem sw_files;
        sw_files.mount_game_directory(sw_root);
        const std::vector<libresource::bsp::StaticPropInstance> props{
            {"tiny.mdl", {0, 0, 0}, {0, 0, 0}, 0}};
        const auto placed = libresource::model::load_static_prop_models(sw_files, props);
        require(placed.size() == 1, "sw VTX companion must be probed as a fallback");
    }
}
} // namespace

int main() {
    const auto dir = std::filesystem::temp_directory_path() / "libresource_model_tests";
    std::filesystem::create_directories(dir);
    make_files(dir);
    const auto model = libresource::model::load_static_model(dir / "tiny.mdl", dir / "tiny.vvd", dir / "tiny.dx90.vtx");
    require(model.body_parts == 1);
    require(model.source_meshes == 1);
    require(model.meshes.size() == 1);
    require(model.triangles == 1);
    require(model.meshes[0].vertices.size() == 3);
    require(model.meshes[0].indices == std::vector<std::uint32_t>({0, 1, 2}));
    require(model.meshes[0].vertices[1].position[0] == 1.0F);
    require(model.meshes[0].vertices[2].uv[1] == 1.0F);
    require(model.meshes[0].material_name == "red");
    require(model.meshes[0].material_vmt_path == "materials/models/test/red.vmt");
    const auto blue_skin = libresource::model::load_static_model(dir / "tiny.mdl", dir / "tiny.vvd", dir / "tiny.dx90.vtx", 1);
    require(blue_skin.meshes[0].material_name == "blue");
    libresource::filesystem::GameFileSystem game_files;
    game_files.mount_game_directory(dir);
    const libresource::bsp::StaticPropInstance source_prop{"tiny.mdl", {10, 20, 30}, {0, 90, 0}, 0};
    const auto loaded_props = libresource::model::load_static_prop_models(game_files, {source_prop});
    require(loaded_props.size() == 1 && loaded_props[0].model->triangles == 1);
    auto frame = source_prop;
    libresource::bsp::TriangleMesh frame_scene;
    frame.owner = frame_scene.entities.add({});
    const auto frame_models = libresource::model::load_static_prop_models(game_files, {frame});
    libresource::model::append_placed_models(frame_scene, frame_models);
    require(frame_scene.faces.at(0).owner == frame.owner);
    std::ifstream mdl_input(dir / "tiny.mdl", std::ios::binary);
    Bytes articulated(std::istreambuf_iterator<char>(mdl_input), {});
    mdl_input.close();
    put_u32(articulated, 156, 5);
    write(dir / "jointed.mdl", articulated);
    std::filesystem::copy_file(dir / "tiny.vvd", dir / "jointed.vvd", std::filesystem::copy_options::overwrite_existing);
    std::filesystem::copy_file(dir / "tiny.dx90.vtx", dir / "jointed.dx90.vtx", std::filesystem::copy_options::overwrite_existing);
    frame.model_path = "jointed.mdl";
    require(libresource::model::load_static_prop_models(game_files, {frame}).empty());
    auto second_skin_prop = source_prop;
    second_skin_prop.skin = 1;
    second_skin_prop.lighting.origin = std::array<float, 3>{15, 25, 35};
    second_skin_prop.origin[0] = 42.0F;
    const std::vector<libresource::bsp::StaticPropInstance> repeated_props{
        source_prop, second_skin_prop, source_prop, source_prop};
    const auto parallel_props = libresource::model::load_static_prop_models(game_files, repeated_props);
    require(parallel_props.size() == repeated_props.size());
    require(parallel_props[0].model == parallel_props[2].model &&
           parallel_props[0].model == parallel_props[3].model);
    require(parallel_props[0].model != parallel_props[1].model);
    require(parallel_props[0].model->meshes[0].material_name == "red" &&
           parallel_props[1].model->meshes[0].material_name == "blue");
    require(parallel_props[1].origin[0] == 42.0F);
    require(parallel_props[1].lighting.origin == second_skin_prop.lighting.origin &&
            !parallel_props[0].lighting.origin);
    const auto obj = dir / "tiny.obj";
    libresource::model::write_obj(model, obj);
    std::ifstream output(obj);
    const std::string contents((std::istreambuf_iterator<char>(output)), std::istreambuf_iterator<char>());
    require(contents.find("f 1/1/1 2/2/2 3/3/3") != std::string::npos);
    require(contents.find("vt 0 1") != std::string::npos);
    require(contents.find("usemtl red") != std::string::npos);

    auto shared_model = std::make_shared<const libresource::model::StaticModel>(model);
    libresource::model::PlacedModel placed{"test_prop", {10, 20, 30}, {0, 90, 0}, shared_model};
    libresource::bsp::TriangleMesh combined_mesh;
    combined_mesh.materials.push_back({"world", "materials/world.vmt"});
    libresource::model::append_placed_models(combined_mesh, {placed});
    require(combined_mesh.vertices.size() == 3 && combined_mesh.indices == std::vector<std::uint32_t>({0, 1, 2}));
    require(combined_mesh.vertices[1].position[0] == 10.0F && combined_mesh.vertices[1].position[1] == 21.0F);
    require(combined_mesh.faces.size() == 1 && combined_mesh.faces[0].material_index == 1);
    require(combined_mesh.materials.size() == 2 && combined_mesh.materials[1].name == "red");
    require(combined_mesh.stats.triangles == 1 && combined_mesh.stats.rendered_faces == 1);
    libresource::bsp::TriangleMesh empty_world;
    const auto scene_path = dir / "scene.obj";
    const std::unordered_map<std::string, std::string> texture_bindings{{"materials/models/test/red.vmt", "scene_textures/red.ppm"}};
    libresource::model::write_scene_obj(empty_world, {placed}, scene_path, texture_bindings);
    std::ifstream scene_file(scene_path);
    const std::string scene_contents((std::istreambuf_iterator<char>(scene_file)), std::istreambuf_iterator<char>());
    require(scene_contents.find("v 10 21 30") != std::string::npos);
    require(scene_contents.find("usemtl mdl_red") != std::string::npos);
    require(scene_contents.find("f 1/1/1 2/2/2 3/3/3") != std::string::npos);
    std::ifstream mtl_file(dir / "scene.mtl");
    const std::string mtl_contents((std::istreambuf_iterator<char>(mtl_file)), std::istreambuf_iterator<char>());
    require(mtl_contents.find("newmtl mdl_red") != std::string::npos);
    require(mtl_contents.find("map_Kd scene_textures/red.ppm") != std::string::npos);

    std::filesystem::create_directories(dir / "materials" / "models" / "test");
    { std::ofstream vmt(dir / "materials/models/test/red.vmt"); vmt << R"(VertexLitGeneric { "$basetexture" "models/test/red" })"; }
    Bytes vtf(80, 0);
    vtf[0] = 'V'; vtf[1] = 'T'; vtf[2] = 'F'; vtf[3] = 0;
    put_u32(vtf, 4, 7); put_u32(vtf, 8, 2); put_u32(vtf, 12, 80);
    put_u16(vtf, 16, 1); put_u16(vtf, 18, 1); put_u16(vtf, 24, 1);
    put_u32(vtf, 52, 0); vtf[56] = 1; put_u32(vtf, 57, 0xffffffffU); put_u16(vtf, 63, 1);
    vtf.insert(vtf.end(), {255, 0, 0, 255});
    write(dir / "materials/models/test/red.vtf", vtf);
    auto blue_vtf = vtf;
    blue_vtf[blue_vtf.size() - 4] = 0; blue_vtf[blue_vtf.size() - 3] = 0;
    blue_vtf[blue_vtf.size() - 2] = 255;
    write(dir / "materials/models/test/blue.vtf", blue_vtf);
    { std::ofstream vmt(dir / "materials/models/test/transition.vmt");
      vmt << R"(WorldVertexTransition { "$basetexture" "models/test/red" "$basetexture2" "models/test/blue" })"; }
    { std::ofstream vmt(dir / "materials/models/test/alpha_test.vmt");
      vmt << R"(Patch { "include" "materials/models/test/red.vmt" "replace" { "$alphatest" "1" "$alphatestreference" "0.3" } })"; }
    { std::ofstream vmt(dir / "materials/models/test/alpha_test_unlit.vmt");
      vmt << R"(UnlitGeneric { "$basetexture" "models/test/red" "$alphatest" "1" })"; }
    { std::ofstream vmt(dir / "materials/models/test/alpha_test_lightmapped.vmt");
      vmt << R"(LightmappedGeneric { "$basetexture" "models/test/red" "$alphatest" "1" })"; }
    { std::ofstream vmt(dir / "materials/models/test/translucent.vmt");
      vmt << R"(LightmappedGeneric { "$basetexture" "models/test/red" "$translucent" "1" })"; }
    auto render_mesh = empty_world;
    libresource::model::append_placed_models(render_mesh, {placed});
    const auto render_textures = libresource::model::load_scene_material_textures(render_mesh, game_files);
    require(render_textures.size() == 1 && render_textures[0].width == 1 && render_textures[0].height == 1);
    require(render_textures[0].pixels[0] == 255 && render_textures[0].pixels[1] == 0 &&
           render_textures[0].pixels[2] == 0 && render_textures[0].pixels[3] == 255);
    libresource::bsp::TriangleMesh parallel_material_mesh;
    for (unsigned i = 0; i < 8; ++i)
        parallel_material_mesh.materials.push_back({"red_" + std::to_string(i), "materials/models/test/red.vmt"});
    std::vector<std::size_t> material_progress;
    const auto parallel_textures = libresource::model::load_scene_material_texture_sets(
        parallel_material_mesh, game_files, [&](std::size_t completed, std::size_t total) {
            require(total == 8);
            material_progress.push_back(completed);
        });
    require(parallel_textures.base.size() == 8 && material_progress.size() == 10 &&
           material_progress.front() == 0 && material_progress.back() == 8);
    for (std::size_t i = 1; i < material_progress.size(); ++i)
        require(material_progress[i] >= material_progress[i - 1]);
    for (const auto& image : parallel_textures.base)
        require(image.pixels == std::vector<std::uint8_t>({255, 0, 0, 255}));
    libresource::bsp::TriangleMesh transition_mesh;
    transition_mesh.materials.push_back({"transition", "materials/models/test/transition.vmt"});
    const auto transition_textures = libresource::model::load_scene_material_texture_sets(transition_mesh, game_files);
    require(transition_textures.base.size() == 1 && transition_textures.secondary.size() == 1 &&
           transition_textures.secondary[0].has_value());
    require(transition_textures.base[0].pixels[0] == 255 && transition_textures.base[0].pixels[2] == 0 &&
           transition_textures.secondary[0]->pixels[0] == 0 && transition_textures.secondary[0]->pixels[2] == 255);
    auto mip_vtf = vtf;
    put_u16(mip_vtf, 16, 2);
    mip_vtf[56] = 2;
    mip_vtf.insert(mip_vtf.end(), {0, 0, 255, 255, 0, 0, 255, 255});
    write(dir / "materials/models/test/mips.vtf", mip_vtf);
    { std::ofstream vmt(dir / "materials/models/test/mips.vmt");
      vmt << R"(WorldVertexTransition { "$basetexture" "models/test/mips" "$basetexture2" "models/test/mips" })"; }
    libresource::bsp::TriangleMesh mip_mesh;
    mip_mesh.materials.push_back({"mips", "materials/models/test/mips.vmt"});
    const auto mip_set = libresource::model::load_offscreen_materials(mip_mesh, game_files);
    require(mip_set.base.at(0).mip_count() == 2 && mip_set.base[0].pixels[2] == 255 &&
            mip_set.base[0].lower_mips[0][0] == 255 && mip_set.secondary.at(0).value().mip_count() == 2);
    libresource::bsp::TriangleMesh alpha_test_mesh;
    alpha_test_mesh.materials.push_back({"alpha_test", "materials/models/test/alpha_test.vmt"});
    const auto alpha_test_textures = libresource::model::load_scene_material_texture_sets(alpha_test_mesh, game_files);
    require(alpha_test_textures.alpha_test == std::vector<std::uint8_t>{1} &&
           alpha_test_textures.alpha_test_reference == std::vector<float>{0.3F});
    libresource::bsp::TriangleMesh alpha_test_unlit_mesh;
    alpha_test_unlit_mesh.materials.push_back({"alpha_test_unlit", "materials/models/test/alpha_test_unlit.vmt"});
    const auto alpha_test_unlit_textures =
        libresource::model::load_scene_material_texture_sets(alpha_test_unlit_mesh, game_files);
    require(alpha_test_unlit_textures.alpha_test == std::vector<std::uint8_t>{1} &&
           alpha_test_unlit_textures.alpha_test_reference == std::vector<float>{0.7F});
    using libresource::model::MaterialLighting;
    require(alpha_test_unlit_textures.lighting == std::vector{MaterialLighting::unlit});
    { std::ofstream vmt(dir / "materials/models/test/glow.vmt");
      vmt << R"(VertexLitGeneric { "$basetexture" "models/test/red" "$selfillum" "1" })"; }
    { std::ofstream vmt(dir / "materials/models/test/glow_mask.vmt");
      vmt << R"(VertexLitGeneric { "$basetexture" "models/test/red" "$selfillum" "1" "$selfillummask" "mask" })"; }
    libresource::bsp::TriangleMesh glow_mesh;
    glow_mesh.materials = {{"glow", "materials/models/test/glow.vmt"},
                           {"glow_mask", "materials/models/test/glow_mask.vmt"}};
    const auto glow = libresource::model::load_offscreen_materials(glow_mesh, game_files);
    require(glow.lighting == std::vector{MaterialLighting::self_illum_alpha, MaterialLighting::scene});
    libresource::bsp::TriangleMesh alpha_test_lightmapped_mesh;
    alpha_test_lightmapped_mesh.materials.push_back(
        {"alpha_test_lightmapped", "materials/models/test/alpha_test_lightmapped.vmt"});
    const auto alpha_test_lightmapped_textures =
        libresource::model::load_scene_material_texture_sets(alpha_test_lightmapped_mesh, game_files);
    require(alpha_test_lightmapped_textures.alpha_test == std::vector<std::uint8_t>{1} &&
           alpha_test_lightmapped_textures.alpha_test_reference == std::vector<float>{0.0F});
    libresource::bsp::TriangleMesh translucent_mesh;
    translucent_mesh.materials.push_back({"translucent", "materials/models/test/translucent.vmt"});
    const auto translucent_textures = libresource::model::load_scene_material_texture_sets(translucent_mesh, game_files);
    require(translucent_textures.translucent == std::vector<std::uint8_t>{1});
    { std::ofstream vmt(dir / "materials/models/test/no_diffuse.vmt");
      vmt << R"(LightmappedGeneric { "$surfaceprop" "concrete" })"; }
    { std::ofstream vmt(dir / "materials/models/test/render_target.vmt");
      vmt << R"(VertexLitGeneric { "$basetexture" "_rt_Camera" })"; }
    { std::ofstream vmt(dir / "materials/models/test/secondary.vmt");
      vmt << R"(WorldVertexTransition { "$basetexture2" "models/test/red" })"; }
    { std::ofstream vmt(dir / "materials/models/test/patch.vmt");
      vmt << R"(Patch { "include" "materials/models/test/red.vmt" "replace" { "$surfaceprop" "metal" } })"; }
    { std::ofstream vmt(dir / "materials/models/test/water.vmt");
      vmt << R"(Water { "$bumpmap" "nature/water_normal" "$refracttexture" "_rt_WaterRefraction" })"; }
    libresource::bsp::TriangleMesh untextured_mesh;
    untextured_mesh.materials = {{"no_vmt", ""}, {"no_diffuse", "materials/models/test/no_diffuse.vmt"},
                                 {"render_target", "materials/models/test/render_target.vmt"},
                                 {"water", "materials/models/test/water.vmt"}};
    const auto fallback_textures = libresource::model::load_scene_material_textures(untextured_mesh, game_files);
    require(fallback_textures.size() == 4);
    for (const auto& image : fallback_textures)
        require(image.pixels == std::vector<std::uint8_t>({255, 255, 255, 255}));
    libresource::bsp::TriangleMesh secondary_mesh;
    secondary_mesh.materials.push_back({"secondary", "materials/models/test/secondary.vmt"});
    const auto secondary_texture = libresource::model::load_scene_material_textures(secondary_mesh, game_files);
    require(secondary_texture.size() == 1 && secondary_texture[0].pixels[0] == 255 &&
           secondary_texture[0].pixels[1] == 0 && secondary_texture[0].pixels[2] == 0);
    libresource::bsp::TriangleMesh patch_mesh;
    patch_mesh.materials.push_back({"patch", "materials/models/test/patch.vmt"});
    const auto patch_texture = libresource::model::load_scene_material_textures(patch_mesh, game_files);
    require(patch_texture.size() == 1 && patch_texture[0].pixels[0] == 255 &&
           patch_texture[0].pixels[1] == 0 && patch_texture[0].pixels[2] == 0);
    const auto textured_scene_path = dir / "textured_scene.obj";
    const auto texture_count = libresource::model::export_textured_scene_obj(empty_world, {placed}, game_files,
                                                                              textured_scene_path);
    require(texture_count == 1);
    std::ifstream textured_mtl(dir / "textured_scene.mtl");
    const std::string textured_mtl_contents((std::istreambuf_iterator<char>(textured_mtl)), std::istreambuf_iterator<char>());
    require(textured_mtl_contents.find("map_Kd textured_scene_textures/texture_0.ppm") != std::string::npos);
    std::ifstream texture_ppm(dir / "textured_scene_textures" / "texture_0.ppm", std::ios::binary);
    std::string actual_header(11, '\0');
    texture_ppm.read(actual_header.data(), static_cast<std::streamsize>(actual_header.size()));
    require(actual_header == "P6\n1 1\n255\n");

    make_multi_mesh_files(dir);
    test_multi_mesh_decode(dir);
    test_mdl44(dir);
    test_negative_model_cases(dir);
    test_vvd_fixup_cases(dir);
    test_append_transforms();
    test_path_and_companion_resolution(dir);

    bool rejected = false;
    auto vtx = std::filesystem::path(dir / "tiny.dx90.vtx");
    Bytes bad(1, 0);
    write(vtx, bad);
    try { (void)libresource::model::load_static_model(dir / "tiny.mdl", dir / "tiny.vvd", vtx); }
    catch (const std::runtime_error&) { rejected = true; }
    require(rejected);
    std::filesystem::remove_all(dir);
}
