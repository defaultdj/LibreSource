#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace libresource::vpk {

struct Entry {
    std::string path;
    std::uint32_t crc32{};
    std::uint16_t archive_index{};
    std::uint32_t offset{};
    std::uint32_t length{};
    std::vector<std::uint8_t> preload_data;
};

struct ArchiveInfo {
    std::uint32_t version{};
    std::uint32_t tree_size{};
    std::uint32_t inline_data_size{};
    std::vector<Entry> entries;
};

// Reads Source-engine VPK directory archives (versions 1 and 2). The parser is
// deliberately data-only: it never extracts files or executes archive content.
class Archive {
public:
    static Archive open(const std::filesystem::path& directory_archive);

    [[nodiscard]] const ArchiveInfo& info() const noexcept { return info_; }
    [[nodiscard]] const std::filesystem::path& directory_path() const noexcept { return directory_path_; }
    [[nodiscard]] std::optional<std::vector<std::uint8_t>> read(std::string_view game_path) const;

private:
    struct FileCache;
    std::filesystem::path directory_path_;
    ArchiveInfo info_;
    std::unordered_map<std::string, std::size_t> entry_indices_;
    std::shared_ptr<FileCache> file_cache_;
};

} // namespace libresource::vpk
