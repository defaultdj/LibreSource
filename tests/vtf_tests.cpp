#include "libresource/texture/vtf.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
void set16(std::vector<std::uint8_t>& bytes, std::size_t offset, std::uint16_t value) {
    bytes.at(offset) = static_cast<std::uint8_t>(value);
    bytes.at(offset + 1) = static_cast<std::uint8_t>(value >> 8U);
}
void set32(std::vector<std::uint8_t>& bytes, std::size_t offset, std::uint32_t value) {
    for (unsigned shift = 0; shift < 32; shift += 8) bytes.at(offset + shift / 8) = static_cast<std::uint8_t>(value >> shift);
}
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
std::vector<std::uint8_t> header(std::uint16_t width, std::uint16_t height, std::int32_t format, std::uint8_t mip_count = 1) {
    std::vector<std::uint8_t> bytes(80, 0);
    bytes[0] = 'V'; bytes[1] = 'T'; bytes[2] = 'F'; bytes[3] = 0;
    set32(bytes, 4, 7); set32(bytes, 8, 2); set32(bytes, 12, 80);
    set16(bytes, 16, width); set16(bytes, 18, height); set16(bytes, 24, 1);
    set32(bytes, 52, static_cast<std::uint32_t>(format));
    bytes[56] = mip_count;
    set32(bytes, 57, 0xffffffffU);
    set16(bytes, 63, 1);
    return bytes;
}
}

