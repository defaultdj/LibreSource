#include "libresource/player/controller.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
constexpr std::size_t header_size = 1036;
using Vec3 = std::array<float, 3>;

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

struct Box { Vec3 mins; Vec3 maxs; std::uint32_t contents{libresource::bsp::kContentsSolid}; };

libresource::bsp::Map make_plane_map(
    const std::vector<std::vector<std::pair<Vec3, float>>>& brush_planes,
    const std::vector<std::uint32_t>& contents = {}) {
    std::vector<std::uint8_t> bytes;
    put32(bytes, 0x50534256U);
    put32(bytes, 20U);
    for (std::size_t i = 0; i < 64; ++i) {
        put32(bytes, 0); put32(bytes, 0); put32(bytes, 0); put32(bytes, 0);
    }
    put32(bytes, 0);
    require(bytes.size() == header_size, "synthetic BSP header has the wrong size");

    std::vector<std::uint8_t> planes;
    std::vector<std::uint8_t> brushes;
    std::vector<std::uint8_t> sides;
    for (std::size_t i = 0; i < brush_planes.size(); ++i) {
        if (brush_planes[i].size() < 4) throw std::runtime_error("synthetic brush requires at least four planes");
        put32(brushes, static_cast<std::uint32_t>(planes.size() / 20));
        put32(brushes, static_cast<std::uint32_t>(brush_planes[i].size()));
        put32(brushes, contents.empty() ? libresource::bsp::kContentsSolid : contents.at(i));
        for (std::size_t side = 0; side < brush_planes[i].size(); ++side) {
            const auto& [normal, distance] = brush_planes[i][side];
            for (const float component : normal) add_float(planes, component);
            add_float(planes, distance);
            put32(planes, 0);
            put16(sides, static_cast<std::uint16_t>(planes.size() / 20 - 1));
            put16(sides, 0xFFFFU); put16(sides, 0xFFFFU);
            sides.push_back(0); sides.push_back(0);
        }
    }
    append_lump(bytes, 1, planes);
    append_lump(bytes, 18, brushes);
    append_lump(bytes, 19, sides);
    return libresource::bsp::Map::from_bytes(std::move(bytes), "synthetic-player-collision.bsp");
}

libresource::bsp::Map make_map(const std::vector<Box>& boxes) {
    const std::array<Vec3, 6> normals{{{1, 0, 0}, {-1, 0, 0}, {0, 1, 0},
                                       {0, -1, 0}, {0, 0, 1}, {0, 0, -1}}};
    std::vector<std::vector<std::pair<Vec3, float>>> brush_planes;
    std::vector<std::uint32_t> contents;
    for (const auto& box : boxes) {
        std::vector<std::pair<Vec3, float>> planes;
        for (const auto& normal : normals) {
            float distance = 0.0F;
            if (normal[0] > 0.5F) distance = box.maxs[0];
            else if (normal[0] < -0.5F) distance = -box.mins[0];
            else if (normal[1] > 0.5F) distance = box.maxs[1];
            else if (normal[1] < -0.5F) distance = -box.mins[1];
            else if (normal[2] > 0.5F) distance = box.maxs[2];
            else distance = -box.mins[2];
            planes.emplace_back(normal, distance);
        }
        brush_planes.push_back(std::move(planes));
        contents.push_back(box.contents);
    }
    return make_plane_map(brush_planes, contents);
}

libresource::bsp::Map make_slope_map(float rise_per_run) {
    const float normalization = std::sqrt(1.0F + rise_per_run * rise_per_run);
    const std::vector<std::pair<Vec3, float>> planes{
        {{1, 0, 0}, 100}, {{-1, 0, 0}, 100}, {{0, 1, 0}, 100},
        {{0, -1, 0}, 100}, {{0, 0, -1}, 100},
        {{-rise_per_run / normalization, 0, 1.0F / normalization}, 0.0F}
    };
    return make_plane_map({planes});
}

std::vector<Box> flat_world() {
    return {{{-1000, -1000, -64}, {1000, 1000, 0}}};
}

