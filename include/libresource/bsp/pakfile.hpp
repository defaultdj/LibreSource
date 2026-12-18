#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace libresource::bsp {

// Read-only ZIP archive stored in a BSP pakfile lump. Supports stored entries
// everywhere and raw-deflate entries when built with zlib.
class PakFile {
public:
    static PakFile parse(std::span<const std::uint8_t> bytes);
    [[nodiscard]] std::optional<std::vector<std::uint8_t>> read(std::string_view path) const;
    [[nodiscard]] std::vector<std::string> entries() const;
private:
    struct Entry {
        std::uint16_t method{};
        std::uint32_t crc32{};
        std::uint32_t compressed_size{};
        std::uint32_t size{};
        std::uint32_t data_offset{};
    };
    std::vector<std::uint8_t> bytes_;
    std::unordered_map<std::string, Entry> entries_;
};

} // namespace libresource::bsp
