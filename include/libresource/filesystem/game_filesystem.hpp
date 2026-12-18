#pragma once

#include "libresource/vpk/archive.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace libresource::filesystem {

struct MountInfo {
    std::filesystem::path root;
    std::size_t vpk_archives{};
};

// A read-only Source-style search path. Mounts are searched in insertion order;
// loose files take priority over VPK files within each mount.
class GameFileSystem {
public:
    void mount_game_directory(const std::filesystem::path& root);
    [[nodiscard]] std::optional<std::vector<std::uint8_t>> read(std::string_view game_path) const;
    [[nodiscard]] const std::vector<MountInfo>& mounts() const noexcept { return mount_info_; }

private:
    struct Mount {
        MountInfo info;
        std::vector<vpk::Archive> archives;
    };
    std::vector<Mount> mounts_;
    std::vector<MountInfo> mount_info_;
};

} // namespace libresource::filesystem
