#include "libresource/player/controller.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <stdexcept>
#include <utility>
#include <vector>

namespace libresource::player {
namespace {
using Vec3 = std::array<float, 3>;

bool finite_vector(const Vec3& value) {
    return std::all_of(value.begin(), value.end(), [](float component) { return std::isfinite(component); });
}

float dot(const Vec3& lhs, const Vec3& rhs) {
    return lhs[0] * rhs[0] + lhs[1] * rhs[1] + lhs[2] * rhs[2];
}

Vec3 add_scaled(const Vec3& point, const Vec3& direction, float scale) {
    return {point[0] + direction[0] * scale, point[1] + direction[1] * scale,
            point[2] + direction[2] * scale};
}

Vec3 normalized(Vec3 value) {
    const float length = std::sqrt(dot(value, value));
    if (length > 1.0e-6F) for (auto& component : value) component /= length;
    return value;
}

Vec3 cross(const Vec3& lhs, const Vec3& rhs) {
    return {lhs[1] * rhs[2] - lhs[2] * rhs[1],
            lhs[2] * rhs[0] - lhs[0] * rhs[2],
            lhs[0] * rhs[1] - lhs[1] * rhs[0]};
}

CollisionDebug collision_debug(const bsp::TraceResult& trace) {
    return {trace.hit, trace.start_solid, trace.fraction, trace.plane_normal,
            trace.brush_index, trace.contents};
}

struct Motion {
    Vec3 position{};
    Vec3 velocity{};
    CollisionDebug collision{};
    CollisionDebug ground_collision{};
    CollisionDebug blocking_collision{};
    std::uint32_t plane_count{};
    std::uint32_t iterations{};
    bool blocked{};
    bool started_solid{};
};

Motion slide_move(const bsp::Map& map, const Config& config, Vec3 position, Vec3 velocity,
                  float seconds) {
    Motion result{position, velocity};
    float time_left = seconds;
    std::vector<Vec3> planes;
    planes.reserve(config.slide_iterations);
    for (std::uint32_t iteration = 0; iteration < config.slide_iterations && time_left > 1.0e-6F; ++iteration) {
        result.iterations = iteration + 1;
        const Vec3 target = add_scaled(result.position, result.velocity, time_left);
        const auto trace = map.trace_hull(result.position, target, config.hull_mins, config.hull_maxs,
                                            bsp::kPlayerCollisionMask, config.collision_epsilon);
        if (trace.start_solid) {
            result.collision = collision_debug(trace);
            result.blocked = true;
            result.started_solid = true;
            result.velocity = {};
            break;
        }
        if (!trace.hit) {
            result.position = target;
            break;
        }

        result.collision = collision_debug(trace);
        const Vec3 normal = normalized(trace.plane_normal);
        if (dot(normal, normal) < 0.5F) {
            result.blocked = true;
            result.position = trace.end_position;
            result.velocity = {};
            break;
        }
        const float into_contact = dot(result.velocity, normal);
        if (normal[2] >= config.walkable_normal_z)
            result.ground_collision = collision_debug(trace);
        else if (into_contact < -config.ground_separation_speed)
            result.blocking_collision = collision_debug(trace);

        // A zero-fraction contact is not automatically a blockage. Project away
        // only a tiny inward component, separate by the configured trace epsilon,
        // then trace the remaining tick again. This keeps tangent motion/reversal
        // responsive without shrinking the hull or skipping the next obstacle.
        if (trace.fraction <= 1.0e-6F && into_contact >= -config.ground_separation_speed) {
            if (into_contact < 0.0F)
                for (std::size_t axis = 0; axis < 3; ++axis)
                    result.velocity[axis] -= normal[axis] * into_contact;
            result.position = add_scaled(result.position, normal, config.collision_epsilon);
            continue;
        }

        result.blocked = true;
        result.position = trace.end_position;
        time_left *= std::clamp(1.0F - trace.fraction, 0.0F, 1.0F);
        bool duplicate = false;
        for (const auto& plane : planes)
            if (dot(plane, normal) > 0.999F) duplicate = true;
        if (!duplicate) planes.push_back(normal);
        result.plane_count = static_cast<std::uint32_t>(planes.size());
        if (planes.size() > config.slide_iterations) {
            result.velocity = {};
            break;
        }

        bool found_clip = false;
        Vec3 clipped{};
        for (const auto& plane : planes) {
            const float into = dot(result.velocity, plane);
            Vec3 candidate = result.velocity;
            if (into < 0.0F)
                for (std::size_t axis = 0; axis < 3; ++axis) candidate[axis] -= plane[axis] * into;
            bool valid = true;
            for (const auto& other : planes)
                if (dot(candidate, other) < -config.collision_epsilon) { valid = false; break; }
            if (valid) {
                clipped = candidate;
                found_clip = true;
                break;
            }
        }
        if (!found_clip && planes.size() == 2) {
            const Vec3 crease = normalized(cross(planes[0], planes[1]));
            if (dot(crease, crease) > 0.5F) {
                const float along_crease = dot(result.velocity, crease);
                clipped = {crease[0] * along_crease, crease[1] * along_crease, crease[2] * along_crease};
                found_clip = dot(clipped, result.velocity) > 0.0F;
            }
        }
        if (!found_clip) clipped = {};
        // Numerical errors and over-constrained corners may not add energy.
        const float old_speed = std::sqrt(dot(result.velocity, result.velocity));
        const float new_speed = std::sqrt(dot(clipped, clipped));
        if (new_speed > old_speed && new_speed > 0.0F) {
            const float scale = old_speed / new_speed;
            for (auto& component : clipped) component *= scale;
        }
        result.velocity = clipped;
        if (trace.fraction <= 1.0e-6F && dot(result.velocity, result.velocity) <= 1.0e-8F) break;
    }
    return result;
}

void clip_to_plane(Vec3& velocity, const Vec3& normal) {
    const float into = dot(velocity, normal);
    for (std::size_t axis = 0; axis < 3; ++axis) velocity[axis] -= normal[axis] * into;
}

void apply_friction(Vec3& velocity, const Config& config, float dt) {
    const float speed = std::hypot(velocity[0], velocity[1]);
    if (speed < 1.0e-5F) {
        velocity = {};
        return;
    }
    const float drop = std::max(speed, config.stop_speed) * config.ground_friction * dt;
    const float new_speed = std::max(0.0F, speed - drop);
    const float scale = new_speed / speed;
    for (auto& component : velocity) component *= scale;
}

void accelerate(Vec3& velocity, const Vec3& wish_direction, float wish_speed,
                float acceleration, float dt) {
    if (wish_speed <= 0.0F) return;
    const float current_speed = dot(velocity, wish_direction);
    const float add_speed = wish_speed - current_speed;
    if (add_speed <= 0.0F) return;
    const float amount = std::min(add_speed, acceleration * dt);
    for (std::size_t axis = 0; axis < 3; ++axis) velocity[axis] += wish_direction[axis] * amount;
}

struct GroundProbe {
    bool walkable{};
    bool hit{};
    bool started_solid{};
    Vec3 normal{0.0F, 0.0F, 1.0F};
    Vec3 end_position{};
    CollisionDebug collision{};
};

GroundProbe probe_ground(const bsp::Map& map, const Config& config, const Vec3& origin, float distance) {
    const Vec3 end{origin[0], origin[1], origin[2] - distance};
    const auto trace = map.trace_hull(origin, end, config.hull_mins, config.hull_maxs,
                                      bsp::kPlayerCollisionMask, config.collision_epsilon);
    GroundProbe probe;
    probe.hit = trace.hit;
    probe.started_solid = trace.start_solid;
    probe.normal = normalized(trace.plane_normal);
    probe.end_position = trace.end_position;
    probe.collision = collision_debug(trace);
    probe.walkable = trace.hit && !trace.start_solid && probe.normal[2] >= config.walkable_normal_z;
    return probe;
}

bool try_step(const bsp::Map& map, const Config& config, const Vec3& start,
              const Vec3& horizontal_velocity, float dt, const Motion& ordinary,
              Motion& stepped, StepResult& result) {
    result = StepResult::not_attempted;
    if (!ordinary.blocked || ordinary.started_solid || config.step_height <= 0.0F) {
        result = StepResult::no_block;
        return false;
    }
    const Vec3 raised_target{start[0], start[1], start[2] + config.step_height};
    const auto up = map.trace_hull(start, raised_target, config.hull_mins, config.hull_maxs,
                                   bsp::kPlayerCollisionMask, config.collision_epsilon);
    if (up.hit || up.start_solid) {
        result = StepResult::blocked_by_ceiling;
        return false;
    }

    auto across = slide_move(map, config, raised_target,
        {horizontal_velocity[0], horizontal_velocity[1], 0.0F}, dt);
    if (across.started_solid) {
        result = StepResult::blocked_horizontally;
        return false;
    }
    const float down_distance = config.step_height + config.step_down_distance + config.ground_probe_distance;
    const Vec3 down_target{across.position[0], across.position[1], across.position[2] - down_distance};
    const auto down = map.trace_hull(across.position, down_target, config.hull_mins, config.hull_maxs,
                                      bsp::kPlayerCollisionMask, config.collision_epsilon);
    if (!down.hit || down.start_solid || down.plane_normal[2] < config.walkable_normal_z) {
        result = StepResult::no_walkable_landing;
        return false;
    }
    across.position = down.end_position;
    across.velocity[2] = 0.0F;
    across.ground_collision = collision_debug(down);
    const float height_gained = across.position[2] - start[2];
    if (height_gained > config.step_height + config.collision_epsilon ||
        height_gained < -config.step_down_distance - config.collision_epsilon) {
        result = StepResult::height_limit;
        return false;
    }

    const float velocity_length = std::hypot(horizontal_velocity[0], horizontal_velocity[1]);
    if (velocity_length < 1.0e-4F) {
        result = StepResult::no_progress;
        return false;
    }
    const float dx = across.position[0] - start[0];
    const float dy = across.position[1] - start[1];
    const float step_progress = (dx * horizontal_velocity[0] + dy * horizontal_velocity[1]) / velocity_length;
    const float ordinary_progress = ((ordinary.position[0] - start[0]) * horizontal_velocity[0] +
        (ordinary.position[1] - start[1]) * horizontal_velocity[1]) / velocity_length;
    if (step_progress <= ordinary_progress + config.collision_epsilon) {
        result = StepResult::no_progress;
        return false;
    }
    across.collision = ordinary.collision;
    across.blocking_collision = ordinary.blocking_collision;
    stepped = across;
    result = StepResult::stepped;
    return true;
}

} // namespace

FixedStepAccumulator::FixedStepAccumulator(const Config& config)
    : fixed_dt_(1.0 / static_cast<double>(config.fixed_hz)),
      max_frame_delta_(config.max_frame_delta), max_catchup_ticks_(config.max_catchup_ticks) {
    if (!std::isfinite(config.fixed_hz) || config.fixed_hz <= 0.0F ||
        !std::isfinite(config.max_frame_delta) || config.max_frame_delta <= 0.0F ||
        config.max_catchup_ticks == 0)
        throw std::invalid_argument("fixed-step configuration must have positive finite limits");
}

std::uint32_t FixedStepAccumulator::advance(double elapsed_seconds,
                                             const std::function<void(float)>& simulation_tick) {
    if (!std::isfinite(elapsed_seconds) || elapsed_seconds < 0.0 || !simulation_tick)
        throw std::invalid_argument("fixed-step advance requires finite non-negative time and a callback");
    const double admitted = std::min(elapsed_seconds, max_frame_delta_);
    dropped_seconds_ += elapsed_seconds - admitted;
    accumulator_ += admitted;
    std::uint32_t ticks = 0;
    while (accumulator_ + fixed_dt_ * 1.0e-9 >= fixed_dt_ && ticks < max_catchup_ticks_) {
        simulation_tick(static_cast<float>(fixed_dt_));
        accumulator_ -= fixed_dt_;
        ++ticks;
    }
    if (accumulator_ >= fixed_dt_) {
        const double retained = std::fmod(accumulator_, fixed_dt_);
        dropped_seconds_ += accumulator_ - retained;
        accumulator_ = retained;
    }
    return ticks;
}

float FixedStepAccumulator::interpolation_alpha() const noexcept {
    return static_cast<float>(std::clamp(accumulator_ / fixed_dt_, 0.0, 1.0));
}

Controller::Controller(Config config) : config_(config) {
    const std::array<float, 17> values{
        config_.eye_height, config_.walk_speed, config_.maximum_speed, config_.ground_acceleration,
        config_.air_acceleration, config_.ground_friction, config_.stop_speed, config_.gravity,
        config_.jump_speed, config_.ground_probe_distance, config_.step_height, config_.step_down_distance,
        config_.walkable_normal_z, config_.ground_separation_speed, config_.collision_epsilon,
        config_.fixed_hz, config_.max_frame_delta};
    if (!finite_vector(config_.hull_mins) || !finite_vector(config_.hull_maxs) ||
        !std::all_of(values.begin(), values.end(), [](float value) { return std::isfinite(value); }) ||
        config_.eye_height <= 0.0F || config_.walk_speed <= 0.0F || config_.maximum_speed <= 0.0F ||
        config_.ground_acceleration < 0.0F || config_.air_acceleration < 0.0F || config_.ground_friction < 0.0F ||
        config_.stop_speed < 0.0F || config_.gravity < 0.0F || config_.jump_speed <= 0.0F ||
        config_.ground_probe_distance <= 0.0F || config_.step_height < 0.0F || config_.step_down_distance < 0.0F ||
        config_.walkable_normal_z < 0.0F || config_.walkable_normal_z > 1.0F ||
        config_.ground_separation_speed < 0.0F || config_.collision_epsilon <= 0.0F || config_.collision_epsilon > 0.25F ||
        config_.fixed_hz <= 0.0F || config_.max_frame_delta <= 0.0F ||
        config_.max_catchup_ticks == 0 || config_.slide_iterations == 0 || config_.slide_iterations > 16)
        throw std::invalid_argument("player controller configuration contains invalid movement or timing parameters");
    for (std::size_t axis = 0; axis < 3; ++axis)
        if (config_.hull_mins[axis] > config_.hull_maxs[axis])
            throw std::invalid_argument("player hull mins must not exceed maxs");
    if (config_.hull_mins[2] != 0.0F || config_.hull_maxs[2] <= config_.eye_height)
        throw std::invalid_argument("player hull must use feet origin and contain the configured eye height");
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
        !std::isfinite(delta_seconds) || delta_seconds < 0.0F || delta_seconds > config_.max_frame_delta)
        throw std::invalid_argument("player update requires valid state and a bounded non-negative simulation tick");
    if (delta_seconds == 0.0F) return;