void simulate(libresource::player::Controller& controller, const libresource::bsp::Map& map,
              libresource::player::State& state, const libresource::player::Input& input, int ticks) {
    const float dt = 1.0F / controller.config().fixed_hz;
    for (int i = 0; i < ticks; ++i) controller.update(map, state, input, dt);
}

void test_ground_acceleration_friction_and_diagonal_limit() {
    using namespace libresource::player;
    const auto map = make_map(flat_world());
    Controller controller;
    auto state = controller.spawn_at({{0, 0, 0}, 0, "info_player_start"});
    simulate(controller, map, state, {1, 0, false}, 1);
    require(state.grounded, "standing player was not grounded on a flat BSP floor");
    require(state.velocity[0] > 0 && state.velocity[0] < controller.config().walk_speed,
            "ground acceleration was not gradual and responsive");
    simulate(controller, map, state, {1, 0, false}, 60);
    require(std::abs(state.velocity[0] - 250.0F) < 0.1F, "ground acceleration did not reach walk speed");

    state = controller.spawn_at({{0, 100, 0}, 0, "info_player_start"});
    simulate(controller, map, state, {1, 1, false}, 90);
    const float diagonal_speed = std::hypot(state.velocity[0], state.velocity[1]);
    require(diagonal_speed <= controller.config().maximum_speed + 0.1F,
            "diagonal input exceeded maximum movement speed");

    state = controller.spawn_at({{0, 500, 0}, 90.0F, "info_player_start"});
    simulate(controller, map, state, {1, 0, false}, 24);
    require(state.origin[1] > 5.0F && std::abs(state.origin[0]) < 0.5F,
            "forward movement did not follow the Source yaw convention");

    simulate(controller, map, state, {}, 60);
    require(std::hypot(state.velocity[0], state.velocity[1]) < 0.1F,
            "ground friction did not stop the player after input release");
}

void test_wall_collision_and_slide() {
    using namespace libresource::player;
    auto boxes = flat_world();
    boxes.push_back({{40, -100, 0}, {44, 0, 120}});
    const auto map = make_map(boxes);
    Controller controller;
    auto state = controller.spawn_at({{0, -30, 0}, 0, "info_player_start"});
    simulate(controller, map, state, {1, 0.5F, false}, 40);
    require(state.origin[0] < 25.0F, "player passed through a solid wall");
    require(state.origin[1] > -10.0F, "player did not slide tangentially along a wall");
    require(state.last_collision.hit, "blocking wall collision was not retained for diagnostics");
    require(state.last_collision.brush_index == 1, "trace diagnostic reported the wrong BSP brush index");
    require(state.last_collision.contents == libresource::bsp::kContentsSolid,
            "trace diagnostic lost BSP brush contents");
    require(std::abs(state.origin[2]) < 0.1F && std::abs(state.velocity[2]) < 0.1F,
            "wall collision accumulated spurious vertical height or velocity");
    require(std::hypot(state.velocity[0], state.velocity[1]) <= controller.config().maximum_speed + 0.1F,
            "wall slide generated excess horizontal speed");
}

void test_jump_airborne_and_landing() {
    using namespace libresource::player;
    const auto map = make_map(flat_world());
    Controller controller;
    auto state = controller.spawn_at({{0, 0, 0}, 0, "info_player_start"});
    simulate(controller, map, state, {}, 1);
    require(state.grounded, "player failed to acquire ground support before jump");
    controller.update(map, state, {0, 0, true}, 1.0F / controller.config().fixed_hz);
    require(!state.grounded && state.velocity[2] > 200.0F, "jump did not lift player from ground");
    const float jump_velocity = state.velocity[2];
    controller.update(map, state, {1, 0, true}, 1.0F / controller.config().fixed_hz);
    require(state.velocity[2] < jump_velocity, "held jump input caused a second airborne jump");
    require(state.velocity[0] > 0.0F, "air acceleration did not respond to horizontal input");
    for (int i = 0; i < 120; ++i) controller.update(map, state, {}, 1.0F / controller.config().fixed_hz);
    require(state.grounded && std::abs(state.origin[2]) < 0.01F,
            "player did not land stably on the flat floor");
}

