#pragma once

#include "libresource/bsp/geometry.hpp"
#include "libresource/render/camera.hpp"

#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace libresource::render {

struct DrawBatch {
    std::uint32_t material_index{};
    std::uint32_t first_index{};
    std::uint32_t index_count{};
    runtime::EntityId owner{};
};

struct TransparentDraw {
    std::uint32_t material_index{};
    std::uint32_t first_index{};
    std::uint32_t index_count{};
    std::array<float, 3> centroid{};
    runtime::EntityId owner{};
};

struct PreparedRealtimeScene {
    std::vector<std::uint32_t> indices;
    std::vector<DrawBatch> opaque_batches;
    std::vector<TransparentDraw> transparent_faces;
    std::array<float, 3> bounds_min{};
    std::array<float, 3> bounds_max{};
    std::uint64_t source_drawable_index_count{};
};

[[nodiscard]] PreparedRealtimeScene prepare_realtime_scene(
    const bsp::TriangleMesh& mesh, std::span<const std::uint8_t> alpha_test,
    std::span<const std::uint8_t> translucent);

// Column-major matrix matching GLSL mat4 layout. The output is clip-space and
// intentionally reproduces the existing renderer's orbit and first-person views.
using CameraMatrix = std::array<float, 16>;
[[nodiscard]] CameraMatrix make_camera_matrix(const OrbitCamera& camera,
    const std::array<float, 3>& bounds_min, const std::array<float, 3>& bounds_max,
    std::uint32_t width, std::uint32_t height);
[[nodiscard]] std::array<float, 4> transform_position(const CameraMatrix& matrix,
    const std::array<float, 3>& position) noexcept;

} // namespace libresource::render
