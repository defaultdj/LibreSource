#pragma once

#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace libresource::texture {

struct RgbaTexture {
    std::uint32_t width{};
    std::uint32_t height{};
    std::int32_t image_format{};
    std::vector<std::uint8_t> pixels;
};

// Decodes the common Source VTF v7.0-7.2 2D image formats used by base
// textures. Animated, cubemap, volume, palette and resource-dictionary VTFs
// are intentionally rejected instead of being guessed.
[[nodiscard]] RgbaTexture decode_vtf(std::span<const std::uint8_t> bytes);
[[nodiscard]] std::string_view vtf_format_name(std::int32_t format) noexcept;

} // namespace libresource::texture