void test_steps_high_steps_and_low_ceiling() {
    using namespace libresource::player;
    Controller controller;
    auto boxes = flat_world();
    boxes.push_back({{20, -100, 0}, {40, 100, 16}});
    auto map = make_map(boxes);
    auto state = controller.spawn_at({{0, 0, 0}, 0, "info_player_start"});
    simulate(controller, map, state, {}, 2);
    float highest_step_origin = state.origin[2];
    for (int i = 0; i < 40; ++i) {
        controller.update(map, state, {1, 0, false}, 1.0F / controller.config().fixed_hz);
        highest_step_origin = std::max(highest_step_origin, state.origin[2]);
    }
    require(state.origin[0] > 60.0F && highest_step_origin >= 15.0F && state.grounded,
            "player could not climb and leave an ordinary step within step_height");

    boxes = flat_world();
    boxes.push_back({{20, -100, 0}, {40, 100, 22}});
    map = make_map(boxes);
    state = controller.spawn_at({{0, 0, 0}, 0, "info_player_start"});
    simulate(controller, map, state, {}, 2);
    simulate(controller, map, state, {1, 0, false}, 40);
    require(state.origin[0] < 25.0F && state.origin[2] < 1.0F,
            "player climbed a step higher than the configured step height");

    boxes = flat_world();
    boxes.push_back({{20, -100, 0}, {40, 100, 16}});
    boxes.push_back({{-20, -100, 80}, {100, 100, 120}});
    map = make_map(boxes);
    state = controller.spawn_at({{0, 0, 0}, 0, "info_player_start"});
    simulate(controller, map, state, {}, 2);
    simulate(controller, map, state, {1, 0, false}, 20);
    require(state.origin[0] < 5.0F && state.last_step == StepResult::blocked_by_ceiling,
            "step movement passed through a low ceiling");
}

void test_multiple_steps_step_down_and_edge_fall() {
    using namespace libresource::player;
    Controller controller;
    auto boxes = flat_world();
    boxes.push_back({{20, -100, 0}, {40, 100, 8}});
    boxes.push_back({{40, -100, 0}, {60, 100, 16}});
    auto map = make_map(boxes);
    auto state = controller.spawn_at({{0, 0, 0}, 0, "info_player_start"});
    simulate(controller, map, state, {}, 2);
    float highest_step_origin = state.origin[2];
    for (int i = 0; i < 60; ++i) {
        controller.update(map, state, {1, 0, false}, 1.0F / controller.config().fixed_hz);
        highest_step_origin = std::max(highest_step_origin, state.origin[2]);
    }
    require(state.origin[0] > 65.0F && highest_step_origin >= 15.0F && state.grounded,
            "player could not traverse consecutive steps");

    boxes = {{{-100, -100, -64}, {30, 100, 0}}, {{-100, -100, -80}, {100, 100, -16}}};
    map = make_map(boxes);
    state = controller.spawn_at({{0, 0, 0}, 0, "info_player_start"});
    simulate(controller, map, state, {}, 2);
    simulate(controller, map, state, {1, 0, false}, 35);
    require(state.grounded && state.origin[2] <= -15.0F && state.origin[2] >= -17.0F,
            "player did not snap down onto a small lower step");

    map = make_map({{{-100, -100, -64}, {100, 100, 0}}});
    state = controller.spawn_at({{85, 0, 0}, 0, "info_player_start"});
    simulate(controller, map, state, {}, 2);
    simulate(controller, map, state, {1, 0, false}, 80);
    require(!state.grounded && state.origin[2] < -10.0F,
            "player was incorrectly snapped across a high ledge");
}

