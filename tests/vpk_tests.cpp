#include "libresource/vpk/archive.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
void put16(std::vector<std::uint8_t>& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>(value));
    out.push_back(static_cast<std::uint8_t>(value >> 8U));
}
void put32(std::vector<std::uint8_t>& out, std::uint32_t value) {
    for (unsigned shift = 0; shift < 32; shift += 8)
        out.push_back(static_cast<std::uint8_t>(value >> shift));
}
void string0(std::vector<std::uint8_t>& out, const std::string& value) {
    out.insert(out.end(), value.begin(), value.end());
    out.push_back(0);
}
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
}

int main() {
    const auto path = std::filesystem::temp_directory_path() / "libresource-test_dir.vpk";
    const auto external_directory = std::filesystem::temp_directory_path() / "libresource-external_dir.vpk";
    const auto external_chunk = std::filesystem::temp_directory_path() / "libresource-external_000.vpk";
    try {
        std::vector<std::uint8_t> tree;
        string0(tree, "txt"); string0(tree, " "); string0(tree, "hello");
        put32(tree, 0); put16(tree, 3); put16(tree, 0x7fff); put32(tree, 0); put32(tree, 5); put16(tree, 0xffff);
        tree.insert(tree.end(), {'p', 'r', 'e'});
        string0(tree, ""); string0(tree, ""); string0(tree, "");
        std::vector<std::uint8_t> file;
        put32(file, 0x55AA1234); put32(file, 1); put32(file, static_cast<std::uint32_t>(tree.size()));
        file.insert(file.end(), tree.begin(), tree.end());
        file.insert(file.end(), {'w', 'o', 'r', 'l', 'd'});
        { std::ofstream output(path, std::ios::binary); output.write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size())); }

        const auto archive = libresource::vpk::Archive::open(path);
        require(archive.info().version == 1, "wrong version");
        require(archive.info().entries.size() == 1, "wrong entry count");
        require(archive.info().entries[0].path == "hello.txt", "wrong path");
        const auto content = archive.read("HELLO.TXT");
        require(content.has_value(), "case-insensitive lookup failed");
        require(std::string(content->begin(), content->end()) == "preworld", "bad entry bytes");
        require(!archive.read("missing.txt"), "missing entry unexpectedly found");
        std::filesystem::remove(path);

        std::vector<std::uint8_t> external_tree;
        string0(external_tree, "dat"); string0(external_tree, " "); string0(external_tree, "blob");
        put32(external_tree, 0); put16(external_tree, 3); put16(external_tree, 0); put32(external_tree, 2);
        put32(external_tree, 4); put16(external_tree, 0xffff);
        external_tree.insert(external_tree.end(), {'p', 'r', 'e'});
        string0(external_tree, ""); string0(external_tree, ""); string0(external_tree, "");
        std::vector<std::uint8_t> external_index;
        put32(external_index, 0x55AA1234); put32(external_index, 1);
        put32(external_index, static_cast<std::uint32_t>(external_tree.size()));
        external_index.insert(external_index.end(), external_tree.begin(), external_tree.end());
        { std::ofstream output(external_directory, std::ios::binary);
          output.write(reinterpret_cast<const char*>(external_index.data()), static_cast<std::streamsize>(external_index.size())); }
        { std::ofstream output(external_chunk, std::ios::binary); output.write("XXDATAYY", 8); }
        const auto external_archive = libresource::vpk::Archive::open(external_directory);
        const auto external_content = external_archive.read("BLOB.DAT");
        require(external_content && std::string(external_content->begin(), external_content->end()) == "preDATA",
                "VPK external data-entry seek or preload handling failed");
        const auto external_content_again = external_archive.read("blob.dat");
        require(external_content_again && *external_content_again == *external_content,
                "cached VPK data-file handle failed on a repeated seek");
        std::filesystem::remove(external_directory);
        std::filesystem::remove(external_chunk);
        std::cout << "VPK tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::filesystem::remove(path);
        std::filesystem::remove(external_directory);
        std::filesystem::remove(external_chunk);
        std::cerr << "VPK test failed: " << error.what() << '\n';
        return 1;
    }
}
