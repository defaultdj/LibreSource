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
    try {
        std::vector<std::uint8_t> tree;
        string0(tree, "txt"); string0(tree, " "); string0(tree, "hello");
        put32(tree, 0); put16(tree, 3); put16(tree, 0x7fff); put32(tree, 0); put32(tree, 5); put16(tree, 0xffff);
        tree.insert(tree.end(), {'p', 'r', 'e'}); put16(tree, 0xffff);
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
        std::cout << "VPK tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::filesystem::remove(path);
        std::cerr << "VPK test failed: " << error.what() << '\n';
        return 1;
    }
}
