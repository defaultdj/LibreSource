#pragma once

#include <cstdint>
#include <span>
#include <vector>

namespace libresource::bsp {

// Source BSP visibility lump parser. Each cluster row is decoded from the
// Source zero-run RLE representation into a bitset of visible clusters.
class Visibility {
public:
    static Visibility parse(std::span<const std::uint8_t> lump);
    [[nodiscard]] std::uint32_t cluster_count() const noexcept { return cluster_count_; }
    [[nodiscard]] std::vector<std::uint8_t> pvs(std::uint32_t cluster) const;
    [[nodiscard]] std::vector<std::uint8_t> pas(std::uint32_t cluster) const;
    [[nodiscard]] std::vector<std::uint32_t> visible_clusters(std::uint32_t cluster) const;

private:
    struct Offsets { std::int32_t pvs{-1}; std::int32_t pas{-1}; };
    [[nodiscard]] std::vector<std::uint8_t> decompress(std::int32_t offset) const;
    std::vector<std::uint8_t> lump_;
    std::vector<Offsets> offsets_;
    std::uint32_t cluster_count_{};
};

} // namespace libresource::bsp
