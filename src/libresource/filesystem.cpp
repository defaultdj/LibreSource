#include "libresource/filesystem/game_filesystem.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <system_error>
#include <unordered_set>

namespace libresource::filesystem {
namespace {
std::string safe_game_path(std::string_view input) {
    if (input.empty()) throw std::runtime_error("game path is empty");
    if (input.find('\0') != std::string_view::npos) throw std::runtime_error("game path contains a null byte");
    std::string path(input);
    std::replace(path.begin(), path.end(), '\\', '/');
    if (path.front() == '/' || path.find(':') != std::string::npos)
        throw std::runtime_error("absolute paths are not allowed in the game filesystem");
    std::string result;
    std::size_t cursor = 0;
    while (cursor <= path.size()) {
        const auto end = path.find('/', cursor);
        const auto component = path.substr(cursor, end == std::string::npos ? path.size() - cursor : end - cursor);
        if (component == "..") throw std::runtime_error("parent traversal is not allowed in the game filesystem");
        if (!component.empty() && component != ".") {
            if (!result.empty()) result.push_back('/');
            for (const unsigned char ch : component) result.push_back(static_cast<char>(std::tolower(ch)));
        }
        if (end == std::string::npos) break;
        cursor = end + 1;
    }
    if (result.empty()) throw std::runtime_error("game path does not name a file");
    return result;
}

std::string lowercase_game_path(std::string value) {
    std::replace(value.begin(), value.end(), '\\', '/');
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return value;
}

bool is_within(const std::filesystem::path& child, const std::filesystem::path& parent) {
    auto child_part = child.begin();
    auto parent_part = parent.begin();
    for (; parent_part != parent.end(); ++parent_part, ++child_part) {
        if (child_part == child.end() || *child_part != *parent_part) return false;
    }
    return true;
}

std::optional<std::filesystem::path> find_case_insensitive(
    const std::filesystem::path& root, const std::string& relative) {
    auto current = root;
    std::filesystem::path remaining(relative);
    for (const auto& component_path : remaining) {
        const auto wanted = component_path.string();
        std::error_code error;
        if (std::filesystem::exists(current / component_path, error) && !error) {
            current /= component_path;
            continue;
        }
        bool found = false;
        if (!std::filesystem::is_directory(current, error) || error) return std::nullopt;
        for (std::filesystem::directory_iterator item(current, error), end; !error && item != end; item.increment(error)) {
            auto name = item->path().filename().string();
            std::transform(name.begin(), name.end(), name.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
            if (name == wanted) { current = item->path(); found = true; break; }
        }
        if (!found) return std::nullopt;
    }
    return current;
}

std::optional<std::vector<std::uint8_t>> read_loose(const std::filesystem::path& root, const std::string& relative) {
    const auto candidate = find_case_insensitive(root, relative);
    if (!candidate) return std::nullopt;
    std::error_code error;
    const auto safe_root = std::filesystem::weakly_canonical(root, error);
    if (error) return std::nullopt;
    const auto safe_candidate = std::filesystem::weakly_canonical(*candidate, error);
    if (error || !is_within(safe_candidate, safe_root) || !std::filesystem::is_regular_file(safe_candidate, error) || error)
        return std::nullopt;
    const auto size = std::filesystem::file_size(safe_candidate, error);
    if (error || size > static_cast<std::uintmax_t>(std::numeric_limits<std::size_t>::max()))
        throw std::runtime_error("loose game file is too large or unreadable: " + candidate->string());
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
    std::ifstream stream(safe_candidate, std::ios::binary);
    if (!stream || (!bytes.empty() && !stream.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()))))
        throw std::runtime_error("cannot read loose game file: " + candidate->string());
    return bytes;
}
} // namespace

void GameFileSystem::mount_bsp_pakfile(std::span<const std::uint8_t> bytes) {
    bsp_pakfiles_.push_back(bsp::PakFile::parse(bytes));
}

void GameFileSystem::unmount_last_bsp_pakfile() noexcept {
    if (!bsp_pakfiles_.empty()) bsp_pakfiles_.pop_back();
}