int main() {
    try {
        auto rgba_file = header(2, 1, 0);
        rgba_file.insert(rgba_file.end(), {255, 0, 0, 255, 0, 255, 0, 128});
        const auto rgba = libresource::texture::decode_vtf(rgba_file);
        require(rgba.width == 2 && rgba.height == 1, "RGBA VTF dimensions are wrong");
        require(rgba.pixels == std::vector<std::uint8_t>({255, 0, 0, 255, 0, 255, 0, 128}), "RGBA VTF decode failed");

        auto bgra_file = header(1, 1, 12);
        bgra_file.insert(bgra_file.end(), {10, 20, 30, 40});
        const auto bgra = libresource::texture::decode_vtf(bgra_file);
        require(bgra.pixels == std::vector<std::uint8_t>({30, 20, 10, 40}), "BGRA channel order is wrong");

        auto dxt1_file = header(4, 4, 13);
        dxt1_file.insert(dxt1_file.end(), {0x00, 0xf8, 0x00, 0x00, 0, 0, 0, 0});
        const auto dxt1 = libresource::texture::decode_vtf(dxt1_file);
        require(dxt1.pixels[0] == 255 && dxt1.pixels[1] == 0 && dxt1.pixels[2] == 0 && dxt1.pixels[3] == 255,
                "DXT1 solid-red block decode failed");

        auto dxt1_cutout_file = header(4, 4, 13);
        dxt1_cutout_file.insert(dxt1_cutout_file.end(), {0, 0, 0x00, 0xf8, 0x03, 0, 0, 0});
        const auto dxt1_cutout = libresource::texture::decode_vtf(dxt1_cutout_file);
        require(dxt1_cutout.pixels[3] == 0 && dxt1_cutout.pixels[7] == 255,
                "DXT1 transparent selector was not preserved for alpha-tested materials");

        auto lowres_file = header(4, 4, 13);
        set32(lowres_file, 57, 13); lowres_file[61] = 4; lowres_file[62] = 4;
        lowres_file.insert(lowres_file.end(), 8, 0xaa); // thumbnail precedes high-resolution image
        lowres_file.insert(lowres_file.end(), {0x00, 0xf8, 0x00, 0x00, 0, 0, 0, 0});
        const auto lowres = libresource::texture::decode_vtf(lowres_file);
        require(lowres.pixels[0] == 255 && lowres.pixels[1] == 0, "VTF low-resolution payload was not skipped");

        auto dxt5_file = header(4, 4, 15);
        dxt5_file.insert(dxt5_file.end(), {255, 0, 0, 0, 0, 0, 0, 0, 0x00, 0xf8, 0x00, 0x00, 0, 0, 0, 0});
        const auto dxt5 = libresource::texture::decode_vtf(dxt5_file);
        require(dxt5.pixels[0] == 255 && dxt5.pixels[3] == 255, "DXT5 block decode failed");

        auto mip_file = header(8, 8, 0, 2);
        mip_file.insert(mip_file.end(), 4U * 4U * 4U, 0xee); // first stored mip is 4x4
        mip_file.insert(mip_file.end(), 8U * 8U * 4U, 0x42); // top mip
        const auto mip = libresource::texture::decode_vtf(mip_file);
        require(mip.pixels.front() == 0x42, "VTF mip ordering was not handled");
        const auto preview_mip = libresource::texture::decode_vtf(mip_file, 4);
        require(preview_mip.width == 4 && preview_mip.height == 4 && preview_mip.pixels.front() == 0xee,
                "VTF preview decode did not select the largest mip under its dimension limit");

        using libresource::texture::MipSelection;
        using libresource::texture::decode_vtf;
        require(mip.lower_mips.empty(), "single-level decode retained other levels");
        const auto partial = decode_vtf(mip_file, 0, MipSelection::chain);
        require(partial.lower_mips.size() == 1 && partial.lower_mips.front().size() == 64 &&
                partial.lower_mips.front()[0] == 0xee && partial.byte_size() == 320,
                "partial mip chain was not retained");

        // Rectangular animated chain: the second frame must be skipped at every level.
        auto chain = header(8, 2, 0, 4);
        set16(chain, 24, 2);
        for (const auto pixels : {1, 2, 4, 16}) {
            chain.insert(chain.end(), pixels * 4, static_cast<std::uint8_t>(pixels));
            chain.insert(chain.end(), pixels * 4, 0xff);
        }
        const auto limited = decode_vtf(chain, 4, MipSelection::chain);
        require(limited.width == 4 && limited.height == 1 && limited.pixels[0] == 4 &&
                limited.mip_count() == 3 && limited.lower_mips[0][3] == 2 &&
                limited.lower_mips[1][3] == 1 && limited.byte_size() == 28,
                "animated VTF mip selection, order or alpha failed");
        auto blocks = header(4, 4, 13, 3);
        for (const auto* frame : {&dxt1_cutout_file, &dxt1_file, &dxt1_file})
            blocks.insert(blocks.end(), frame->begin() + 80, frame->end());
        const auto decoded = decode_vtf(blocks, 0, MipSelection::chain);
        require(decoded.mip_count() == 3 && decoded.lower_mips[0].size() == 16 &&
                decoded.lower_mips[0][0] == 255 && decoded.lower_mips[1].size() == 4 &&
                decoded.lower_mips[1][3] == 0, "sub-block DXT mip decode lost alpha");
        const auto invalid_chain = [](const auto& bytes) {
            try { (void)decode_vtf(bytes, 0, MipSelection::chain); }
            catch (const std::runtime_error&) { return true; }
            return false;
        };
        chain.pop_back();
        require(invalid_chain(chain), "truncated frame accepted");
        blocks[56] = 4;
        blocks.insert(blocks.end(), 8, 0);
        require(invalid_chain(blocks), "mip levels beyond 1x1 accepted");

        auto animated_legacy = header(1, 1, 0);
        set16(animated_legacy, 24, 2);
        animated_legacy.insert(animated_legacy.end(), {255, 0, 0, 255, 0, 255, 0, 255});
        const auto first_legacy_frame = libresource::texture::decode_vtf(animated_legacy);
        require(first_legacy_frame.pixels == std::vector<std::uint8_t>({255, 0, 0, 255}),
                "legacy animated VTF did not decode its first frame");

        auto resource_vtf = header(1, 1, 0);
        resource_vtf.resize(88);
        set32(resource_vtf, 8, 3); set32(resource_vtf, 12, 88); set16(resource_vtf, 24, 2);
        set32(resource_vtf, 68, 1); set32(resource_vtf, 80, 0x30); set32(resource_vtf, 84, 88);
        resource_vtf.insert(resource_vtf.end(), {0, 0, 255, 255, 255, 0, 0, 255});
        const auto first_resource_frame = libresource::texture::decode_vtf(resource_vtf);
        require(first_resource_frame.pixels == std::vector<std::uint8_t>({0, 0, 255, 255}),
                "VTF 7.3 resource dictionary or first-frame selection failed");

        auto invalid = rgba_file;
        invalid[0] = 'X';
        bool rejected = false;
        try { (void)libresource::texture::decode_vtf(invalid); }
        catch (const std::runtime_error&) { rejected = true; }
        require(rejected, "invalid VTF signature was not rejected");
        std::cout << "VTF tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "VTF test failed: " << error.what() << '\n';
        return 1;
    }
}
