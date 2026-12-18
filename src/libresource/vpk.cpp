#include "libresource/vpk/archive.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <fstream>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <string_view>

namespace libresource::vpk {
namespace {
constexpr std::uint32_t kSignature = 0x55AA1234U;
constexpr std::uint16_t kInlineArchive = 0x7fffU;
constexpr std::uint16_t kTerminator = 0xffffU;

class Reader {
public:
    explicit Reader(std::vector<std::uint8_t> bytes) : bytes_(std::move(bytes)) {}
    [[nodiscard]] std::size_t position() const noexcept { return position_; }
    [[nodiscard]] std::size_t size() const noexcept { return bytes_.size(); }
    void set_limit(std::size_t limit) {
        if (limit > bytes_.size() || limit < position_) throw std::runtime_error("invalid VPK section boundary");
        limit_ = limit;
    }
    [[nodiscard]] std::uint32_t u32() { return integer<std::uint32_t>(); }
    [[nodiscard]] std::uint16_t u16() { return integer<std::uint16_t>(); }
    [[nodiscard]] std::string cstring() {
        const auto begin = position_;
        while (position_ < bytes_.size() && bytes_[position_] != 0) ++position_;
        if (position_ == bytes_.size()) throw std::runtime_error("unterminated VPK tree string");
        std::string value(reinterpret_cast<const char*>(bytes_.data() + begin), position_ - begin);
        ++position_;
        return value;
    }
    [[nodiscard]] std::vector<std::uint8_t> bytes(std::size_t count) {
        require(count);
        auto first = bytes_.begin() + static_cast<std::ptrdiff_t>(position_);
        std::vector<std::uint8_t> result(first, first + static_cast<std::ptrdiff_t>(count));
        position_ += count;
        return result;
    }
    void skip(std::size_t count) { require(count); position_ += count; }
private:
    template<class T> [[nodiscard]] T integer() {
        require(sizeof(T));
        std::uint64_t value{};
        for (std::size_t i = 0; i < sizeof(T); ++i)
            value |= static_cast<std::uint64_t>(bytes_[position_++]) << (i * 8U);
        return static_cast<T>(value);
    }
    void require(std::size_t count) const {
        if (position_ > limit_ || count > limit_ - position_) throw std::runtime_error("truncated VPK section");
    }
    std::vector<std::uint8_t> bytes_;
    std::size_t position_{};
    std::size_t limit_{bytes_.size()};
};

std::vector<std::uint8_t> load(const std::filesystem::path& path) {
    std::ifstream stream(path, std::ios::binary | std::ios::ate);
    if (!stream) throw std::runtime_error("cannot open VPK archive: " + path.string());
    const auto end = stream.tellg();
    if (end < 0) throw std::runtime_error("cannot determine VPK archive size: " + path.string());
    const auto size = static_cast<std::uint64_t>(end);
    if (size > std::numeric_limits<std::size_t>::max()) throw std::runtime_error("VPK archive is too large");
    std::vector<std::uint8_t> data(static_cast<std::size_t>(size));
    stream.seekg(0);
    if (!data.empty() && !stream.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(data.size())))
        throw std::runtime_error("cannot read VPK archive: " + path.string());
    return data;
}

std::string combine_path(std::string_view directory, std::string_view name, std::string_view extension) {
    std::string result;
    if (directory != " ") { result.append(directory); result.push_back('/'); }
    result.append(name);
    if (extension != " ") { result.push_back('.'); result.append(extension); }
    return result;
}

std::string normalized(std::string_view path) {
    std::string result(path);
    std::replace(result.begin(), result.end(), '\\', '/');
    std::transform(result.begin(), result.end(), result.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    while (result.starts_with("./")) result.erase(0, 2);
    return result;
}
} // namespace

struct Archive::FileCache {
    struct OpenFile {
        explicit OpenFile(const std::filesystem::path& file_path)
            : path(file_path), stream(file_path, std::ios::binary | std::ios::ate) {
            if (!stream) throw std::runtime_error("cannot open VPK data archive: " + path.string());
            const auto end = stream.tellg();
            if (end < 0) throw std::runtime_error("cannot determine VPK data archive size: " + path.string());
            size = static_cast<std::uint64_t>(end);
        }

        std::vector<std::uint8_t> read(std::uint64_t offset, std::uint64_t length) {
            if (offset > size || length > size - offset)
                throw std::runtime_error("VPK entry exceeds archive bounds: " + path.string());
            if (length > std::numeric_limits<std::size_t>::max() ||
                offset > static_cast<std::uint64_t>(std::numeric_limits<std::streamoff>::max()) ||
                length > static_cast<std::uint64_t>(std::numeric_limits<std::streamsize>::max()))
                throw std::runtime_error("VPK entry is too large for this platform: " + path.string());
            std::vector<std::uint8_t> bytes(static_cast<std::size_t>(length));
            std::lock_guard lock(mutex);
            stream.clear();
            stream.seekg(static_cast<std::streamoff>(offset));
            if (!bytes.empty() && !stream.read(reinterpret_cast<char*>(bytes.data()),
                                               static_cast<std::streamsize>(bytes.size())))
                throw std::runtime_error("cannot read VPK entry bytes: " + path.string());
            return bytes;
        }

