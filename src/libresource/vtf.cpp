#include "libresource/texture/vtf.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <limits>
#include <stdexcept>
#include <string>

namespace libresource::texture {
namespace {
constexpr std::uint32_t kEnvMapFlag = 0x00004000U;
constexpr std::size_t kMaxDecodedPixels = 64U * 1024U * 1024U;

void require_range(std::span<const std::uint8_t> bytes, std::size_t offset, std::size_t size, const char* label) {
    if (offset > bytes.size() || size > bytes.size() - offset) throw std::runtime_error(std::string("truncated VTF ") + label);
}
std::uint16_t u16(std::span<const std::uint8_t> bytes, std::size_t offset) {
    require_range(bytes, offset, 2, "header");
    return static_cast<std::uint16_t>(bytes[offset] | (static_cast<std::uint16_t>(bytes[offset + 1]) << 8U));
}
std::uint32_t u32(std::span<const std::uint8_t> bytes, std::size_t offset) {
    require_range(bytes, offset, 4, "header");
    return static_cast<std::uint32_t>(bytes[offset]) | (static_cast<std::uint32_t>(bytes[offset + 1]) << 8U) |
        (static_cast<std::uint32_t>(bytes[offset + 2]) << 16U) | (static_cast<std::uint32_t>(bytes[offset + 3]) << 24U);
}
std::int32_t i32(std::span<const std::uint8_t> bytes, std::size_t offset) {
    return std::bit_cast<std::int32_t>(u32(bytes, offset));
}

std::size_t image_size(std::uint32_t width, std::uint32_t height, std::int32_t format) {
    const std::uint64_t pixels = static_cast<std::uint64_t>(width) * height;
    std::uint64_t size{};
    switch (format) {
    case 13: case 20: size = static_cast<std::uint64_t>((width + 3U) / 4U) * ((height + 3U) / 4U) * 8U; break;
    case 14: case 15: size = static_cast<std::uint64_t>((width + 3U) / 4U) * ((height + 3U) / 4U) * 16U; break;
    case 2: case 3: case 9: case 10: size = pixels * 3U; break;
    case 4: case 6: case 17: case 18: case 19: case 22: size = pixels * 2U; break;
    case 0: case 1: case 11: case 12: case 16: case 23: size = pixels * 4U; break;
    case 5: case 7: case 8: size = pixels; break;
    case 24: case 25: size = pixels * 8U; break;
    default: throw std::runtime_error("unsupported VTF image format " + std::to_string(format));
    }
    if (size > std::numeric_limits<std::size_t>::max()) throw std::runtime_error("VTF image payload is too large");
    return static_cast<std::size_t>(size);
}

std::uint8_t expand5(std::uint16_t value) { return static_cast<std::uint8_t>((value * 255U + 15U) / 31U); }
std::uint8_t expand6(std::uint16_t value) { return static_cast<std::uint8_t>((value * 255U + 31U) / 63U); }
using ColorBlock = std::array<std::array<std::uint8_t, 4>, 16>;
ColorBlock decode_color_block(const std::uint8_t* block, bool allow_transparency) {
    const auto color0 = static_cast<std::uint16_t>(block[0] | (static_cast<std::uint16_t>(block[1]) << 8U));
    const auto color1 = static_cast<std::uint16_t>(block[2] | (static_cast<std::uint16_t>(block[3]) << 8U));
    std::array<std::array<std::uint8_t, 4>, 4> colors{};
    const auto unpack = [](std::uint16_t value) {
        return std::array<std::uint8_t, 4>{expand5(static_cast<std::uint16_t>((value >> 11U) & 31U)),
            expand6(static_cast<std::uint16_t>((value >> 5U) & 63U)), expand5(static_cast<std::uint16_t>(value & 31U)), 255};
    };
    colors[0] = unpack(color0); colors[1] = unpack(color1);
    if (allow_transparency && color0 <= color1) {
        for (std::size_t channel = 0; channel < 3; ++channel)
            colors[2][channel] = static_cast<std::uint8_t>((static_cast<unsigned>(colors[0][channel]) + colors[1][channel]) / 2U);
        colors[2][3] = 255;
        colors[3] = {0, 0, 0, 0};
    } else {
        for (std::size_t channel = 0; channel < 3; ++channel) {
            colors[2][channel] = static_cast<std::uint8_t>((2U * colors[0][channel] + colors[1][channel]) / 3U);
            colors[3][channel] = static_cast<std::uint8_t>((colors[0][channel] + 2U * colors[1][channel]) / 3U);
        }
        colors[2][3] = 255; colors[3][3] = 255;
    }
    const std::uint32_t selectors = static_cast<std::uint32_t>(block[4]) |
        (static_cast<std::uint32_t>(block[5]) << 8U) | (static_cast<std::uint32_t>(block[6]) << 16U) |
        (static_cast<std::uint32_t>(block[7]) << 24U);
    ColorBlock result{};
    for (std::uint32_t pixel = 0; pixel < 16; ++pixel) result[pixel] = colors[(selectors >> (pixel * 2U)) & 3U];
    return result;
}

void decode_dxt(std::span<const std::uint8_t> data, std::uint32_t width, std::uint32_t height,
                std::int32_t format, std::vector<std::uint8_t>& output) {
    const auto blocks_x = (width + 3U) / 4U;
    const auto blocks_y = (height + 3U) / 4U;
    const std::size_t block_bytes = (format == 13 || format == 20) ? 8 : 16;
    for (std::uint32_t by = 0; by < blocks_y; ++by) {
        for (std::uint32_t bx = 0; bx < blocks_x; ++bx) {
            const auto* block = data.data() + (static_cast<std::size_t>(by) * blocks_x + bx) * block_bytes;
            const std::uint8_t* color_data = block + (format == 13 || format == 20 ? 0 : 8);
            const auto colors = decode_color_block(color_data, format == 13 || format == 20);
            std::array<std::uint8_t, 8> alpha_table{};
            std::uint64_t alpha_selectors{};
            std::uint64_t alpha_values{};
            if (format == 14) {
                for (std::uint32_t i = 0; i < 8; ++i) alpha_values |= static_cast<std::uint64_t>(block[i]) << (i * 8U);
            } else if (format == 15) {
                alpha_table[0] = block[0]; alpha_table[1] = block[1];
                if (alpha_table[0] > alpha_table[1]) {
                    for (std::uint32_t i = 1; i <= 6; ++i)
                        alpha_table[i + 1] = static_cast<std::uint8_t>(((7U - i) * alpha_table[0] + i * alpha_table[1]) / 7U);
                } else {
                    for (std::uint32_t i = 1; i <= 4; ++i)
                        alpha_table[i + 1] = static_cast<std::uint8_t>(((5U - i) * alpha_table[0] + i * alpha_table[1]) / 5U);
                    alpha_table[6] = 0; alpha_table[7] = 255;
                }
                for (std::uint32_t i = 0; i < 6; ++i) alpha_selectors |= static_cast<std::uint64_t>(block[2 + i]) << (i * 8U);
            }
            for (std::uint32_t py = 0; py < 4; ++py) {
                for (std::uint32_t px = 0; px < 4; ++px) {
                    const auto x = bx * 4U + px, y = by * 4U + py;
                    if (x >= width || y >= height) continue;
                    const auto local = py * 4U + px;
                    const auto destination = (static_cast<std::size_t>(y) * width + x) * 4;
                    const auto& color = colors[local];
                    output[destination] = color[0]; output[destination + 1] = color[1]; output[destination + 2] = color[2];
                    if (format == 14) {
                        const auto alpha = static_cast<std::uint8_t>((alpha_values >> (local * 4U)) & 0xfU);
                        output[destination + 3] = static_cast<std::uint8_t>(alpha * 17U);
                    } else if (format == 15) {
                        output[destination + 3] = alpha_table[(alpha_selectors >> (local * 3U)) & 7U];
                    } else output[destination + 3] = color[3];
                }
            }
        }
    }
}

void decode_pixels(std::span<const std::uint8_t> data, std::uint32_t width, std::uint32_t height,
                   std::int32_t format, std::vector<std::uint8_t>& output) {
    if (format == 13 || format == 14 || format == 15 || format == 20) {
        decode_dxt(data, width, height, format, output);
        return;
    }
    std::uint32_t bytes_per_pixel = 0;
    if (format == 0 || format == 12 || format == 16) bytes_per_pixel = 4;
    else if (format == 2 || format == 3) bytes_per_pixel = 3;
    else throw std::runtime_error("VTF format has a known size but no decoder: " + std::to_string(format));
    for (std::size_t pixel = 0; pixel < static_cast<std::size_t>(width) * height; ++pixel) {
        const auto* source = data.data() + pixel * bytes_per_pixel;
        const auto target = pixel * 4;
        if (format == 0) {
            std::copy_n(source, 4, output.begin() + static_cast<std::ptrdiff_t>(target));
        } else if (format == 12) {
            output[target] = source[2]; output[target + 1] = source[1]; output[target + 2] = source[0]; output[target + 3] = source[3];
        } else if (format == 16) {
            output[target] = source[2]; output[target + 1] = source[1]; output[target + 2] = source[0]; output[target + 3] = 255;
        } else if (format == 2) {
            output[target] = source[0]; output[target + 1] = source[1]; output[target + 2] = source[2]; output[target + 3] = 255;
        } else {
            output[target] = source[2]; output[target + 1] = source[1]; output[target + 2] = source[0]; output[target + 3] = 255;
        }
    }
}
} // namespace

std::string_view vtf_format_name(std::int32_t format) noexcept {
    switch (format) {
    case 0: return "RGBA8888"; case 2: return "RGB888"; case 3: return "BGR888";
    case 12: return "BGRA8888"; case 13: return "DXT1"; case 14: return "DXT3";
    case 15: return "DXT5"; case 16: return "BGRX8888"; case 20: return "DXT1_ONEBITALPHA";
    case -1: return "NONE"; default: return "other/unsupported";
    }
}

RgbaTexture decode_vtf(std::span<const std::uint8_t> bytes, std::uint32_t max_dimension, MipSelection selection) {
    require_range(bytes, 0, 63, "header");
    if (bytes[0] != 'V' || bytes[1] != 'T' || bytes[2] != 'F' || bytes[3] != 0)
        throw std::runtime_error("invalid VTF signature");
    const auto major = u32(bytes, 4), minor = u32(bytes, 8);
    const auto header_size = u32(bytes, 12);
    if (major != 7 || minor > 4) throw std::runtime_error("only VTF versions 7.0 through 7.4 are supported");
    if (header_size > bytes.size() || header_size < (minor >= 3 ? 80U : 63U))
        throw std::runtime_error("invalid VTF header size");
    require_range(bytes, 0, header_size, "header");
    const auto width = u16(bytes, 16), height = u16(bytes, 18);
    const auto flags = u32(bytes, 20);
    const auto frames = u16(bytes, 24);
    const auto high_format = i32(bytes, 52);
    const auto mip_count = bytes[56];
    const auto low_format = i32(bytes, 57);
    const auto low_width = bytes[61], low_height = bytes[62];
    const auto depth = minor >= 2 ? u16(bytes, 63) : 1;
    if (minor >= 2 && header_size < 65) throw std::runtime_error("VTF 7.2+ header is too short for depth field");
    if (width == 0 || height == 0 || frames == 0 || depth != 1 || (flags & kEnvMapFlag) != 0)
        throw std::runtime_error("VTF decoder currently supports 2D non-cubemap textures");
    if (mip_count == 0 || mip_count > std::bit_width(std::max(width, height))) throw std::runtime_error("invalid VTF mip count");
    std::uint32_t selected_mip = 0;
    if (max_dimension != 0) {
        while (selected_mip + 1 < mip_count &&
               (std::max(1U, static_cast<std::uint32_t>(width) >> selected_mip) > max_dimension ||
                std::max(1U, static_cast<std::uint32_t>(height) >> selected_mip) > max_dimension))
            ++selected_mip;
    }
    const auto decoded_width = std::max(1U, static_cast<std::uint32_t>(width) >> selected_mip);
    const auto decoded_height = std::max(1U, static_cast<std::uint32_t>(height) >> selected_mip);
    if (static_cast<std::uint64_t>(decoded_width) * decoded_height > kMaxDecodedPixels)
        throw std::runtime_error("VTF texture exceeds the decoded pixel limit");

    std::size_t data_offset = header_size;
    if (minor < 3) {
        if (low_format != -1) {
            if (low_width == 0 || low_height == 0) throw std::runtime_error("VTF low-resolution image has zero dimensions");
            const auto low_size = image_size(low_width, low_height, low_format);
            require_range(bytes, data_offset, low_size, "low-resolution image");
            data_offset += low_size;
        }
    } else {
        constexpr std::size_t resource_offset = 80;
        constexpr std::uint32_t high_res_resource = 0x00000030U;
        constexpr std::uint32_t no_data_chunk = 0x02000000U;
        const auto resource_count = u32(bytes, 68);
        if (resource_count > 32) throw std::runtime_error("VTF resource dictionary exceeds 32 entries");
        const auto resources_size = static_cast<std::size_t>(resource_count) * 8;
        require_range(bytes, resource_offset, resources_size, "resource dictionary");
        if (resource_offset + resources_size > header_size)
            throw std::runtime_error("VTF resource dictionary exceeds its declared header");
        bool found_high_res = false;
        for (std::uint32_t i = 0; i < resource_count; ++i) {
            const auto entry_offset = resource_offset + static_cast<std::size_t>(i) * 8;
            const auto type = u32(bytes, entry_offset);
            if ((type & 0x00ffffffU) != high_res_resource) continue;
            if ((type & no_data_chunk) != 0) throw std::runtime_error("VTF high-resolution image has no data chunk");
            data_offset = u32(bytes, entry_offset + 4);
            found_high_res = true;
            break;
        }
        if (!found_high_res) throw std::runtime_error("VTF resource dictionary has no high-resolution image");
        if (data_offset < header_size) throw std::runtime_error("VTF high-resolution image overlaps its header");
    }

    RgbaTexture texture{decoded_width, decoded_height, high_format, {}};
    if (selection == MipSelection::chain) texture.lower_mips.resize(mip_count - selected_mip - 1);
    // VTF stores the smallest level first, with consecutive frames per level.
    // Validate every frame of each visited level, but decode only frame zero.
    for (std::uint32_t mip = mip_count; mip-- > selected_mip;) {
        const auto w = std::max(1U, static_cast<std::uint32_t>(width) >> mip);
        const auto h = std::max(1U, static_cast<std::uint32_t>(height) >> mip);
        const auto frame_size = image_size(w, h, high_format);
        if (frame_size > std::numeric_limits<std::size_t>::max() / frames)
            throw std::runtime_error("VTF mip payload is too large");
        const auto size = frame_size * frames;
        require_range(bytes, data_offset, size, "mip image");
        if (mip == selected_mip || selection == MipSelection::chain) {
            auto& pixels = mip == selected_mip ? texture.pixels : texture.lower_mips[mip - selected_mip - 1];
            pixels.resize(static_cast<std::size_t>(w) * h * 4);
            decode_pixels(bytes.subspan(data_offset, frame_size), w, h, high_format, pixels);
        }
        data_offset += size;
    }
    return texture;
}
} // namespace libresource::texture
