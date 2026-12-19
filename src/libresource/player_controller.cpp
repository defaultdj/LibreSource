#include "libresource/player/controller.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <stdexcept>

namespace libresource::player {
namespace {
bool finite_vector(const std::array<float, 3>& value) {
    return std::all_of(value.begin(), value.end(), [](float component) { return std::isfinite(component); });
}
}

Controller::Controller(Config config) : config_(config) {
    if (!finite_vector(config_.hull_mins) || !finite_vector(config_.hull_maxs) ||
        !std::isfinite(config_.walk_speed) || config_.walk_speed <= 0.0F ||
        !std::isfinite(config_.gravity) || config_.gravity < 0.0F ||
        !std::isfinite(config_.jump_speed) || config_.jump_speed <= 0.0F ||
        !std::isfinite(config_.max_substep) || config_.max_substep <= 0.0F)
        throw std::invalid_argument("player controller configuration must contain finite positive movement values");
    for (std::size_t axis = 0; axis < 3; ++axis)
        if (config_.hull_mins[axis] > config_.hull_maxs[axis])
            throw std::invalid_argument("player hull mins must not exceed maxs");
}

State Controller::spawn_at(const bsp::PlayerSpawnPoint& point) const {
    if (!finite_vector(point.origin) || !std::isfinite(point.yaw_degrees))
        throw std::invalid_argument("player spawn point must contain finite coordinates");
    State state;
    state.origin = point.origin;
    state.yaw_degrees = point.yaw_degrees;
    return state;
}

void Controller::update(const bsp::Map& map, State& state, const Input& input, float delta_seconds) const {
    if (!finite_vector(state.origin) || !finite_vector(state.velocity) || !std::isfinite(state.yaw_degrees) ||
        !std::isfinite(input.forward) || !std::isfinite(input.right) ||
        !std::isfinite(delta_seconds) || delta_seconds < 0.0F)
        throw std::invalid_argument("player update requires finite state, input, and non-negative time");
    if (delta_seconds == 0.0F) return;
    delta_seconds = std::min(delta_seconds, 0.1F);

    constexpr float radians_per_degree = std::numbers::pi_v<float> / 180.0F;
    const float yaw = state.yaw_degrees * radians_per_degree;
    const std::array<float, 3> forward{std::cos(yaw), std::sin(yaw), 0.0F};
    const std::array<float, 3> right{-std::sin(yaw), std::cos(yaw), 0.0F};
    const float forward_input = std::clamp(input.forward, -1.0F, 1.0F);
    const float right_input = std::clamp(input.right, -1.0F, 1.0F);
    float wish_x = forward[0] * forward_input + right[0] * right_input;
    float wish_y = forward[1] * forward_input + right[1] * right_input;
    const float wish_length = std::hypot(wish_x, wish_y);
    if (wish_length > 1.0F) {
        wish_x /= wish_length;
        wish_y /= wish_length;
    }
    state.velocity[0] = wish_x * config_.walk_speed;
    state.velocity[1] = wish_y * config_.walk_speed;

    const bool jump_now = input.jump && state.grounded;
    if (jump_now) {
        state.velocity[2] = config_.jump_speed;
        state.grounded = false;
    }
    const auto substep_count = static_cast<unsigned>(std::clamp(
        std::ceil(delta_seconds / config_.max_substep), 1.0F, 64.0F));
    const float substep = delta_seconds / static_cast<float>(substep_count);

    for (unsigned step = 0; step < substep_count; ++step) {
        if (state.grounded && !jump_now) state.velocity[2] = -1.0F;
        else state.velocity[2] -= config_.gravity * substep;
        bool found_ground = false;
        float time_left = substep;

        for (unsigned bump = 0; bump < 4 && time_left > 1.0e-6F; ++bump) {
            const std::array<float, 3> target{
                state.origin[0] + state.velocity[0] * time_left,
                state.origin[1] + state.velocity[1] * time_left,
                state.origin[2] + state.velocity[2] * time_left
            };
            const auto trace = map.trace_hull(state.origin, target, config_.hull_mins, config_.hull_maxs);
            if (trace.start_solid) {
                state.velocity = {};
                found_ground = false;
                break;
            }
            if (!trace.hit) {
                state.origin = target;
                break;
            }

            state.origin = trace.end_position;
            time_left *= 1.0F - trace.fraction;
            const auto& normal = trace.plane_normal;
            if (normal[2] > 0.7F && state.velocity[2] <= 0.0F) {
                found_ground = true;
                state.velocity[2] = 0.0F;
            }
            const float into_plane = state.velocity[0] * normal[0] +
                                     state.velocity[1] * normal[1] +
                                     state.velocity[2] * normal[2];
            if (into_plane < 0.0F) {
                for (std::size_t axis = 0; axis < 3; ++axis)
                    state.velocity[axis] -= normal[axis] * into_plane;
            }
        }
        state.grounded = found_ground;
    }
}

} // namespace libresource::player
