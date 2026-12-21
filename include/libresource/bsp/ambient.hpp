#pragma once

#include "libresource/bsp/map.hpp"

namespace libresource::bsp {

// Linear incident light in world-space +X, -X, +Y, -Y, +Z, -Z order.
struct AmbientCube {
    std::array<std::array<float, 3>, 6> faces{};
    [[nodiscard]] std::array<float, 3> evaluate(const std::array<float, 3>& normal) const;
};

// Non-owning view of indexed LDR probes. Keep the source map alive.
class LeafAmbientLighting {
public:
    explicit LeafAmbientLighting(const Map& map);
    LeafAmbientLighting(Map&&) = delete;
    [[nodiscard]] std::optional<AmbientCube> sample(const std::array<float, 3>& position,
        std::optional<std::uint16_t> fallback_leaf = std::nullopt) const;

private:
    [[nodiscard]] std::optional<std::size_t> find_leaf(const std::array<float, 3>& position) const;
    [[nodiscard]] std::optional<AmbientCube> sample_leaf(std::size_t leaf,
        const std::array<float, 3>& position) const;

    std::span<const std::uint8_t> planes_, nodes_, leaves_, indices_, samples_;
    std::optional<std::int32_t> root_;
};

} // namespace libresource::bsp
