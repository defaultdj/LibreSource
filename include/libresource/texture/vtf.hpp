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

// Decodes common Source VTF v7.0-7.4 2D base-texture formats. For animated
// textures, frame zero is used. Cubemaps, volumes and unsupported pixel formats
// are rejected instead of being guessed.
[[nodiscard]] RgbaTexture decode_vtf(std::span<const std::uint8_t> bytes);
[[nodiscard]] std::string_view vtf_format_name(std::int32_t format) noexcept;

} // namespace libresource::texture
