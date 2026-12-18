#include "libresource/bsp/visibility.hpp"

#include <algorithm>
#include <bit>
#include <limits>
#include <stdexcept>

namespace libresource::bsp {
namespace {
std::int32_t read_i32(std::span<const std::uint8_t> bytes, std::size_t offset) {
    if (offset > bytes.size() || 4 > bytes.size() - offset) throw std::runtime_error("truncated BSP visibility header");
    const auto value = static_cast<std::uint32_t>(bytes[offset]) |
        (static_cast<std::uint32_t>(bytes[offset + 1]) << 8U) |
        (static_cast<std::uint32_t>(bytes[offset + 2]) << 16U) |
        (static_cast<std::uint32_t>(bytes[offset + 3]) << 24U);
    return std::bit_cast<std::int32_t>(value);
}
}

Visibility Visibility::parse(std::span<const std::uint8_t> lump) {
    const auto count = read_i32(lump, 0);
    if (count < 0 || count > 1024 * 1024) throw std::runtime_error("invalid BSP visibility cluster count");
    const auto table_end = 4ULL + static_cast<std::uint64_t>(count) * 8ULL;
    if (table_end > lump.size()) throw std::runtime_error("BSP visibility offset table exceeds lump bounds");
    Visibility result;
    result.lump_.assign(lump.begin(), lump.end());
    result.cluster_count_ = static_cast<std::uint32_t>(count);
    result.offsets_.reserve(static_cast<std::size_t>(count));
    for (std::int32_t cluster = 0; cluster < count; ++cluster) {
        const auto offset = 4 + static_cast<std::size_t>(cluster) * 8;
        result.offsets_.push_back({read_i32(lump, offset), read_i32(lump, offset + 4)});
    }
    for (const auto& offsets : result.offsets_) {
        for (const auto offset : {offsets.pvs, offsets.pas}) {
            if (offset < 0) continue;
            if (static_cast<std::uint64_t>(offset) < table_end || static_cast<std::uint64_t>(offset) >= lump.size())
                throw std::runtime_error("BSP visibility row offset is outside compressed data");
        }
    }
    return result;
}

std::vector<std::uint8_t> Visibility::decompress(std::int32_t offset) const {
    const auto row_bytes = (static_cast<std::size_t>(cluster_count_) + 7) / 8;
    std::vector<std::uint8_t> row(row_bytes, 0);
    if (offset < 0) {
        // A missing visibility row must not accidentally hide world geometry.
        std::fill(row.begin(), row.end(), 0xff);
    } else {
        std::size_t input = static_cast<std::size_t>(offset);
        std::size_t output = 0;
        while (output < row_bytes) {
            if (input >= lump_.size()) throw std::runtime_error("truncated BSP visibility RLE row");
            const auto value = lump_[input++];
            if (value != 0) {
                row[output++] = value;
                continue;
            }
            if (input >= lump_.size()) throw std::runtime_error("truncated BSP visibility zero-run");
            const auto run = lump_[input++];
            if (run == 0 || run > row_bytes - output) throw std::runtime_error("invalid BSP visibility zero-run length");
            output += run;
        }
    }
    if (cluster_count_ % 8 != 0 && !row.empty())
        row.back() &= static_cast<std::uint8_t>((1U << (cluster_count_ % 8)) - 1U);
    return row;
}

std::vector<std::uint8_t> Visibility::pvs(std::uint32_t cluster) const {
    if (cluster >= cluster_count_) throw std::out_of_range("BSP visibility cluster index is out of range");
    return decompress(offsets_[cluster].pvs);
}

std::vector<std::uint8_t> Visibility::pas(std::uint32_t cluster) const {
    if (cluster >= cluster_count_) throw std::out_of_range("BSP visibility cluster index is out of range");
    return decompress(offsets_[cluster].pas);
}

std::vector<std::uint32_t> Visibility::visible_clusters(std::uint32_t cluster) const {
    const auto row = pvs(cluster);
    std::vector<std::uint32_t> visible;
    for (std::uint32_t candidate = 0; candidate < cluster_count_; ++candidate)
        if ((row[candidate / 8] & (1U << (candidate % 8))) != 0) visible.push_back(candidate);
    return visible;
}
} // namespace libresource::bsp
