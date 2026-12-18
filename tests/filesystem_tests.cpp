#include "libresource/filesystem/game_filesystem.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
void put16(std::vector<std::uint8_t>& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>(value)); out.push_back(static_cast<std::uint8_t>(value >> 8U));
}
void put32(std::vector<std::uint8_t>& out, std::uint32_t value) {
    for (unsigned shift = 0; shift < 32; shift += 8) out.push_back(static_cast<std::uint8_t>(value >> shift));
}
void cstring(std::vector<std::uint8_t>& out, const std::string& value) {
    out.insert(out.end(), value.begin(), value.end()); out.push_back(0);
}
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
void make_vpk(const std::filesystem::path& path) {
    const std::string payload = "from-vpk";
    std::vector<std::uint8_t> tree;
    cstring(tree, "txt"); cstring(tree, "materials"); cstring(tree, "frompack");
    put32(tree, 0); put16(tree, 0); put16(tree, 0x7fff); put32(tree, 0);
    put32(tree, static_cast<std::uint32_t>(payload.size())); put16(tree, 0xffff);
    cstring(tree, ""); cstring(tree, ""); cstring(tree, "");
    std::vector<std::uint8_t> bytes;
    put32(bytes, 0x55AA1234); put32(bytes, 1); put32(bytes, static_cast<std::uint32_t>(tree.size()));
    bytes.insert(bytes.end(), tree.begin(), tree.end()); bytes.insert(bytes.end(), payload.begin(), payload.end());
    std::ofstream output(path, std::ios::binary);
    output.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}
}

int main() {
    const auto root = std::filesystem::temp_directory_path() / "libresource-filesystem-test";
    try {
        std::filesystem::remove_all(root);
        std::filesystem::create_directories(root / "materials");
        std::filesystem::create_directories(root / "maps" / "chapter1");
        { std::ofstream loose(root / "materials" / "Loose.VMT"); loose << "loose-wins"; }
        { std::ofstream map_file(root / "maps" / "chapter1" / "TestMap.BSP", std::ios::binary); map_file << "fixture"; }
        make_vpk(root / "pak01_dir.vpk");

        libresource::filesystem::GameFileSystem fs;
        fs.mount_game_directory(root);
        require(fs.mounts().size() == 1 && fs.mounts()[0].vpk_archives == 1, "mount metadata is wrong");
        const auto packed = fs.read("MATERIALS\\FROMPACK.TXT");
        require(packed && std::string(packed->begin(), packed->end()) == "from-vpk", "VPK mount read failed");
        const auto loose = fs.read("materials/loose.vmt");
        require(loose && std::string(loose->begin(), loose->end()) == "loose-wins", "case-insensitive loose read failed");
        require(!fs.read("missing.file"), "missing file unexpectedly found");
        require(fs.find_files("maps", ".bsp") == std::vector<std::string>({"maps/chapter1/testmap.bsp"}),
                "recursive game-file listing did not find case-insensitive loose BSP path");
        require(fs.find_files("materials", ".txt") == std::vector<std::string>({"materials/frompack.txt"}),
                "game-file listing did not enumerate VPK paths");
        require(fs.find_files("maps", ".bsp", 0).empty(), "zero-limit file listing was not empty");
        bool list_traversal_rejected = false;
        try { (void)fs.find_files("../outside", ".bsp"); }
        catch (const std::runtime_error&) { list_traversal_rejected = true; }
        require(list_traversal_rejected, "file listing accepted parent traversal");
        bool traversal_rejected = false;
        try { (void)fs.read("../outside.txt"); }
        catch (const std::runtime_error&) { traversal_rejected = true; }
        require(traversal_rejected, "path traversal was not rejected");

        const auto install = root / "install";
        const auto episode = install / "ep2";
        const auto shared_game = install / "hl2";
        std::filesystem::create_directories(episode);
        std::filesystem::create_directories(shared_game / "sound" / "ui");
        { std::ofstream info(episode / "gameinfo.txt");
          info << R"("GameInfo" { "FileSystem" { "SearchPaths" { "game+mod" "|gameinfo_path|." "game" "|all_source_engine_paths|hl2" } } })"; }
        { std::ofstream shared_sound(shared_game / "sound" / "ui" / "button.wav", std::ios::binary);
          shared_sound << "shared-content"; }
        libresource::filesystem::GameFileSystem episode_fs;
        episode_fs.mount_game_directory(episode);
        const auto shared_sound = episode_fs.read("sound/ui/button.wav");
        require(shared_sound && std::string(shared_sound->begin(), shared_sound->end()) == "shared-content",
                "gameinfo all_source_engine_paths did not mount shared game content");
        require(episode_fs.mounts().size() == 2, "gameinfo shared search path mount was not recorded");

        std::filesystem::remove_all(root);
        std::cout << "Game filesystem tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::filesystem::remove_all(root);
        std::cerr << "Game filesystem test failed: " << error.what() << '\n';
        return 1;
    }
}
