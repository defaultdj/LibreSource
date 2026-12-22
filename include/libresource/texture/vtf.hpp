#pragma once

#include <cstddef>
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
    // Tightly packed RGBA8 levels after the selected base, largest to smallest.
    std::vector<std::vector<std::uint8_t>> lower_mips{};

    [[nodiscard]] std::uint32_t mip_count() const noexcept {
        return 1U + static_cast<std::uint32_t>(lower_mips.size());
    }
    [[nodiscard]] std::size_t byte_size() const noexcept {
        auto bytes = pixels.size();
        for (const auto& mip : lower_mips) bytes += mip.size();
        return bytes;
    }
};

enum class MipSelection { single, chain };

// Decodes common Source VTF v7.0-7.4 2D base-texture formats. For animated
// textures, frame zero is used. Cubemaps, volumes and unsupported pixel formats
// are rejected instead of being guessed.
// max_dimension=0 decodes the highest-resolution mip; otherwise choose the largest mip
// whose dimensions fit the requested limit (when the VTF contains a suitable mip).
[[nodiscard]] RgbaTexture decode_vtf(std::span<const std::uint8_t> bytes,
                                      std::uint32_t max_dimension = 0,
                                      MipSelection selection = MipSelection::single);
[[nodiscard]] std::string_view vtf_format_name(std::int32_t format) noexcept;

} // namespace libresource::texture
