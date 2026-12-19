#pragma once

#include <algorithm>
#include <array>
#include <cmath>

namespace libresource::render {

struct OrbitCamera {
    float yaw_degrees{45.0F};
    float elevation_degrees{35.26439F};
    float zoom{1.0F};
    bool first_person{};
    std::array<float, 3> position{};
};

struct StepSmoothingConfig {
    bool enabled{true};
    float time_constant_seconds{0.11F};
    float maximum_vertical_offset{36.0F};
};

// Visual-only lag for discrete, collision-validated stair transitions.
// Physical player position remains authoritative and is never modified here.
class StepCameraSmoother {
public:
    void reset() noexcept { vertical_offset_ = 0.0F; }

    void advance(float elapsed_seconds, const StepSmoothingConfig& config) noexcept {
        if (!config.enabled) {
            reset();
            return;
        }
        if (elapsed_seconds <= 0.0F || !std::isfinite(elapsed_seconds) ||
            config.time_constant_seconds <= 0.0F || !std::isfinite(config.time_constant_seconds)) return;
        vertical_offset_ *= std::exp(-elapsed_seconds / config.time_constant_seconds);
        if (std::abs(vertical_offset_) < 0.01F) vertical_offset_ = 0.0F;
    }

    void register_step(float physical_vertical_delta, const StepSmoothingConfig& config) noexcept {
        if (!config.enabled || !std::isfinite(physical_vertical_delta) ||
            !std::isfinite(config.maximum_vertical_offset) || config.maximum_vertical_offset <= 0.0F) {
            reset();
            return;
        }
        vertical_offset_ = std::clamp(vertical_offset_ - physical_vertical_delta,
                                      -config.maximum_vertical_offset, config.maximum_vertical_offset);
    }

    void set_vertical_offset(float offset, const StepSmoothingConfig& config) noexcept {
        if (!config.enabled || !std::isfinite(offset) || !std::isfinite(config.maximum_vertical_offset) ||
            config.maximum_vertical_offset <= 0.0F) {
            reset();
            return;
        }
        vertical_offset_ = std::clamp(offset, -config.maximum_vertical_offset,
                                      config.maximum_vertical_offset);
    }

    [[nodiscard]] float vertical_offset() const noexcept { return vertical_offset_; }

private:
    float vertical_offset_{};
};

} // namespace libresource::render
