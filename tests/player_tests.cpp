#include "libresource/player/controller.hpp"

#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <utility>
#include <vector>

namespace {
constexpr std::size_t header_size = 1036;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void put16(std::vector<std::uint8_t>& bytes, std::uint16_t value) {
    bytes.push_back(static_cast<std::uint8_t>(value));
    bytes.push_back(static_cast<std::uint8_t>(value >> 8U));
}

void put32(std::vector<std::uint8_t>& bytes, std::uint32_t value) {
    for (unsigned shift = 0; shift < 32; shift += 8)
        bytes.push_back(static_cast<std::uint8_t>(value >> shift));
}

void add_float(std::vector<std::uint8_t>& bytes, float value) {
    put32(bytes, std::bit_cast<std::uint32_t>(value));
}

void append_lump(std::vector<std::uint8_t>& file, std::size_t index,
                 const std::vector<std::uint8_t>& lump) {
    while (file.size() % 4 != 0) file.push_back(0);
    const auto offset = static_cast<std::uint32_t>(file.size());
    const auto length = static_cast<std::uint32_t>(lump.size());
    for (unsigned shift = 0; shift < 32; shift += 8) {
        file.at(8 + index * 16 + shift / 8) = static_cast<std::uint8_t>(offset >> shift);
        file.at(12 + index * 16 + shift / 8) = static_cast<std::uint8_t>(length >> shift);
    }
    file.insert(file.end(), lump.begin(), lump.end());
}

libresource::bsp::Map make_collision_map() {
    std::vector<std::uint8_t> bytes;
    put32(bytes, 0x50534256U);
    put32(bytes, 20U);
    for (std::size_t i = 0; i < 64; ++i) {
        put32(bytes, 0); put32(bytes, 0); put32(bytes, 0); put32(bytes, 0);
    }
    put32(bytes, 0);
    require(bytes.size() == header_size, "player fixture BSP header has the wrong size");

    const std::array<std::pair<std::array<float, 3>, float>, 12> planes{{
        {{{1, 0, 0}}, 64}, {{{-1, 0, 0}}, 64}, {{{0, 1, 0}}, 64},
        {{{0, -1, 0}}, 64}, {{{0, 0, 1}}, 128}, {{{0, 0, -1}}, 0},
        {{{1, 0, 0}}, 1000}, {{{-1, 0, 0}}, 1000}, {{{0, 1, 0}}, 1000},
        {{{0, -1, 0}}, 1000}, {{{0, 0, 1}}, 0}, {{{0, 0, -1}}, 128}
    }};
    std::vector<std::uint8_t> plane_lump;
    for (const auto& [normal, distance] : planes) {
        for (const auto component : normal) add_float(plane_lump, component);
        add_float(plane_lump, distance);
        put32(plane_lump, 0);
    }
    append_lump(bytes, 1, plane_lump);

    std::vector<std::uint8_t> brush_lump;
    put32(brush_lump, 0); put32(brush_lump, 6); put32(brush_lump, libresource::bsp::kContentsSolid);
    put32(brush_lump, 6); put32(brush_lump, 6); put32(brush_lump, libresource::bsp::kContentsSolid);
    append_lump(bytes, 18, brush_lump);

    std::vector<std::uint8_t> side_lump;
    for (std::uint16_t plane = 0; plane < 12; ++plane) {
        put16(side_lump, plane); put16(side_lump, 0xFFFFU); put16(side_lump, 0xFFFFU);
        side_lump.push_back(0); side_lump.push_back(0);
    }
    append_lump(bytes, 19, side_lump);
    return libresource::bsp::Map::from_bytes(std::move(bytes), "player-controller-fixture.bsp");
}
}

int main() {
    const auto map = make_collision_map();
    const libresource::player::Controller controller;
    const libresource::bsp::PlayerSpawnPoint start{{100.0F, 0.0F, 0.0F}, 180.0F, "info_player_start"};
    auto player = controller.spawn_at(start);
    require(player.origin == start.origin && player.yaw_degrees == start.yaw_degrees && !player.grounded,
            "player controller did not initialize from the BSP start point");

    controller.update(map, player, {1.0F, 0.0F, false}, 0.1F);
    require(std::abs(player.origin[0] - 80.0F) < 0.2F && player.grounded,
            "player controller did not stop at the brush wall while staying grounded");
    require(std::abs(player.velocity[0]) < 0.01F,
            "player controller retained velocity into a solid wall");

    auto falling = controller.spawn_at({{500.0F, 0.0F, 100.0F}, 0.0F, "info_player_start"});
    for (int i = 0; i < 40; ++i) controller.update(map, falling, {}, 0.05F);
    require(falling.grounded && std::abs(falling.origin[2]) < 0.2F,
            "gravity did not settle the player on the BSP floor");
    controller.update(map, falling, {0.0F, 0.0F, true}, 0.05F);
    require(falling.origin[2] > 0.0F && !falling.grounded,
            "jump input did not lift a grounded player");

    bool rejected_bad_time = false;
    try {
        controller.update(map, falling, {}, -0.01F);
    } catch (const std::invalid_argument&) {
        rejected_bad_time = true;
    }
    require(rejected_bad_time, "player controller accepted a negative frame duration");
    return 0;
}
