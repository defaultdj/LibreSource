#pragma once

#include "libresource/bsp/map.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>

namespace libresource::player {

enum class SurfaceState { airborne, grounded, steep_slope, blocked, started_solid };
enum class StepResult { not_attempted, no_block, stepped, blocked_by_ceiling, blocked_horizontally,
                        no_walkable_landing, no_progress, height_limit };

struct CollisionDebug {
    bool hit{};
    bool start_solid{};
    float fraction{1.0F};
    std::array<float, 3> normal{};
    std::uint32_t brush_index{UINT32_MAX};
    std::uint32_t contents{};
};

struct State {
    std::array<float, 3> origin{}; // Player feet in Source world coordinates.
    std::array<float, 3> velocity{};
    float yaw_degrees{};
    bool grounded{};
    SurfaceState surface{SurfaceState::airborne};
    std::array<float, 3> ground_normal{0.0F, 0.0F, 1.0F};
    CollisionDebug last_collision{}; // Most recent trace contact, whether ground or obstruction.
    CollisionDebug ground_collision{};
    CollisionDebug blocking_collision{};
    std::array<float, 3> wish_direction{};
    std::array<float, 3> wish_velocity{};
    std::uint32_t slide_plane_count{};
    std::uint32_t slide_iterations{};
    StepResult last_step{StepResult::not_attempted};
};

struct Input {
    float forward{}; // -1..1
    float right{};   // -1..1
    bool jump{};     // one-shot request; queue it until a simulation tick consumes it
};

struct Config {
    std::array<float, 3> hull_mins{-16.0F, -16.0F, 0.0F};
    std::array<float, 3> hull_maxs{16.0F, 16.0F, 72.0F};
    float eye_height{64.0F};
    float walk_speed{250.0F};
    float maximum_speed{250.0F};
    float ground_acceleration{2400.0F};
    float air_acceleration{500.0F};
    float ground_friction{8.0F};
    float stop_speed{80.0F};
    float gravity{800.0F};
    float jump_speed{270.0F};
    float ground_probe_distance{2.0F};
    float step_height{18.0F};
    float step_down_distance{18.0F};
    float walkable_normal_z{0.7F};
    // Small normal velocity tolerance for classifying near-tangent contacts as supported.
    float ground_separation_speed{2.0F};
    float collision_epsilon{0.03125F};
    float fixed_hz{120.0F};
    float max_frame_delta{0.25F};
    std::uint32_t max_catchup_ticks{8};
    std::uint32_t slide_iterations{5};
};

// Bounded fixed-step clock shared by the viewer and deterministic tests.
class FixedStepAccumulator {
public:
    explicit FixedStepAccumulator(const Config& config = {});
    [[nodiscard]] std::uint32_t advance(double elapsed_seconds,
                                        const std::function<void(float)>& simulation_tick);
    void reset() noexcept { accumulator_ = 0.0; }
    [[nodiscard]] float interpolation_alpha() const noexcept;
    [[nodiscard]] double fixed_dt() const noexcept { return fixed_dt_; }
    [[nodiscard]] double dropped_seconds() const noexcept { return dropped_seconds_; }
private:
    double fixed_dt_{};
    double max_frame_delta_{};
    std::uint32_t max_catchup_ticks_{};
    double accumulator_{};
    double dropped_seconds_{};
};

// Deterministic swept-hull Source-style movement against static BSP brushes.
class Controller {
public:
    explicit Controller(Config config = {});
    [[nodiscard]] const Config& config() const noexcept { return config_; }
    [[nodiscard]] State spawn_at(const bsp::PlayerSpawnPoint& point) const;
    void update(const bsp::Map& map, State& state, const Input& input, float delta_seconds) const;
private:
    Config config_;
};

[[nodiscard]] const char* to_string(SurfaceState state) noexcept;
[[nodiscard]] const char* to_string(StepResult result) noexcept;

} // namespace libresource::player
