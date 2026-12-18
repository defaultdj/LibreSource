#include "libresource/vpk/archive.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <fstream>
#include <limits>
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

Archive Archive::open(const std::filesystem::path& directory_archive) {
    Reader reader(load(directory_archive));
    if (reader.u32() != kSignature) throw std::runtime_error("invalid VPK signature: " + directory_archive.string());
    Archive archive;
    archive.directory_path_ = directory_archive;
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
                if (reader.u16() != kTerminator) throw std::runtime_error("invalid VPK file terminator");
                archive.info_.entries.push_back(std::move(entry));
            }
        }
    }
    if (reader.position() != tree_end) throw std::runtime_error("VPK tree parser crossed its declared boundary");
    archive.info_.inline_data_size = inline_size;
    return archive;
}

std::optional<std::vector<std::uint8_t>> Archive::read(std::string_view game_path) const {
    const auto wanted = normalized(game_path);
    const auto found = std::find_if(info_.entries.begin(), info_.entries.end(), [&](const Entry& entry) {
        return normalized(entry.path) == wanted;
    });
    if (found == info_.entries.end()) return std::nullopt;

    std::vector<std::uint8_t> output = found->preload_data;
    if (found->archive_index == kInlineArchive) {
        const auto data = load(directory_path_);
        const auto start = static_cast<std::uint64_t>(12U + (info_.version == 2 ? 16U : 0U)) + info_.tree_size + found->offset;
        if (start > data.size() || found->length > data.size() - static_cast<std::size_t>(start))
            throw std::runtime_error("inline VPK entry exceeds archive bounds: " + found->path);
        output.insert(output.end(), data.begin() + static_cast<std::ptrdiff_t>(start),
                      data.begin() + static_cast<std::ptrdiff_t>(start + found->length));
    } else {
        auto base = directory_path_.string();
        const auto marker = base.rfind("_dir.vpk");
        if (marker == std::string::npos) throw std::runtime_error("multi-archive VPK must use the _dir.vpk filename");
        std::string archive_filename = "_";
        if (found->archive_index < 10) archive_filename += "00";
        else if (found->archive_index < 100) archive_filename += '0';
        archive_filename += std::to_string(found->archive_index);
        archive_filename += ".vpk";
        base.replace(marker, 8, archive_filename);
        const auto data = load(base);
        if (found->offset > data.size() || found->length > data.size() - found->offset)
            throw std::runtime_error("VPK entry exceeds archive bounds: " + found->path);
        output.insert(output.end(), data.begin() + static_cast<std::ptrdiff_t>(found->offset),
                      data.begin() + static_cast<std::ptrdiff_t>(found->offset + found->length));
    }
    return output;
}
} // namespace libresource::vpk
