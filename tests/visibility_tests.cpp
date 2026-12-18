#include "libresource/bsp/visibility.hpp"

#include <iostream>
#include <stdexcept>
#include <vector>

namespace {
void put32(std::vector<std::uint8_t>& bytes, std::uint32_t value) {
    for (unsigned shift = 0; shift < 32; shift += 8) bytes.push_back(static_cast<std::uint8_t>(value >> shift));
}
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
}

int main() {
    try {
        // Three one-byte PVS/PAS rows. The third PVS is a zero-run encoded row.
        std::vector<std::uint8_t> lump;
        put32(lump, 3);
        put32(lump, 28); put32(lump, 29);
        put32(lump, 30); put32(lump, 31);
        put32(lump, 32); put32(lump, 34);
        lump.insert(lump.end(), {0x03, 0x07, 0x02, 0x07, 0x00, 0x01, 0x07});
        const auto visibility = libresource::bsp::Visibility::parse(lump);
        require(visibility.cluster_count() == 3, "wrong visibility cluster count");
        require(visibility.visible_clusters(0) == std::vector<std::uint32_t>({0, 1}), "PVS bitset decode failed");
        require(visibility.visible_clusters(1) == std::vector<std::uint32_t>({1}), "second PVS row decode failed");
        require(visibility.visible_clusters(2).empty(), "zero-run RLE decode failed");
        require(visibility.pas(2) == std::vector<std::uint8_t>({7}), "PAS row decode failed");

        bool malformed_rejected = false;
        lump[33] = 0; lump[34] = 0; // run length zero is invalid
        try { (void)libresource::bsp::Visibility::parse(lump).pvs(2); }
        catch (const std::runtime_error&) { malformed_rejected = true; }
        require(malformed_rejected, "invalid visibility RLE was not rejected");
        std::cout << "BSP visibility tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Visibility test failed: " << error.what() << '\n';
        return 1;
    }
}
