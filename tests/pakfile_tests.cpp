#include "libresource/bsp/pakfile.hpp"
#include "libresource/filesystem/game_filesystem.hpp"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>
#ifdef LIBRESOURCE_HAS_ZLIB
#include <zlib.h>
#endif

namespace {
using Bytes = std::vector<std::uint8_t>;

void require(bool condition) {
    if (!condition) throw std::runtime_error("test requirement failed");
}
void put16(Bytes& bytes, std::uint16_t value) {
    bytes.push_back(static_cast<std::uint8_t>(value)); bytes.push_back(static_cast<std::uint8_t>(value >> 8U));
}
void put32(Bytes& bytes, std::uint32_t value) {
    for (unsigned shift = 0; shift < 32; shift += 8) bytes.push_back(static_cast<std::uint8_t>(value >> shift));
}
std::uint32_t crc32(const Bytes& data) {
    std::uint32_t crc = 0xffffffffU;
    for (const auto byte : data) {
        crc ^= byte;
        for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1U) ^ (0xedb88320U & (0U - (crc & 1U)));
    }
    return ~crc;
}
Bytes stored_zip(const std::string& path, const Bytes& data, std::uint16_t method = 0) {
    Bytes zip;
    Bytes compressed = data;
#ifdef LIBRESOURCE_HAS_ZLIB
    if (method == 8) {
        compressed.resize(data.size() + 128);
        z_stream stream{};
        stream.next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(data.data()));
        stream.avail_in = static_cast<uInt>(data.size());
        stream.next_out = reinterpret_cast<Bytef*>(compressed.data());
        stream.avail_out = static_cast<uInt>(compressed.size());
        const int init_result = deflateInit2(&stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY);
        require(init_result == Z_OK);
        const int compress_result = deflate(&stream, Z_FINISH);
        require(compress_result == Z_STREAM_END);
        compressed.resize(stream.total_out);
        deflateEnd(&stream);
    }
#endif
    const auto crc = crc32(data);
    const auto local_offset = static_cast<std::uint32_t>(zip.size());
    put32(zip, 0x04034b50U); put16(zip, 20); put16(zip, 0); put16(zip, method);
    put16(zip, 0); put16(zip, 0); put32(zip, crc);
    put32(zip, static_cast<std::uint32_t>(compressed.size())); put32(zip, static_cast<std::uint32_t>(data.size()));
    put16(zip, static_cast<std::uint16_t>(path.size())); put16(zip, 0);
    zip.insert(zip.end(), path.begin(), path.end()); zip.insert(zip.end(), compressed.begin(), compressed.end());
    const auto directory_offset = static_cast<std::uint32_t>(zip.size());
    put32(zip, 0x02014b50U); put16(zip, 20); put16(zip, 20); put16(zip, 0); put16(zip, method);
    put16(zip, 0); put16(zip, 0); put32(zip, crc);
    put32(zip, static_cast<std::uint32_t>(compressed.size())); put32(zip, static_cast<std::uint32_t>(data.size()));
    put16(zip, static_cast<std::uint16_t>(path.size())); put16(zip, 0); put16(zip, 0);
    put16(zip, 0); put16(zip, 0); put32(zip, 0); put32(zip, local_offset);
    zip.insert(zip.end(), path.begin(), path.end());
    const auto directory_size = static_cast<std::uint32_t>(zip.size()) - directory_offset;
    put32(zip, 0x06054b50U); put16(zip, 0); put16(zip, 0); put16(zip, 1); put16(zip, 1);
    put32(zip, directory_size); put32(zip, directory_offset); put16(zip, 0);
    return zip;
}
}

int main() {
    const Bytes payload{'L','i','b','r','e','S','o','u','r','c','e'};
    const auto archive_bytes = stored_zip("models/Test.txt", payload);
    const auto archive = libresource::bsp::PakFile::parse(archive_bytes);
    const auto read = archive.read("MODELS/test.TXT");
    require(read && *read == payload);
    require(archive.entries() == std::vector<std::string>({"models/test.txt"}));
    require(!archive.read("materials/missing.vmt"));
    const auto root = std::filesystem::temp_directory_path() / "libresource-pakfile-test";
    std::filesystem::create_directories(root / "models");
    { std::ofstream loose(root / "models/Test.txt", std::ios::binary); loose << "loose"; }
    libresource::filesystem::GameFileSystem game_files;
    game_files.mount_game_directory(root);
    game_files.mount_bsp_pakfile(archive_bytes);
    const auto mounted = game_files.read("models/test.txt");
    require(mounted && *mounted == payload);
    game_files.unmount_last_bsp_pakfile();
    const auto after_unmount = game_files.read("models/test.txt");
    require(after_unmount && std::string(after_unmount->begin(), after_unmount->end()) == "loose");
    std::filesystem::remove_all(root);
#ifdef LIBRESOURCE_HAS_ZLIB
    const auto deflated = libresource::bsp::PakFile::parse(stored_zip("models/compressed.txt", payload, 8));
    const auto deflated_read = deflated.read("models/compressed.txt");
    require(deflated_read && *deflated_read == payload);
#endif

    bool traversal_rejected = false;
    try { (void)archive.read("../escape.txt"); }
    catch (const std::runtime_error&) { traversal_rejected = true; }
    require(traversal_rejected);

    auto corrupt = archive_bytes;
    corrupt[45] ^= 1U;
    bool crc_rejected = false;
    try { (void)libresource::bsp::PakFile::parse(corrupt).read("models/test.txt"); }
    catch (const std::runtime_error&) { crc_rejected = true; }
    require(crc_rejected);
    std::cout << "BSP pakfile tests passed\n";
}