        std::filesystem::path path;
        std::ifstream stream;
        std::uint64_t size{};
        std::mutex mutex;
    };

    std::vector<std::uint8_t> read(const std::filesystem::path& path,
                                   std::uint64_t offset, std::uint64_t length) {
        const auto key = path.string();
        std::shared_ptr<OpenFile> file;
        {
            std::lock_guard lock(mutex);
            auto& slot = files[key];
            if (!slot) slot = std::make_shared<OpenFile>(path);
            file = slot;
        }
        return file->read(offset, length);
    }

    std::mutex mutex;
    std::unordered_map<std::string, std::shared_ptr<OpenFile>> files;
};

Archive Archive::open(const std::filesystem::path& directory_archive) {
    Reader reader(load(directory_archive));
    if (reader.u32() != kSignature) throw std::runtime_error("invalid VPK signature: " + directory_archive.string());
    Archive archive;
    archive.directory_path_ = directory_archive;
    archive.file_cache_ = std::make_shared<FileCache>();
    archive.info_.version = reader.u32();
    if (archive.info_.version != 1 && archive.info_.version != 2)
        throw std::runtime_error("unsupported VPK version " + std::to_string(archive.info_.version));
    archive.info_.tree_size = reader.u32();
    std::uint32_t inline_size = 0;
    if (archive.info_.version == 2) {
        inline_size = reader.u32();
        (void)reader.u32(); // archive MD5 section size
        (void)reader.u32(); // other MD5 section size
        (void)reader.u32(); // signature section size
    }
    if (archive.info_.tree_size > reader.size() - reader.position()) throw std::runtime_error("VPK tree exceeds archive bounds");
    const auto tree_end = reader.position() + archive.info_.tree_size;
    reader.set_limit(tree_end);
    while (reader.position() < tree_end) {
        const auto extension = reader.cstring();
        if (extension.empty()) break;
        while (reader.position() < tree_end) {
            const auto directory = reader.cstring();
            if (directory.empty()) break;
            while (reader.position() < tree_end) {
                const auto name = reader.cstring();
                if (name.empty()) break;
                Entry entry;
                entry.path = combine_path(directory, name, extension);
                entry.crc32 = reader.u32();
                const auto preload_size = reader.u16();
                entry.archive_index = reader.u16();
                entry.offset = reader.u32();
                entry.length = reader.u32();
                if (reader.u16() != kTerminator) throw std::runtime_error("invalid VPK entry terminator");
                entry.preload_data = reader.bytes(preload_size);
                archive.info_.entries.push_back(std::move(entry));
            }
        }
    }
    if (reader.position() != tree_end) throw std::runtime_error("VPK tree parser crossed its declared boundary");
    archive.info_.inline_data_size = inline_size;
    archive.entry_indices_.reserve(archive.info_.entries.size());
    for (std::size_t i = 0; i < archive.info_.entries.size(); ++i)
        archive.entry_indices_.try_emplace(normalized(archive.info_.entries[i].path), i);
    return archive;
}

std::optional<std::vector<std::uint8_t>> Archive::read(std::string_view game_path) const {
    const auto found = entry_indices_.find(normalized(game_path));
    if (found == entry_indices_.end()) return std::nullopt;
    const auto& entry = info_.entries[found->second];
    std::vector<std::uint8_t> output = entry.preload_data;
    std::filesystem::path data_path = directory_path_;
    std::uint64_t data_offset = entry.offset;
    if (entry.archive_index == kInlineArchive) {
        data_offset += static_cast<std::uint64_t>(12U + (info_.version == 2 ? 16U : 0U)) + info_.tree_size;
    } else {
        auto base = directory_path_.string();
        const auto marker = base.rfind("_dir.vpk");
        if (marker == std::string::npos) throw std::runtime_error("multi-archive VPK must use the _dir.vpk filename");
        std::string archive_filename = "_";
        if (entry.archive_index < 10) archive_filename += "00";
        else if (entry.archive_index < 100) archive_filename += '0';
        archive_filename += std::to_string(entry.archive_index);
        archive_filename += ".vpk";
        base.replace(marker, 8, archive_filename);
        data_path = std::move(base);
    }
    if (!file_cache_) throw std::runtime_error("VPK archive was not initialized");
    auto data = file_cache_->read(data_path, data_offset, entry.length);
    output.insert(output.end(), data.begin(), data.end());
    return output;
}
} // namespace libresource::vpk
