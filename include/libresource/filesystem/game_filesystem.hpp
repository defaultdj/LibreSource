#pragma once

#include "libresource/vpk/archive.hpp"
#include "libresource/bsp/pakfile.hpp"

#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace libresource::filesystem {

struct MountInfo {
    std::filesystem::path root;
    std::size_t vpk_archives{};
};

// A read-only Source-style search path. BSP pakfiles are searched first, then
// mounts in insertion order; loose files take priority over VPK files per mount.
class GameFileSystem {
public:
    void mount_game_directory(const std::filesystem::path& root);
    void mount_bsp_pakfile(std::span<const std::uint8_t> bytes);
    void unmount_last_bsp_pakfile() noexcept;
    [[nodiscard]] std::optional<std::vector<std::uint8_t>> read(std::string_view game_path) const;
    // Lists matching game-relative paths from loose files, VPK archives and BSP pakfiles.
    [[nodiscard]] std::vector<std::string> find_files(std::string_view directory, std::string_view extension,
                                                       std::size_t limit = 1024) const;
    [[nodiscard]] const std::vector<MountInfo>& mounts() const noexcept { return mount_info_; }

private:
    struct Mount {
        MountInfo info;
        std::vector<vpk::Archive> archives;
    };
    void mount_game_directory_single(const std::filesystem::path& root);
    std::vector<Mount> mounts_;
    std::vector<MountInfo> mount_info_;
    std::vector<bsp::PakFile> bsp_pakfiles_;
};

} // namespace libresource::filesystem
