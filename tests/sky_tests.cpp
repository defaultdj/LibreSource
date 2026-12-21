#include "libresource/filesystem/game_filesystem.hpp"
#include "libresource/model/scene.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
void require(bool valid, const char* message) {
    if (!valid) throw std::runtime_error(message);
}

// Synthetic VTF 7.0, one uncompressed RGBA8888 mip, no thumbnail.
void write_image(const std::filesystem::path& path, unsigned char id, unsigned char height) {
    std::array<unsigned char, 64> header{'V', 'T', 'F', 0, 7};
    header[12] = 64;
    header[16] = 4;
    header[18] = height;
    header[24] = header[56] = 1;
    std::fill_n(header.begin() + 57, 4, 255);
    std::ofstream file(path, std::ios::binary);
    file.write(reinterpret_cast<const char*>(header.data()), header.size());
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < 4; ++x)
            file.put(static_cast<char>(id)).put(static_cast<char>(x)).put(static_cast<char>(y)).put(char(255));
}
} // namespace

int main() {
    using namespace libresource;
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() /
        ("libresource-sky-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    if (!fs::create_directory(root)) return 1;
    try {
        const auto dir = root / "materials/skybox";
        fs::create_directories(dir);
        constexpr std::array suffix{"ft", "bk", "up", "dn", "rt", "lf"};
        for (unsigned char i = 0; i < suffix.size(); ++i) {
            const auto name = std::string("sky") + suffix[i];
            write_image(dir / (name + ".vtf"), i, i == 2 || i == 3 ? 4 : 2);
            std::ofstream(dir / ("sky_hdr" + std::string(suffix[i]) + ".vmt"))
                << R"(Sky { "$hdrbasetexture" "unavailable" "$basetexture" "skybox/)" << name
                << R"(" "$basetexturetransform" "center 0 0 scale 1 2 rotate 0 translate 0 0" })";
        }
        filesystem::GameFileSystem files;
        files.mount_game_directory(root);
        bsp::TriangleMesh mesh;
        mesh.materials.push_back({"__fallback__", {}});
        const auto load = [&] { return model::load_scene_material_texture_sets(mesh, files).sky; };
        mesh.sky.name = "sky_hdr";
        require(!load(), "sky loaded without any sky geometry");
        mesh.sky.positions.resize(3);
        mesh.sky.face_count = 1;
        const auto cube = load();
        require(cube && cube->size == 4 && cube->pixels.size() == 6 * 64, "missing or invalid sky cube");
        for (unsigned i = 0; i < 6; ++i) {
            const auto* pixels = cube->pixels.data() + i * 64;
            require(pixels[0] == i && pixels[13] == 3, "wrong face order or horizontal orientation");
            const bool pole = i == 2 || i == 3;
            require(pixels[18] == 1 && pixels[62] == (pole ? 3 : 1), "side clamp or pole UV mismatch");
        }
        std::ofstream(dir / "sky_hdrrt.vmt") << R"(Patch { "include" "skybox/sky_hdrrt" })";
        require(!load(), "cyclic patch must disable an incomplete cube");
        std::ofstream(dir / "sky_hdrrt.vmt")
            << R"(Patch { "include" "skybox/sky_hdrft" "replace" { "$basetexture" "skybox/skyrt" } })";
        const auto patched = load();
        require(patched && patched->pixels.at(4 * 64) == 4 && patched->pixels.at(4 * 64 + 18) == 1,
                "sky patch must use the replaced image and inherited scale");
        std::ofstream(dir / "skydn.vtf", std::ios::binary) << "broken";
        require(!load(), "truncated VTF must not produce an incomplete cube");
        write_image(dir / "skydn.vtf", 3, 4);
        std::ofstream(dir / "sky_hdrrt.vmt") << R"(Sky { "$hdrbasetexture" "skybox/skyrt" })";
        require(!load(), "HDR-only material must not be decoded as LDR");
        std::ofstream(dir / "sky_hdrrt.vmt")
            << R"(Sky { "$basetexture" "skybox/skyrt" "$basetexturetransform" "rotate 45" })";
        require(!load(), "unhandled transforms should be diagnosed");
        fs::remove(dir / "sky_hdrrt.vmt");
        require(!load(), "one missing face must disable the sky");
        mesh.sky.name.clear();
        require(!load(), "empty skyname should retain the background");
        mesh.sky.name = "missing";
        require(!load(), "missing resources produced a sky");
        fs::remove_all(root);
    } catch (const std::exception& error) {
        fs::remove_all(root);
        std::cerr << error.what() << '\n';
        return 1;
    }
}
