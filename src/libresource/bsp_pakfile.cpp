#include "libresource/bsp/pakfile.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <limits>
#include <stdexcept>
#ifdef LIBRESOURCE_HAS_ZLIB
#include <zlib.h>
#endif

namespace libresource::bsp {
namespace {
std::uint16_t u16(std::span<const std::uint8_t> b, std::size_t p) {
    if (p > b.size() || b.size() - p < 2) throw std::runtime_error("truncated BSP pakfile ZIP record");
    return static_cast<std::uint16_t>(b[p] | (static_cast<std::uint16_t>(b[p + 1]) << 8U));
}
std::uint32_t u32(std::span<const std::uint8_t> b, std::size_t p) {
    if (p > b.size() || b.size() - p < 4) throw std::runtime_error("truncated BSP pakfile ZIP record");
    return static_cast<std::uint32_t>(b[p]) | (static_cast<std::uint32_t>(b[p + 1]) << 8U) |
        (static_cast<std::uint32_t>(b[p + 2]) << 16U) | (static_cast<std::uint32_t>(b[p + 3]) << 24U);
}
std::string normalize(std::string_view path) {
    if (path.empty() || path.find('\0') != std::string_view::npos) throw std::runtime_error("invalid path in BSP pakfile");
    std::string result(path);
    std::replace(result.begin(), result.end(), '\\', '/');
    if (result.front() == '/' || result.find(':') != std::string::npos) throw std::runtime_error("absolute path in BSP pakfile");
    std::string normalized;
    std::size_t cursor = 0;
    while (cursor <= result.size()) {
        const auto end = result.find('/', cursor);
        const auto component = result.substr(cursor, end == std::string::npos ? result.size() - cursor : end - cursor);
        if (component == "..") throw std::runtime_error("parent traversal path in BSP pakfile");
        if (!component.empty() && component != ".") {
            if (!normalized.empty()) normalized.push_back('/');
            for (const unsigned char c : component) normalized.push_back(static_cast<char>(std::tolower(c)));
        }
        if (end == std::string::npos) break;
        cursor = end + 1;
    }
    return normalized;
}
std::uint32_t crc32_bytes(std::span<const std::uint8_t> data) {
    std::uint32_t crc = 0xffffffffU;
    for (const auto byte : data) {
        crc ^= byte;
        for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1U) ^ (0xedb88320U & (0U - (crc & 1U)));
    }
    return ~crc;
}
}

