#include "libresource/model/studio_model.hpp"
#include "libresource/model/scene.hpp"
#include "libresource/filesystem/game_filesystem.hpp"

#include <algorithm>
#include <array>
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
    auto second_skin_prop = source_prop;
    second_skin_prop.skin = 1;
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

    bool rejected = false;
    auto vtx = std::filesystem::path(dir / "tiny.dx90.vtx");
    Bytes bad(1, 0);
    write(vtx, bad);
    try { (void)libresource::model::load_static_model(dir / "tiny.mdl", dir / "tiny.vvd", vtx); }
    catch (const std::runtime_error&) { rejected = true; }
    require(rejected);
    std::filesystem::remove_all(dir);
}
