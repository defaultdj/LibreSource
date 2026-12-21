#include "libresource/bsp/ambient.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <stdexcept>

namespace libresource::bsp {
namespace {
using Vec3 = std::array<float, 3>;
constexpr std::size_t leaf_size = 32;
constexpr std::size_t sample_size = 28;

std::uint16_t u16(const std::uint8_t* p) {
    return static_cast<std::uint16_t>(p[0] | (p[1] << 8));
}
std::uint32_t u32(const std::uint8_t* p) {
    return u16(p) | (std::uint32_t{u16(p + 2)} << 16);
}
float f32(const std::uint8_t* p) { return std::bit_cast<float>(u32(p)); }
} // namespace

Vec3 AmbientCube::evaluate(const Vec3& normal) const {
    Vec3 result{};
    float length_squared = 0;
    for (std::size_t axis = 0; axis < 3; ++axis) {
        const float weight = normal[axis] * normal[axis];
        length_squared += weight;
        const auto& face = faces[axis * 2 + (normal[axis] < 0)];
        for (std::size_t c = 0; c < 3; ++c) result[c] += weight * face[c];
    }
    if (length_squared > 0 && std::isfinite(length_squared)) {
        for (auto& channel : result) channel /= length_squared;
    } else {
        // Degenerate normals have no preferred direction.
        result = {};
        for (const auto& face : faces)
            for (std::size_t c = 0; c < 3; ++c) result[c] += face[c] / 6.0F;
    }
    return result;
}

LeafAmbientLighting::LeafAmbientLighting(const Map& map) {
    if (map.lumps()[10].version != 1 || map.lumps()[52].version != 0 ||
        map.lumps()[56].version != 1 || !map.lumps()[56].length) return;
    leaves_ = map.lump_bytes(10);
    indices_ = map.lump_bytes(52);
    samples_ = map.lump_bytes(56);
    if (leaves_.size() % leaf_size || indices_.size() != leaves_.size() / leaf_size * 4 ||
        samples_.size() % sample_size)
        throw std::runtime_error("malformed BSP leaf ambient lighting tables");

    const auto models = map.lump_bytes(14);
    nodes_ = map.lump_bytes(5);
    planes_ = map.lump_bytes(1);
    if (models.size() >= 48 && models.size() % 48 == 0 && nodes_.size() % 32 == 0 && planes_.size() % 20 == 0)
        root_ = std::bit_cast<std::int32_t>(u32(models.data() + 36));
}

std::optional<std::size_t> LeafAmbientLighting::find_leaf(const Vec3& position) const {
    if (!root_) return std::nullopt;
    auto node = *root_;
    // Bound traversal even for cyclic or pathologically deep input.
    for (std::size_t depth = 0; node >= 0; ++depth) {
        if (depth >= 256 || static_cast<std::size_t>(node) >= nodes_.size() / 32) return std::nullopt;
        const auto* record = nodes_.data() + static_cast<std::size_t>(node) * 32;
        const auto plane = u32(record);
        if (plane >= planes_.size() / 20) return std::nullopt;
        const auto* p = planes_.data() + static_cast<std::size_t>(plane) * 20;
        const float side = position[0] * f32(p) + position[1] * f32(p + 4) +
                           position[2] * f32(p + 8) - f32(p + 12);
        if (!std::isfinite(side)) return std::nullopt;
        node = std::bit_cast<std::int32_t>(u32(record + (side >= 0 ? 4 : 8)));
    }
    return static_cast<std::size_t>(-1 - node);
}

std::optional<AmbientCube> LeafAmbientLighting::sample_leaf(std::size_t leaf, const Vec3& position) const {
    if (leaf >= leaves_.size() / leaf_size) return std::nullopt;
    const auto* record = leaves_.data() + leaf * leaf_size;
    if (u32(record) & kContentsSolid) return std::nullopt;
    const auto* index = indices_.data() + leaf * 4;
    const auto count = u16(index);
    const auto first = u16(index + 2);
    if (!count || count > 16 || std::size_t{first} + count > samples_.size() / sample_size)
        return std::nullopt;

    Vec3 mins{}, extents{};
    for (std::size_t axis = 0; axis < 3; ++axis) {
        mins[axis] = std::bit_cast<std::int16_t>(u16(record + 8 + axis * 2));
        const float high = std::bit_cast<std::int16_t>(u16(record + 14 + axis * 2));
        if (high < mins[axis]) return std::nullopt;
        extents[axis] = (high - mins[axis]) / 255.0F;
    }

    std::array<std::array<double, 3>, 6> sum{};
    double total = 0;
    for (std::size_t i = 0; i < count; ++i) {
        const auto* probe = samples_.data() + (first + i) * sample_size;
        float distance_squared = 0;
        for (std::size_t axis = 0; axis < 3; ++axis) {
            const float delta = position[axis] - (mins[axis] + extents[axis] * probe[24 + axis]);
            distance_squared += delta * delta;
        }
        const float weight = 1.0F / (1.0F + distance_squared);
        total += weight;
        for (std::size_t face = 0; face < 6; ++face) {
            const auto* color = probe + face * 4;
            // Leaf ambient samples already encode linear intensity, unlike the
            // byte-scale face lighting. Saturate only after spatial blending.
            const auto exponent = std::bit_cast<std::int8_t>(color[3]);
            const double scale = std::ldexp(1.0, exponent);
            for (std::size_t c = 0; c < 3; ++c)
                sum[face][c] += weight * color[c] * scale;
        }
    }
    if (!(total > 0)) return std::nullopt;
    AmbientCube cube;
    for (std::size_t face = 0; face < 6; ++face)
        for (std::size_t c = 0; c < 3; ++c)
            cube.faces[face][c] = static_cast<float>(std::min(sum[face][c] / total, 1.0));
    return cube;
}

std::optional<AmbientCube> LeafAmbientLighting::sample(const Vec3& position,
                                                       std::optional<std::uint16_t> fallback_leaf) const {
    if (samples_.empty()) return std::nullopt;
    const auto leaf = find_leaf(position);
    if (leaf) {
        if (auto result = sample_leaf(*leaf, position)) return result;
    }
    // A prop pivot or bounding-box center can be inside a solid brush.
    if (fallback_leaf) return sample_leaf(*fallback_leaf, position);
    return std::nullopt;
}
} // namespace libresource::bsp
