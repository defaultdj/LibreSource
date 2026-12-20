#include "libresource/filesystem/game_filesystem.hpp"
#include "libresource/model/scene.hpp"
#include "libresource/render/realtime_scene.hpp"

#include <chrono>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
void require(bool valid, const char* message) {
    if (!valid) throw std::runtime_error(message);
}
}

int main() {
    using namespace libresource;
    using model::WaterSide;
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() /
        ("libresource-water-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    if (!fs::create_directory(root)) return 1;
    try {
        const auto dir = root / "materials";
        fs::create_directory(dir);
        std::ofstream(dir / "pool.vmt") << R"(Water {
            "$fogcolor" "{40 80 100}" "$abovewater" "1" "$bottommaterial" "inside"
            "$normalmap" "missing" "$alpha" "0.5" })";
        std::ofstream(dir / "patch.vmt") << R"(Patch { "include" "materials/pool.vmt"
            "replace" { "$fogcolor" "{23 34 56}" } })";
        std::ofstream(dir / "inside.vmt") << R"(water { "$fogcolor" "[0.5 0 1]" "$abovewater" 0 })";
        std::ofstream(dir / "bad.vmt") << R"(Water { "$fogcolor" "{999 nan 1}" "$alpha" "oops" })";
        std::ofstream(dir / "ordinary.vmt") << R"(LightmappedGeneric { "$surfaceprop" "water" })";
        filesystem::GameFileSystem files;
        files.mount_game_directory(root);
        bsp::TriangleMesh mesh;
        for (const auto name : {"patch", "inside", "bad", "ordinary"})
            mesh.materials.push_back({name, "materials/" + std::string(name) + ".vmt"});
        mesh.vertices.resize(3);
        mesh.indices = {0, 1, 2, 2, 1, 0, 0, 1, 2};
        mesh.faces = {{0, 3, 0, 0}, {3, 3, 0, 1}, {6, 3, 0, 3}};
        const auto t = model::load_scene_material_texture_sets(mesh, files);
        require(t.water == std::vector{WaterSide::above, WaterSide::below, WaterSide::above, WaterSide::none},
                "water shader classification and patch inheritance");
        require(t.base[0].pixels == std::vector<std::uint8_t>{23, 34, 56, 128} && !t.secondary[0],
                "patched byte tint, inherited opacity and missing normal fallback");
        require(t.base[1].pixels[0] == 128 && t.base[1].pixels[1] == 0 && t.base[1].pixels[2] == 255,
                "normalized tint");
        require(t.translucent[2] && !t.alpha_test[2] && t.base[2].pixels.at(3) < 255,
                "malformed water parameters must retain translucent fallback");
        const auto still = model::load_offscreen_materials(mesh, files);
        require(!still.secondary[0] && still.water[0] == WaterSide::none &&
                still.base[0].pixels == std::vector<std::uint8_t>{255, 255, 255, 255},
                "offscreen preview must not sample water shader parameters as diffuse maps");
        const auto scene = render::prepare_realtime_scene(mesh, t.alpha_test, t.translucent);
        require(scene.opaque_batches.size() == 1 && scene.transparent_faces.size() == 2 &&
                scene.indices.size() == 9, "water faces must retain both windings in the transparent pass");
        fs::remove_all(root);
    } catch (const std::exception& e) {
        fs::remove_all(root);
        std::cerr << e.what() << '\n';
        return 1;
    }
}
