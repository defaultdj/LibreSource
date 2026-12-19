#pragma once

#include <array>

namespace libresource::render {

struct OrbitCamera {
    float yaw_degrees{45.0F};
    float elevation_degrees{35.26439F};
    float zoom{1.0F};
    bool first_person{};
    std::array<float, 3> position{};
};

} // namespace libresource::render