    state.last_collision = {};
    state.ground_collision = {};
    state.blocking_collision = {};
    state.slide_plane_count = 0;
    state.slide_iterations = 0;
    state.last_step = StepResult::not_attempted;
    const bool was_grounded = state.grounded;
    const Vec3 previous_ground_normal = normalized(state.ground_normal);
    // World-space Z is not a valid grounded test on a ramp: tangent velocity can
    // have positive Z while having zero velocity away from the supporting plane.
    const GroundProbe before = probe_ground(map, config_, state.origin, config_.ground_probe_distance);
    const float candidate_separation = before.walkable ? dot(state.velocity, before.normal) : 0.0F;
    const float previous_separation = was_grounded ? dot(state.velocity, previous_ground_normal) : 0.0F;
    const bool remains_supported = was_grounded &&
        previous_separation <= config_.ground_separation_speed;
    if (before.walkable && (candidate_separation <= config_.ground_separation_speed || remains_supported)) {
        state.grounded = true;
        state.surface = SurfaceState::grounded;
        state.ground_normal = before.normal;
        clip_to_plane(state.velocity, before.normal);
        state.ground_collision = before.collision;
    } else {
        state.grounded = false;
        state.surface = before.started_solid ? SurfaceState::started_solid :
            (before.hit ? SurfaceState::steep_slope : SurfaceState::airborne);
    }
    if (before.started_solid) {
        state.last_collision = before.collision;
        state.blocking_collision = before.collision;
    }

