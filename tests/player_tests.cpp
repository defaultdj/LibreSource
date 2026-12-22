#include "libresource/player/controller.hpp"
#include "libresource/render/camera.hpp"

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

libresource::bsp::Map make_slope_map(float rise_per_run, float half_extent = 100.0F) {
    const float normalization = std::sqrt(1.0F + rise_per_run * rise_per_run);
    const std::vector<std::pair<Vec3, float>> planes{
        {{1, 0, 0}, half_extent}, {{-1, 0, 0}, half_extent},
        {{0, 1, 0}, half_extent}, {{0, -1, 0}, half_extent},
        {{0, 0, -1}, 32768},
        {{-rise_per_run / normalization, 0, 1.0F / normalization}, 0.0F}
    };
    return make_plane_map({planes});
}

libresource::bsp::Map make_flat_ramp_transition(float rise_per_run) {
    using Plane = std::pair<Vec3, float>;
    const std::vector<Plane> flat{
        {{1, 0, 0}, 0}, {{-1, 0, 0}, 100}, {{0, 1, 0}, 100},
        {{0, -1, 0}, 100}, {{0, 0, 1}, 0}, {{0, 0, -1}, 64}};
    const float normalization = std::sqrt(1.0F + rise_per_run * rise_per_run);
    const std::vector<Plane> ramp{
        {{1, 0, 0}, 100}, {{-1, 0, 0}, 0}, {{0, 1, 0}, 100},
        {{0, -1, 0}, 100}, {{0, 0, -1}, 64},
        {{-rise_per_run / normalization, 0, 1.0F / normalization}, 0}};
    return make_plane_map({flat, ramp});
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
    require(state.velocity[1] < 0, "right strafe at yaw zero must move toward negative Y");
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
    simulate(controller, map, state, {1, -0.5F, false}, 40);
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

    boxes = {{{-100, -100, -64}, {20, 100, 16}},
             {{20, -100, -64}, {40, 100, 8}},
             {{40, -100, -64}, {1000, 100, 0}}};
    map = make_map(boxes);
    state = controller.spawn_at({{0, 0, 16}, 0, "info_player_start"});
    simulate(controller, map, state, {}, 2);
    for (int i = 0; i < 100; ++i)
        controller.update(map, state, {1, 0, false}, 1.0F / controller.config().fixed_hz);
    require(state.origin[0] > 60.0F && state.grounded && std::abs(state.origin[2]) < 0.1F,
            "player could not descend multiple consecutive stairs");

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


void test_ramp_grounding_reversal_transitions_and_jumps() {
    using namespace libresource::player;
    Controller controller;
    constexpr float rise_20 = 0.375F; // normal (-0.351123, 0, 0.936329)
    constexpr float rise_26 = 0.5F;   // normal (-0.447214, 0, 0.894427)
    const auto ramp20 = make_slope_map(rise_20, 1000.0F);
    const auto ramp26 = make_slope_map(rise_26, 1000.0F);

    auto state = controller.spawn_at({{-50, 0, rise_20 * -34.0F}, 0, "info_player_start"});
    for (int i = 0; i < 36; ++i) {
        controller.update(ramp20, state, {1, 0, false}, 1.0F / controller.config().fixed_hz);
        require(state.grounded, "20.56-degree ramp lost support while moving uphill");
        require(state.velocity[2] > 0.0F,
                "uphill fixture did not exercise positive world-Z tangent velocity");
        require(std::isfinite(state.origin[2]) && std::isfinite(state.velocity[2]),
                "uphill ramp movement produced a non-finite state");
        require(state.last_step != StepResult::stepped,
                "continuous walkable ramp was incorrectly handled as a staircase");
    }
    for (int i = 0; i < 36; ++i) {
        controller.update(ramp20, state, {-1, 0, false}, 1.0F / controller.config().fixed_hz);
        require(state.grounded, "20.56-degree ramp lost support during direction reversal");
    }

    state = controller.spawn_at({{50, 0, rise_20 * 66.0F}, 0, "info_player_start"});
    for (int i = 0; i < 40; ++i) {
        controller.update(ramp20, state, {-1, 0, false}, 1.0F / controller.config().fixed_hz);
        require(state.grounded, "20.56-degree ramp lost support while moving downhill");
    }
    state = controller.spawn_at({{0, -50, rise_20 * 16.0F}, 0, "info_player_start"});
    for (int i = 0; i < 40; ++i) {
        controller.update(ramp20, state, {0, 1, false}, 1.0F / controller.config().fixed_hz);
        require(state.grounded, "sideways movement across a ramp lost ground contact");
    }

    state = controller.spawn_at({{-50, 0, rise_26 * -34.0F}, 0, "info_player_start"});
    for (int i = 0; i < 80; ++i) {
        const float forward = (i / 4) % 2 == 0 ? 1.0F : -1.0F;
        controller.update(ramp26, state, {forward, 0, false}, 1.0F / controller.config().fixed_hz);
        require(state.grounded, "26.57-degree ramp lost support during rapid direction changes");
        require(state.last_step != StepResult::stepped,
                "continuous 26.57-degree ramp was repeatedly step-up traversed");
        require(std::hypot(state.velocity[0], state.velocity[1]) <=
                    controller.config().maximum_speed + 0.1F,
                "slope projection generated excess horizontal speed");
    }

    const auto transition = make_flat_ramp_transition(rise_20);
    state = controller.spawn_at({{-20, 0, 0}, 0, "info_player_start"});
    simulate(controller, transition, state, {}, 1);
    for (int i = 0; i < 40; ++i) {
        controller.update(transition, state, {1, 0, false}, 1.0F / controller.config().fixed_hz);
        require(state.grounded, "flat-to-ramp transition lost continuous support");
    }
    require(state.origin[2] > 1.0F, "flat-to-ramp transition did not climb the ramp");
    state = controller.spawn_at({{20, 0, 36.0F * rise_20}, 0, "info_player_start"});
    simulate(controller, transition, state, {}, 1);
    for (int i = 0; i < 70; ++i) {
        controller.update(transition, state, {-1, 0, false}, 1.0F / controller.config().fixed_hz);
        require(state.grounded, "ramp-to-flat transition lost continuous support");
    }
    require(std::abs(state.origin[2]) < 1.0F,
            "ramp-to-flat transition did not settle at the flat floor height");

    state = controller.spawn_at({{-20, 0, rise_20 * -4.0F}, 0, "info_player_start"});
    simulate(controller, ramp20, state, {}, 1);
    require(state.grounded, "player did not ground before jumping from a ramp");
    controller.update(ramp20, state, {1, 0, true}, 1.0F / controller.config().fixed_hz);
    require(!state.grounded && state.velocity[2] > 200.0F,
            "jump from a walkable ramp was suppressed by ground categorization");
    for (int i = 0; i < 120; ++i)
        controller.update(ramp20, state, {}, 1.0F / controller.config().fixed_hz);
    require(state.grounded && state.ground_normal[2] >= controller.config().walkable_normal_z,
            "player did not land and remain grounded on a walkable ramp");

    state = controller.spawn_at({{0, 0, 100}, 0, "info_player_start"});
    for (int i = 0; i < 240 && !state.grounded; ++i)
        controller.update(ramp26, state, {}, 1.0F / controller.config().fixed_hz);
    require(state.grounded && std::abs(state.origin[2] - 8.0F) < 2.0F,
            "falling player did not land on the 26.57-degree ramp near the origin");

    const float normalized = std::sqrt(1.0F + rise_20 * rise_20);
    const Vec3 slope_normal{-rise_20 / normalized, 0.0F, 1.0F / normalized};
    const Vec3 tangent{1.0F / normalized, 0.0F, rise_20 / normalized};
    require(std::abs(slope_normal[0] - -0.351123F) < 1.0e-4F &&
            std::abs(slope_normal[2] - 0.936329F) < 1.0e-4F &&
            std::abs(tangent[0] * slope_normal[0] + tangent[2] * slope_normal[2]) < 1.0e-5F,
            "synthetic ramp does not match the measured walkable plane");
}

void test_slope_grounding_is_render_rate_independent() {
    using namespace libresource::player;
    constexpr std::array<int, 6> rates{30, 60, 75, 144, 150, 240};
    Controller controller;
    const auto map = make_slope_map(0.375F, 1000.0F);
    std::array<State, rates.size()> states{};
    for (std::size_t i = 0; i < rates.size(); ++i) {
        states[i] = controller.spawn_at({{-100, static_cast<float>(i) * 100.0F, -31.5F}, 0,
                                          "info_player_start"});
        FixedStepAccumulator accumulator(controller.config());
        std::uint32_t ticks = 0;
        for (int frame = 0; frame < rates[i] * 2; ++frame)
            (void)accumulator.advance(1.0 / rates[i], [&](float dt) {
                controller.update(map, states[i], {1, 0, false}, dt);
                ++ticks;
                require(states[i].grounded, "ramp support changed with render/simulation batching");
            });
        require(ticks == 240, "slope test did not run an identical two seconds of simulation");
        require(accumulator.dropped_seconds() < 1.0e-6,
                "normal render cadence dropped time in the slope test");
    }
    for (std::size_t i = 1; i < states.size(); ++i) {
        require(std::abs(states[i].origin[0] - states[0].origin[0]) < 0.02F,
                "slope displacement changed with render FPS");
        require(std::abs(states[i].origin[2] - states[0].origin[2]) < 0.02F,
                "slope elevation changed with render FPS");
    }
}

void test_corner_contacts_escape_and_jump() {
    using namespace libresource::player;
    auto boxes = flat_world();
    boxes.push_back({{40, -100, 0}, {50, 100, 120}});
    boxes.push_back({{-100, 40, 0}, {100, 50, 120}});
    const auto map = make_map(boxes);
    Controller controller;
    auto state = controller.spawn_at({{0, 0, 0}, 0, "info_player_start"});
    simulate(controller, map, state, {1, -1, false}, 45);
    require(state.origin[0] < 25 && state.origin[1] < 25,
            "player passed through the two perpendicular corner walls");
    const auto corner = state.origin;
    for (int i = 0; i < 20; ++i) {
        controller.update(map, state, {-1, 1, false}, 1.0F / controller.config().fixed_hz);
        require(std::all_of(state.origin.begin(), state.origin.end(),
                            [](float v) { return std::isfinite(v); }),
                "corner escape produced a non-finite position");
    }
    require(state.origin[0] < corner[0] - 1.0F && state.origin[1] < corner[1] - 1.0F,
            "player could not move away from a zero-fraction corner contact");

    auto wall_map = make_map({flat_world().front(), {{40, -100, 0}, {50, 100, 120}}});
    state = controller.spawn_at({{18, -30, 0}, 0, "info_player_start"});
    controller.update(wall_map, state, {}, 1.0F / controller.config().fixed_hz);
    controller.update(wall_map, state, {1, 0, true}, 1.0F / controller.config().fixed_hz);
    for (int i = 0; i < 25; ++i)
        controller.update(wall_map, state, {1, 0, false}, 1.0F / controller.config().fixed_hz);
    require(state.velocity[2] > 100.0F && state.origin[0] < 25.0F,
            "wall contact removed a legitimate jump or allowed wall penetration");
    const float wall_x = state.origin[0];
    for (int i = 0; i < 12; ++i)
        controller.update(wall_map, state, {-1, 0, false}, 1.0F / controller.config().fixed_hz);
    require(state.origin[0] < wall_x - 1.0F, "player could not move away from a wall while airborne");

    state = controller.spawn_at({{18, 18, 0}, 0, "info_player_start"});
    controller.update(map, state, {}, 1.0F / controller.config().fixed_hz);
    controller.update(map, state, {1, -1, true}, 1.0F / controller.config().fixed_hz);
    for (int i = 0; i < 25; ++i)
        controller.update(map, state, {1, -1, false}, 1.0F / controller.config().fixed_hz);
    require(state.velocity[2] > 100.0F && state.origin[0] < 25 && state.origin[1] < 25,
            "jumping into a wall corner either passed through or lost legitimate upward motion");
    const auto airborne_corner = state.origin;
    for (int i = 0; i < 12; ++i)
        controller.update(map, state, {-1, 1, false}, 1.0F / controller.config().fixed_hz);
    require(state.origin[0] < airborne_corner[0] && state.origin[1] < airborne_corner[1],
            "player could not escape the corner after jumping into it");
}

void test_playerclip_water_and_finite_motion() {
    using namespace libresource::player;
    constexpr std::uint32_t contents_water = 0x00000020U;
    auto boxes = flat_world();
    boxes.push_back({{40, -100, 0}, {44, 100, 120}, libresource::bsp::kContentsPlayerClip});
    auto map = make_map(boxes);
    Controller controller;
    auto state = controller.spawn_at({{0, 0, 0}, 0, "info_player_start"});
    simulate(controller, map, state, {1, 0, false}, 40);
    require(state.origin[0] < 25 && state.blocking_collision.hit &&
                state.blocking_collision.contents == libresource::bsp::kContentsPlayerClip &&
                state.ground_collision.hit,
            "PLAYERCLIP wall or separate ground-contact diagnostics were not reported");
    simulate(controller, map, state, {-1, 0, false}, 12);
    require(!state.blocking_collision.hit,
            "blocking-contact diagnostics remained stale after moving away from a wall");

    boxes = flat_world();
    boxes.push_back({{40, -100, 0}, {44, 100, 120}, contents_water});
    map = make_map(boxes);
    state = controller.spawn_at({{0, 0, 0}, 0, "info_player_start"});
    simulate(controller, map, state, {1, 0, false}, 40);
    require(state.origin[0] > 40, "WATER-only brush blocked the walking controller");

    const auto flat = make_map(flat_world());
    state = controller.spawn_at({{0, 0, 0}, 0, "info_player_start"});
    for (int i = 0; i < 1800; ++i) {
        const float forward = (i % 3 == 0) ? -1.0F : 1.0F;
        const float right = (i % 3 == 1) ? -1.0F : 1.0F;
        controller.update(flat, state, {forward, right, false}, 1.0F / controller.config().fixed_hz);
        require(std::all_of(state.origin.begin(), state.origin.end(),
                            [](float v) { return std::isfinite(v); }) &&
                std::all_of(state.velocity.begin(), state.velocity.end(),
                            [](float v) { return std::isfinite(v); }),
                "rapid direction changes generated NaN or infinite movement state");
        require(std::hypot(state.velocity[0], state.velocity[1]) <=
                    controller.config().maximum_speed + 0.1F,
                "rapid direction changes caused unbounded horizontal velocity");
    }
}

void test_step_camera_smoother() {
    using namespace libresource::render;
    StepSmoothingConfig config;
    StepCameraSmoother smoother;
    smoother.register_step(16.0F, config);
    require(std::abs(smoother.vertical_offset() + 16.0F) < 0.01F,
            "step-up camera offset did not initially cancel the physical height change");
    smoother.advance(0.11F, config);
    require(smoother.vertical_offset() > -7.0F && smoother.vertical_offset() < -5.0F,
            "time-based step smoothing did not decay exponentially");
    smoother.register_step(16.0F, config);
    require(std::abs(smoother.vertical_offset()) <= config.maximum_vertical_offset,
            "consecutive step-up camera offsets accumulated without a bound");
    smoother.reset();
    smoother.register_step(-16.0F, config);
    require(smoother.vertical_offset() > 0.0F,
            "step-down did not create an upward visual compensation");
    smoother.reset();
    require(smoother.vertical_offset() == 0.0F, "step camera smoothing reset failed");
    config.enabled = false;
    smoother.register_step(16.0F, config);
    require(smoother.vertical_offset() == 0.0F, "disabled step smoothing retained a stale offset");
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
    test_ramp_grounding_reversal_transitions_and_jumps();
    test_slope_grounding_is_render_rate_independent();
    test_corner_contacts_escape_and_jump();
    test_playerclip_water_and_finite_motion();
    test_step_camera_smoother();
    return 0;
}