void GameFileSystem::mount_game_directory(const std::filesystem::path& root) {
    std::error_code error;
    const auto canonical_root = std::filesystem::canonical(root, error);
    if (error || !std::filesystem::is_directory(canonical_root))
        throw std::runtime_error("game mount is not a readable directory: " + root.string());

    Mount mount;
    mount.info.root = canonical_root;
    std::vector<std::filesystem::path> archives;
    for (std::filesystem::recursive_directory_iterator item(canonical_root, error), end; !error && item != end; item.increment(error)) {
        const bool regular_file = item->is_regular_file(error);
        if (error) { error.clear(); continue; }
        if (!regular_file) continue;
        const auto filename = item->path().filename().string();
        if (filename.size() < 8 || !filename.ends_with("_dir.vpk")) continue;
        const auto archive_path = std::filesystem::weakly_canonical(item->path(), error);
        if (error) { error.clear(); continue; }
        if (is_within(archive_path, canonical_root)) archives.push_back(archive_path);
    }
    if (error) throw std::runtime_error("cannot scan game directory: " + error.message());
    std::sort(archives.begin(), archives.end());
    mount.archives.reserve(archives.size());
    for (const auto& path : archives) mount.archives.push_back(vpk::Archive::open(path));
    mount.info.vpk_archives = mount.archives.size();
    mount_info_.push_back(mount.info);
    mounts_.push_back(std::move(mount));
}

std::optional<std::vector<std::uint8_t>> GameFileSystem::read(std::string_view game_path) const {
    const auto relative = safe_game_path(game_path);
    for (const auto& archive : bsp_pakfiles_)
        if (auto bytes = archive.read(relative)) return bytes;
    for (const auto& mount : mounts_) {
        if (auto bytes = read_loose(mount.info.root, relative)) return bytes;
        for (const auto& archive : mount.archives) {
            if (auto bytes = archive.read(relative)) return bytes;
        }
    }
    return std::nullopt;
}

std::vector<std::string> GameFileSystem::find_files(std::string_view directory, std::string_view extension,
                                                     std::size_t limit) const {
    const auto normalized_directory = safe_game_path(directory);
    std::string normalized_extension(extension);
    std::transform(normalized_extension.begin(), normalized_extension.end(), normalized_extension.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    if (normalized_extension.empty() || normalized_extension.front() != '.' ||
        normalized_extension.find_first_of("/\\:") != std::string::npos)
        throw std::runtime_error("file extension must be a simple suffix beginning with a dot");
    if (limit == 0) return {};

    const auto prefix = normalized_directory + '/';
    std::unordered_set<std::string> found;
    const auto consider = [&](std::string path) {
        path = lowercase_game_path(std::move(path));
        if (path.size() <= prefix.size() || !path.starts_with(prefix) || !path.ends_with(normalized_extension)) return;
        found.insert(std::move(path));
    };
    for (const auto& archive : bsp_pakfiles_)
        for (const auto& path : archive.entries()) consider(path);

    for (const auto& mount : mounts_) {
        std::error_code error;
        const auto loose_directory = find_case_insensitive(mount.info.root, normalized_directory);
        if (loose_directory) {
            const auto safe_root = std::filesystem::weakly_canonical(mount.info.root, error);
            const auto safe_directory = error ? std::filesystem::path{} : std::filesystem::weakly_canonical(*loose_directory, error);
            if (!error && is_within(safe_directory, safe_root) && std::filesystem::is_directory(safe_directory, error) && !error) {
                for (std::filesystem::recursive_directory_iterator item(
                         safe_directory, std::filesystem::directory_options::skip_permission_denied, error), end;
                     !error && item != end; item.increment(error)) {
                    if (!item->is_regular_file(error) || error) { error.clear(); continue; }
                    const auto relative = item->path().lexically_relative(mount.info.root).generic_string();
                    consider(relative);
                }
            }
        }
        for (const auto& archive : mount.archives)
            for (const auto& entry : archive.info().entries) consider(entry.path);
    }

    std::vector<std::string> result(found.begin(), found.end());
    std::sort(result.begin(), result.end());
    if (result.size() > limit) result.resize(limit);
    return result;
}
} // namespace libresource::filesystem