    const bool jump_now = input.jump && state.grounded;
    if (jump_now) {
        state.velocity[2] = config_.jump_speed;
        state.grounded = false;
        state.surface = SurfaceState::airborne;
    }

    const float yaw = state.yaw_degrees * std::numbers::pi_v<float> / 180.0F;
    const Vec3 forward{std::cos(yaw), std::sin(yaw), 0.0F};
    const Vec3 right{std::sin(yaw), -std::cos(yaw), 0.0F};
    float wish_x = forward[0] * std::clamp(input.forward, -1.0F, 1.0F) +
                   right[0] * std::clamp(input.right, -1.0F, 1.0F);
    float wish_y = forward[1] * std::clamp(input.forward, -1.0F, 1.0F) +
                   right[1] * std::clamp(input.right, -1.0F, 1.0F);
    float wish_length = std::hypot(wish_x, wish_y);
    if (wish_length > 1.0F) {
        wish_x /= wish_length;
        wish_y /= wish_length;
        wish_length = 1.0F;
    }
    Vec3 wish_direction{wish_x, wish_y, 0.0F};
    if (state.grounded && state.ground_normal[2] >= config_.walkable_normal_z) {
        const auto& n = state.ground_normal;
        wish_direction[2] = -(n[0] * wish_x + n[1] * wish_y) / std::max(n[2], 1.0e-4F);
        wish_direction = normalized(wish_direction);
    }
    const float wish_speed = std::min(config_.walk_speed * wish_length, config_.maximum_speed);
    state.wish_direction = wish_direction;
    state.wish_velocity = {wish_direction[0] * wish_speed, wish_direction[1] * wish_speed,
                           wish_direction[2] * wish_speed};
    if (state.grounded) apply_friction(state.velocity, config_, delta_seconds);
    accelerate(state.velocity, wish_direction, wish_speed,
               state.grounded ? config_.ground_acceleration : config_.air_acceleration, delta_seconds);
    const float horizontal_speed = std::hypot(state.velocity[0], state.velocity[1]);
    if (horizontal_speed > config_.maximum_speed) {
        const float scale = config_.maximum_speed / horizontal_speed;
        for (auto& component : state.velocity) component *= scale;
    }

