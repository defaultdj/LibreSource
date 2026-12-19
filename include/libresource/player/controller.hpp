#pragma once

#include "libresource/bsp/map.hpp"

#include <array>

namespace libresource::player {

struct State {
    std::array<float, 3> origin{}; // Player feet in Source world coordinates.
    std::array<float, 3> velocity{};
    float yaw_degrees{};
    bool grounded{};
};

struct Input {
    float forward{}; // -1..1
    float right{};   // -1..1
    bool jump{};
};

struct Config {
    std::array<float, 3> hull_mins{-16.0F, -16.0F, 0.0F};
    std::array<float, 3> hull_maxs{16.0F, 16.0F, 72.0F};
    float walk_speed{250.0F};
    float gravity{800.0F};
    float jump_speed{270.0F};
    float max_substep{0.02F};
};

// Initial Source-style player movement against static BSP solid/player-clip brushes.
// This is a foundation for the playable runtime: it has no stairs, slopes policy,
// dynamic entities, water movement, or displacement collision yet.
class Controller {
public:
    explicit Controller(Config config = {});
    [[nodiscard]] State spawn_at(const bsp::PlayerSpawnPoint& point) const;
    void update(const bsp::Map& map, State& state, const Input& input, float delta_seconds) const;

private:
    Config config_;
};

} // namespace libresource::player