PakFile PakFile::parse(std::span<const std::uint8_t> bytes) {
    constexpr std::uint32_t eocd_signature = 0x06054b50U;
    constexpr std::uint32_t central_signature = 0x02014b50U;
    constexpr std::uint32_t local_signature = 0x04034b50U;
    if (bytes.size() < 22) throw std::runtime_error("BSP pakfile is shorter than a ZIP end record");
    const auto scan_start = bytes.size() > 65557 ? bytes.size() - 65557 : 0;
    std::size_t eocd = bytes.size();
    for (std::size_t p = bytes.size() - 22;; --p) {
        if (u32(bytes, p) == eocd_signature) { eocd = p; break; }
        if (p == scan_start) break;
    }
    if (eocd == bytes.size()) throw std::runtime_error("BSP pakfile has no ZIP end record");
    const auto comment_length = u16(bytes, eocd + 20);
    if (eocd + 22U + comment_length != bytes.size()) throw std::runtime_error("invalid BSP pakfile ZIP comment bounds");
    if (u16(bytes, eocd + 4) != 0 || u16(bytes, eocd + 6) != 0 ||
        u16(bytes, eocd + 8) != u16(bytes, eocd + 10)) throw std::runtime_error("multi-disk BSP pakfiles are unsupported");
    const auto count = u16(bytes, eocd + 10);
    const auto directory_size = u32(bytes, eocd + 12);
    const auto directory_offset = u32(bytes, eocd + 16);
    if (count == 0xffffU || directory_size == 0xffffffffU || directory_offset == 0xffffffffU)
        throw std::runtime_error("ZIP64 BSP pakfiles are unsupported");
    if (static_cast<std::uint64_t>(directory_offset) + directory_size > eocd)
        throw std::runtime_error("BSP pakfile ZIP directory exceeds bounds");

    PakFile archive;
    archive.bytes_.assign(bytes.begin(), bytes.end());
    std::size_t cursor = directory_offset;
    for (std::uint32_t i = 0; i < count; ++i) {
        if (u32(bytes, cursor) != central_signature) throw std::runtime_error("invalid BSP pakfile central-directory record");
        const auto flags = u16(bytes, cursor + 8);
        const auto method = u16(bytes, cursor + 10);
        const auto crc = u32(bytes, cursor + 16);
        const auto compressed_size = u32(bytes, cursor + 20);
        const auto size = u32(bytes, cursor + 24);
        if (size > 256U * 1024U * 1024U) throw std::runtime_error("BSP pakfile entry exceeds 256 MiB safety limit");
        const auto name_size = u16(bytes, cursor + 28);
        const auto extra_size = u16(bytes, cursor + 30);
        const auto file_comment_size = u16(bytes, cursor + 32);
        const auto local_offset = u32(bytes, cursor + 42);
        const auto record_size = 46ULL + name_size + extra_size + file_comment_size;
        if (record_size > bytes.size() - cursor || cursor + record_size > static_cast<std::uint64_t>(directory_offset) + directory_size)
            throw std::runtime_error("BSP pakfile central-directory entry exceeds bounds");
        if ((flags & 1U) != 0U) throw std::runtime_error("encrypted BSP pakfile entries are unsupported");
        const std::string raw_name(reinterpret_cast<const char*>(bytes.data() + cursor + 46), name_size);
        const auto name = normalize(raw_name);
        const auto local_start = static_cast<std::size_t>(local_offset);
        if (local_start > bytes.size() || bytes.size() - local_start < 30 || u32(bytes, local_start) != local_signature)
            throw std::runtime_error("invalid BSP pakfile local-file record");
        if (u16(bytes, local_start + 6) != flags || u16(bytes, local_start + 8) != method)
            throw std::runtime_error("BSP pakfile local and central headers disagree");
        const auto local_name_size = u16(bytes, local_start + 26);
        const auto local_extra_size = u16(bytes, local_start + 28);
        if (local_name_size != name_size || local_name_size > bytes.size() - (local_start + 30) ||
            !std::equal(bytes.begin() + static_cast<std::ptrdiff_t>(local_start + 30),
                        bytes.begin() + static_cast<std::ptrdiff_t>(local_start + 30 + local_name_size),
                        reinterpret_cast<const std::uint8_t*>(raw_name.data())))
            throw std::runtime_error("BSP pakfile local and central filenames disagree");
        const auto data_offset_64 = static_cast<std::uint64_t>(local_start) + 30 + local_name_size + local_extra_size;
        if (data_offset_64 > std::numeric_limits<std::uint32_t>::max() || data_offset_64 + compressed_size > bytes.size())
            throw std::runtime_error("BSP pakfile asset exceeds archive bounds");
        if (name.empty()) throw std::runtime_error("empty normalized path in BSP pakfile");
        Entry entry{method, crc, compressed_size, size, static_cast<std::uint32_t>(data_offset_64)};
        if (!archive.entries_.emplace(name, entry).second) throw std::runtime_error("duplicate path in BSP pakfile");
        cursor += static_cast<std::size_t>(record_size);
    }
    if (cursor != static_cast<std::uint64_t>(directory_offset) + directory_size)
        throw std::runtime_error("BSP pakfile directory size does not match its entries");
    return archive;
}

std::optional<std::vector<std::uint8_t>> PakFile::read(std::string_view path) const {
    const auto key = normalize(path);
    const auto found = entries_.find(key);
    if (found == entries_.end()) return std::nullopt;
    const auto& entry = found->second;
    const auto input = std::span<const std::uint8_t>(bytes_).subspan(entry.data_offset, entry.compressed_size);
    std::vector<std::uint8_t> output(entry.size);
    if (entry.method == 0) {
        if (entry.compressed_size != entry.size) throw std::runtime_error("stored BSP pakfile entry has mismatched sizes");
        std::copy(input.begin(), input.end(), output.begin());
    } else if (entry.method == 8) {
#ifdef LIBRESOURCE_HAS_ZLIB
        z_stream stream{};
        stream.next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(input.data()));
        stream.avail_in = static_cast<uInt>(input.size());
        stream.next_out = reinterpret_cast<Bytef*>(output.data());
        stream.avail_out = static_cast<uInt>(output.size());
        if (inflateInit2(&stream, -MAX_WBITS) != Z_OK) throw std::runtime_error("cannot initialize ZIP deflate decoder");
        const auto result = inflate(&stream, Z_FINISH);
        const auto input_used = stream.total_in;
        const auto output_used = stream.total_out;
        inflateEnd(&stream);
        if (result != Z_STREAM_END || input_used != input.size() || output_used != output.size())
            throw std::runtime_error("failed to decompress BSP pakfile entry");
#else
        throw std::runtime_error("deflated BSP pakfile assets require zlib");
#endif
    } else {
        throw std::runtime_error("unsupported BSP pakfile ZIP compression method " + std::to_string(entry.method));
    }
    if (crc32_bytes(output) != entry.crc32) throw std::runtime_error("BSP pakfile asset CRC mismatch");
    return output;
}

std::vector<std::string> PakFile::entries() const {
    std::vector<std::string> result;
    result.reserve(entries_.size());
    for (const auto& [name, entry] : entries_) { (void)entry; result.push_back(name); }
    std::sort(result.begin(), result.end());
    return result;
}

} // namespace libresource::bsp