    if (!state.grounded && !jump_now) state.velocity[2] -= config_.gravity * delta_seconds;

    Motion ordinary = slide_move(map, config_, state.origin, state.velocity, delta_seconds);
    Motion chosen = ordinary;
    const bool supported_before_move = state.grounded;
    // Walkable contact planes support the hull; they are not step obstacles.
    // Vertical/steep blocking planes still permit ordinary step-up attempts.
    if (supported_before_move && !jump_now && std::hypot(wish_x, wish_y) > 1.0e-4F &&
        ordinary.blocking_collision.hit) {
        Motion stepped;
        if (try_step(map, config_, state.origin, state.velocity, delta_seconds, ordinary, stepped, state.last_step))
            chosen = stepped;
    }
    state.origin = chosen.position;
    state.velocity = chosen.velocity;
    state.slide_plane_count = chosen.plane_count;
    state.slide_iterations = chosen.iterations;
    if (chosen.collision.hit) state.last_collision = chosen.collision;
    if (chosen.ground_collision.hit) state.ground_collision = chosen.ground_collision;
    if (chosen.blocking_collision.hit) state.blocking_collision = chosen.blocking_collision;

    const float snap_distance = (supported_before_move && !jump_now)
        ? config_.step_down_distance + config_.ground_probe_distance
        : config_.ground_probe_distance;
    if (!jump_now && (supported_before_move || state.velocity[2] <= 0.0F)) {
        const auto after = probe_ground(map, config_, state.origin, snap_distance);
        const float separation = after.walkable ? dot(state.velocity, after.normal) : 0.0F;
        if (after.walkable && (supported_before_move || separation <= config_.ground_separation_speed)) {
            if (after.hit) state.origin = after.end_position;
            clip_to_plane(state.velocity, after.normal);
            state.grounded = true;
            state.surface = SurfaceState::grounded;
            state.ground_normal = after.normal;
            state.ground_collision = after.collision;
        } else {
            state.grounded = false;
            if (after.started_solid) {
                state.surface = SurfaceState::started_solid;
                state.last_collision = after.collision;
            } else if (after.hit) {
                state.surface = SurfaceState::steep_slope;
            } else {
                state.surface = chosen.blocked ? SurfaceState::blocked : SurfaceState::airborne;
            }
        }
    } else {
        state.grounded = false;
        state.surface = chosen.started_solid ? SurfaceState::started_solid : SurfaceState::airborne;
    }
}

const char* to_string(SurfaceState state) noexcept {
    switch (state) {
    case SurfaceState::airborne: return "airborne";
    case SurfaceState::grounded: return "grounded";
    case SurfaceState::steep_slope: return "steep_slope";
    case SurfaceState::blocked: return "blocked";
    case SurfaceState::started_solid: return "started_solid";
    }
    return "unknown";
}

const char* to_string(StepResult result) noexcept {
    switch (result) {
    case StepResult::not_attempted: return "not_attempted";
    case StepResult::no_block: return "no_block";
    case StepResult::stepped: return "stepped";
    case StepResult::blocked_by_ceiling: return "blocked_by_ceiling";
    case StepResult::blocked_horizontally: return "blocked_horizontally";
    case StepResult::no_walkable_landing: return "no_walkable_landing";
    case StepResult::no_progress: return "no_progress";
    case StepResult::height_limit: return "height_limit";
    }
    return "unknown";
}

} // namespace libresource::player
