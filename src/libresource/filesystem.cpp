#include "libresource/filesystem/game_filesystem.hpp"

#include "libresource/material/keyvalues.hpp"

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

const material::KeyValue* find_key(const std::vector<material::KeyValue>& entries, std::string_view wanted) {
    for (const auto& entry : entries) {
        std::string key = entry.key;
        std::transform(key.begin(), key.end(), key.begin(),
                       [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        if (key == wanted) return &entry;
        if (entry.object) {
            if (const auto* found = find_key(entry.children, wanted)) return found;
        }
    }
    return nullptr;
}

std::vector<std::filesystem::path> resolve_game_search_paths(const std::filesystem::path& game_root) {
    const auto gameinfo = read_loose(game_root, "gameinfo.txt");
    if (!gameinfo) return {};
    const std::string source(gameinfo->begin(), gameinfo->end());
    const auto parsed = material::KeyValues::parse(source);
    const auto* search_paths = find_key(parsed.entries(), "searchpaths");
    if (!search_paths || !search_paths->object) return {};

    std::vector<std::filesystem::path> resolved;
    const auto install_root = game_root.parent_path();
    for (const auto& entry : search_paths->children) {
        std::string path_id = entry.key;
        std::transform(path_id.begin(), path_id.end(), path_id.begin(),
                       [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        if (entry.object || (path_id.find("game") == std::string::npos && path_id.find("mod") == std::string::npos))
            continue;

        auto value = entry.value;
        std::string lowercase = value;
        std::transform(lowercase.begin(), lowercase.end(), lowercase.begin(),
                       [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        auto base = install_root;
        constexpr std::string_view gameinfo_token = "|gameinfo_path|";
        constexpr std::string_view source_token = "|all_source_engine_paths|";
        if (lowercase.starts_with(gameinfo_token)) {
            value.erase(0, gameinfo_token.size());
            base = game_root;
        } else if (lowercase.starts_with(source_token)) {
            value.erase(0, source_token.size());
        } else if (lowercase.starts_with("|appid_")) {
            const auto token_end = value.find('|', 1);
            if (token_end == std::string::npos) continue;
            value.erase(0, token_end + 1);
        }
        std::filesystem::path candidate(value);
        if (candidate.is_relative()) candidate = base / candidate;

        if (candidate.string().find('*') != std::string::npos) {
            const auto parent = candidate.parent_path();
            std::error_code error;
            if (!std::filesystem::is_directory(parent, error) || error) continue;
            for (std::filesystem::directory_iterator item(parent, error), end; !error && item != end; item.increment(error)) {
                if (std::filesystem::is_directory(item->path(), error) && !error)
                    resolved.push_back(item->path());
                error.clear();
            }
            continue;
        }
        auto extension = candidate.extension().string();
        std::transform(extension.begin(), extension.end(), extension.begin(),
                       [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        if (extension == ".vpk") candidate = candidate.parent_path();
        std::error_code error;
        if (std::filesystem::is_directory(candidate, error) && !error) resolved.push_back(std::move(candidate));
    }
    return resolved;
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

    std::vector<std::filesystem::path> directories{canonical_root};
    std::vector<std::filesystem::path> search_paths;
    try { search_paths = resolve_game_search_paths(canonical_root); }
    catch (const std::exception&) { /* Keep the primary game mount usable if gameinfo is malformed. */ }
    std::unordered_set<std::string> mounted{canonical_root.string()};
    for (const auto& search_path : search_paths) {
        error.clear();
        const auto canonical = std::filesystem::weakly_canonical(search_path, error);
        if (!error && mounted.insert(canonical.string()).second) directories.push_back(canonical);
    }
    for (const auto& directory : directories) mount_game_directory_single(directory);
}

void GameFileSystem::mount_game_directory_single(const std::filesystem::path& canonical_root) {
    std::error_code error;
    Mount mount;
    mount.info.root = canonical_root;
    std::vector<std::filesystem::path> archives;
    for (std::filesystem::recursive_directory_iterator item(canonical_root, error), end; !error && item != end; item.increment(error)) {
        const bool regular_file = item->is_regular_file(error);
        if (error) { error.clear(); continue; }
        if (!regular_file) continue;
        const auto filename = item->path().filename().string();
        std::string lowercase_filename = filename;
        std::transform(lowercase_filename.begin(), lowercase_filename.end(), lowercase_filename.begin(),
                       [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        if (lowercase_filename.size() < 8 || !lowercase_filename.ends_with("_dir.vpk")) continue;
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