void test_fixed_step_is_independent_of_render_rate() {
    using namespace libresource::player;
    const auto map = make_map(flat_world());
    Controller controller;
    std::array<State, 5> states{};
    constexpr std::array<int, 5> rates{30, 60, 75, 144, 240};
    for (std::size_t i = 0; i < rates.size(); ++i) {
        states[i] = controller.spawn_at({{0, static_cast<float>(i) * 200.0F, 0}, 0, "info_player_start"});
        FixedStepAccumulator accumulator(controller.config());
        int ticks = 0;
        for (int frame = 0; frame < rates[i] * 2; ++frame) {
            (void)accumulator.advance(1.0 / rates[i], [&](float dt) {
                controller.update(map, states[i], {1, 0, false}, dt);
                ++ticks;
            });
        }
        require(ticks == 240, "fixed-step count changed with render frame rate");
        require(accumulator.dropped_seconds() < 1.0e-6, "normal render cadence dropped simulation time");
    }
    for (std::size_t i = 1; i < states.size(); ++i)
        require(std::abs(states[i].origin[0] - states[0].origin[0]) < 0.02F,
                "movement changed with render framerate or vsync cadence");

    auto jump_state = controller.spawn_at({{0, 900, 0}, 0, "info_player_start"});
    simulate(controller, map, jump_state, {}, 1);
    FixedStepAccumulator high_rate_clock(controller.config());
    bool jump_queued = true;
    for (int frame = 0; frame < 4 && jump_queued; ++frame) {
        (void)high_rate_clock.advance(1.0 / 240.0, [&](float dt) {
            controller.update(map, jump_state, {0, 0, jump_queued}, dt);
            jump_queued = false;
        });
    }
    require(!jump_queued && jump_state.velocity[2] > 200.0F,
            "one-shot jump input was lost at render rates above the simulation rate");

    FixedStepAccumulator capped(controller.config());
    std::uint32_t catchups = 0;
    (void)capped.advance(5.0, [&](float) { ++catchups; });
    require(catchups <= controller.config().max_catchup_ticks && capped.dropped_seconds() > 4.0,
            "fixed-step accumulator failed to bound catch-up work after a long stall");
}

void test_walkable_and_steep_slopes() {
    using namespace libresource::player;
    Controller controller;
    auto map = make_slope_map(0.5F);
    auto state = controller.spawn_at({{-50, 0, -17}, 0, "info_player_start"});
    simulate(controller, map, state, {}, 1);
    require(state.grounded && state.ground_normal[2] >= controller.config().walkable_normal_z,
            "walkable ramp surface was not recognized as ground");
    const float initial_height = state.origin[2];
    simulate(controller, map, state, {1, 0, false}, 24);
    require(state.grounded && state.origin[2] > initial_height + 10.0F,
            "player did not move stably uphill on a walkable slope");

    map = make_slope_map(2.0F);
    state = controller.spawn_at({{-40, 0, -48}, 0, "info_player_start"});
    simulate(controller, map, state, {}, 1);
    require(!state.grounded && state.surface == SurfaceState::steep_slope,
            "steep slope was incorrectly classified as walkable ground");
}

void test_collision_contents_filter_and_validation() {
    using namespace libresource::player;
    const auto map = make_map({{{-100, -100, -64}, {100, 100, 0}},
                               {{10, -100, 0}, {20, 100, 100}, 0x00020000U}});
    const auto clip_only = map.trace_hull({0, 0, 0}, {50, 0, 0}, {-16, -16, 0}, {16, 16, 72});
    require(!clip_only.hit, "NPC-only collision contents incorrectly blocked a player trace");
    Controller controller;
    auto falling = controller.spawn_at({{500, 0, 100}, 0, "info_player_start"});
    simulate(controller, make_map(flat_world()), falling, {}, 120);
    require(falling.grounded && std::abs(falling.origin[2]) < 0.02F,
            "gravity did not settle the player on the BSP floor");

    bool rejected_bad_time = false;
    try { controller.update(map, falling, {}, -0.01F); }
    catch (const std::invalid_argument&) { rejected_bad_time = true; }
    require(rejected_bad_time, "player controller accepted negative simulation time");
}
}

int main() {
    test_ground_acceleration_friction_and_diagonal_limit();
    test_wall_collision_and_slide();
    test_jump_airborne_and_landing();
    test_steps_high_steps_and_low_ceiling();
    test_multiple_steps_step_down_and_edge_fall();
    test_fixed_step_is_independent_of_render_rate();
    test_walkable_and_steep_slopes();
    test_collision_contents_filter_and_validation();
    return 0;
}
