#pragma once

#include <array>
#include <cmath>

namespace libresource::source {
inline std::array<float, 3> rotate(const std::array<float, 3>& value, const std::array<float, 3>& angles) {
    constexpr float kRadians = 0.01745329251994329577F;
    const float pitch = angles[0] * kRadians;
    const float yaw = angles[1] * kRadians;
    const float roll = angles[2] * kRadians;
    const float sp = std::sin(pitch), cp = std::cos(pitch);
    const float sy = std::sin(yaw), cy = std::cos(yaw);
    const float sr = std::sin(roll), cr = std::cos(roll);
    return {
        (cp * cy) * value[0] + (sr * sp * cy - cr * sy) * value[1] + (cr * sp * cy + sr * sy) * value[2],
        (cp * sy) * value[0] + (sr * sp * sy + cr * cy) * value[1] + (cr * sp * sy - sr * cy) * value[2],
        (-sp) * value[0] + (sr * cp) * value[1] + (cr * cp) * value[2]
    };
}

} // namespace libresource::source
