#include "libresource/render/realtime_scene.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <stdexcept>
#include <utility>

namespace libresource::render {
namespace {
constexpr double kPi = 3.14159265358979323846;

void set(CameraMatrix& matrix, std::size_t row, std::size_t column, double value) {
    matrix[column * 4 + row] = static_cast<float>(value);
}

std::array<double, 3> project_orbit(const std::array<float, 3>& point, double sin_yaw,
                                    double cos_yaw, double sin_elevation, double cos_elevation) {
    const double x = point[0], y = point[1], z = point[2];
    const double horizontal_depth = cos_yaw * x + sin_yaw * y;
    return {cos_yaw * y - sin_yaw * x,
            sin_elevation * horizontal_depth - cos_elevation * z,
            cos_elevation * horizontal_depth + sin_elevation * z};
}
} // namespace

PreparedRealtimeScene prepare_realtime_scene(const bsp::TriangleMesh& mesh,
                                              std::span<const std::uint8_t> alpha_test,
                                              std::span<const std::uint8_t> translucent) {
    if (!alpha_test.empty() && alpha_test.size() != mesh.materials.size())
        throw std::runtime_error("alpha-test settings do not match scene material slots");
    if (!translucent.empty() && translucent.size() != mesh.materials.size())
        throw std::runtime_error("translucency settings do not match scene material slots");

    PreparedRealtimeScene prepared;
    if (!mesh.vertices.empty()) {
        prepared.bounds_min.fill(std::numeric_limits<float>::infinity());
        prepared.bounds_max.fill(-std::numeric_limits<float>::infinity());
        for (const auto& vertex : mesh.vertices) {
            for (std::size_t axis = 0; axis < 3; ++axis) {
                const float value = vertex.position[axis];
                if (!std::isfinite(value)) throw std::runtime_error("scene contains a non-finite vertex position");
                prepared.bounds_min[axis] = std::min(prepared.bounds_min[axis], value);
                prepared.bounds_max[axis] = std::max(prepared.bounds_max[axis], value);
            }
        }
    }

    // Keep independently switchable instances separate even for shared materials.
    using BatchKey = std::pair<std::uint32_t, runtime::EntityId>;
    std::map<BatchKey, std::vector<std::uint32_t>> opaque_indices;
    std::uint64_t drawable_indices = 0;
    for (const auto& face : mesh.faces) {
        if (face.index_count == 0) continue;
        if (face.owner > mesh.entities.size()) throw std::runtime_error("invalid face owner");
        const std::uint64_t end = static_cast<std::uint64_t>(face.first_index) + face.index_count;
        if (end > mesh.indices.size() || face.index_count % 3 != 0)
            throw std::runtime_error("scene contains an invalid face index range");
        if (face.material_index >= mesh.materials.size() && !mesh.materials.empty())
            throw std::runtime_error("scene face references an invalid material slot");
        if (drawable_indices > std::numeric_limits<std::uint32_t>::max() - face.index_count)
            throw std::runtime_error("scene drawable index count exceeds 32-bit draw limits");
        drawable_indices += face.index_count;
        for (std::uint32_t i = 0; i < face.index_count; ++i) {
            if (mesh.indices[face.first_index + i] >= mesh.vertices.size())
                throw std::runtime_error("scene face references an invalid vertex");
        }
        const std::uint32_t material = face.material_index < mesh.materials.size() ? face.material_index : 0U;
        const bool is_alpha_tested = !alpha_test.empty() && alpha_test[material] != 0;
        const bool is_translucent = !is_alpha_tested && !translucent.empty() && translucent[material] != 0;
        if (!is_translucent) {
            auto& destination = opaque_indices[{material, face.owner}];
            destination.insert(destination.end(), mesh.indices.begin() + face.first_index,
                               mesh.indices.begin() + static_cast<std::ptrdiff_t>(end));
            continue;
        }

        const auto first_index = static_cast<std::uint32_t>(prepared.indices.size());
        std::array<double, 3> sum{};
        for (std::uint32_t i = 0; i < face.index_count; ++i) {
            const auto vertex_index = mesh.indices[face.first_index + i];
            if (vertex_index >= mesh.vertices.size()) throw std::runtime_error("scene face references an invalid vertex");
            const auto& position = mesh.vertices[vertex_index].position;
            for (std::size_t axis = 0; axis < 3; ++axis) sum[axis] += position[axis];
        }
        prepared.indices.insert(prepared.indices.end(), mesh.indices.begin() + face.first_index,
                               mesh.indices.begin() + static_cast<std::ptrdiff_t>(end));
        const double inverse_count = 1.0 / face.index_count;
        prepared.transparent_faces.push_back({material, first_index, face.index_count,
            {static_cast<float>(sum[0] * inverse_count), static_cast<float>(sum[1] * inverse_count),
             static_cast<float>(sum[2] * inverse_count)}, face.owner});
    }

    for (auto& [key, indices] : opaque_indices) {
        const auto [material, owner] = key;
        if (indices.empty()) continue;
        const auto first_index = static_cast<std::uint32_t>(prepared.indices.size());
        prepared.indices.insert(prepared.indices.end(), indices.begin(), indices.end());
        prepared.opaque_batches.push_back({material, first_index, static_cast<std::uint32_t>(indices.size()), owner});
    }
    prepared.source_drawable_index_count = drawable_indices;
    if (prepared.indices.size() != drawable_indices)
        throw std::runtime_error("realtime batching did not preserve every drawable scene index");
    return prepared;
}

CameraMatrix make_camera_matrix(const OrbitCamera& camera, const std::array<float, 3>& bounds_min,
                               const std::array<float, 3>& bounds_max,
                               std::uint32_t width, std::uint32_t height) {
    if (width == 0 || height == 0) throw std::invalid_argument("camera matrix requires a non-zero viewport");
    if (!std::isfinite(camera.yaw_degrees) || !std::isfinite(camera.elevation_degrees) ||
        !std::isfinite(camera.zoom) || camera.zoom <= 0.0F)
        throw std::invalid_argument("camera parameters must be finite and zoom must be positive");

    const double yaw = static_cast<double>(camera.yaw_degrees) * kPi / 180.0;
    const double elevation = static_cast<double>(camera.elevation_degrees) * kPi / 180.0;
    const double sy = std::sin(yaw), cy = std::cos(yaw);
    const double se = std::sin(elevation), ce = std::cos(elevation);
    CameraMatrix matrix{};

    if (!camera.first_person) {
        double min_x = std::numeric_limits<double>::infinity();
        double max_x = -min_x;
        double min_y = min_x, max_y = -min_x, min_depth = min_x, max_depth = -min_x;
        for (unsigned corner = 0; corner < 8; ++corner) {
            const std::array<float, 3> point{
                (corner & 1U) ? bounds_max[0] : bounds_min[0],
                (corner & 2U) ? bounds_max[1] : bounds_min[1],
                (corner & 4U) ? bounds_max[2] : bounds_min[2]};
            const auto projected = project_orbit(point, sy, cy, se, ce);
            min_x = std::min(min_x, projected[0]); max_x = std::max(max_x, projected[0]);
            min_y = std::min(min_y, projected[1]); max_y = std::max(max_y, projected[1]);
            min_depth = std::min(min_depth, projected[2]); max_depth = std::max(max_depth, projected[2]);
        }
        const double world_width = std::max(max_x - min_x, 1.0);
        const double world_height = std::max(max_y - min_y, 1.0);
        const double scale = std::min(static_cast<double>(width) * 0.8 / world_width,
                                      static_cast<double>(height) * 0.8 / world_height) * camera.zoom;
        const double sx = scale * 2.0 / width;
        const double sy_scale = scale * 2.0 / height;
        const double cx = (min_x + max_x) * 0.5;
        const double cy_screen = (min_y + max_y) * 0.5;
        const double depth_span = std::max(max_depth - min_depth, 1.0);
        const double depth_scale = -0.9 / depth_span;
        const double depth_offset = 0.05 + 0.9 * max_depth / depth_span;
        set(matrix, 0, 0, -sx * sy);
        set(matrix, 0, 1, sx * cy);
        set(matrix, 0, 3, -sx * cx);
        set(matrix, 1, 0, sy_scale * se * cy);
        set(matrix, 1, 1, sy_scale * se * sy);
        set(matrix, 1, 2, -sy_scale * ce);
        set(matrix, 1, 3, -sy_scale * cy_screen);
        set(matrix, 2, 0, depth_scale * ce * cy);
        set(matrix, 2, 1, depth_scale * ce * sy);
        set(matrix, 2, 2, depth_scale * se);
        set(matrix, 2, 3, depth_offset);
        set(matrix, 3, 3, 1.0);
        return matrix;
    }

    for (const auto component : camera.position)
        if (!std::isfinite(component)) throw std::invalid_argument("first-person camera position must be finite");
    constexpr double near_plane = 2.0;
    constexpr double far_plane = 32768.0;
    constexpr double vertical_fov = 75.0 * kPi / 180.0;
    const double focal = 1.0 / std::tan(vertical_fov * 0.5);
    const double x_scale = focal * static_cast<double>(height) / width;
    const double depth_scale = far_plane / (far_plane - near_plane);
    const double depth_bias = near_plane * far_plane / (far_plane - near_plane);
    const double camera_horizontal = cy * camera.position[0] + sy * camera.position[1];
    const double camera_depth = ce * camera_horizontal + se * camera.position[2];

    // Source uses +X forward, +Y left and +Z up at yaw zero.
    set(matrix, 0, 0, sy * x_scale);
    set(matrix, 0, 1, -cy * x_scale);
    set(matrix, 0, 3, (cy * camera.position[1] - sy * camera.position[0]) * x_scale);
    set(matrix, 1, 0, se * cy * focal);
    set(matrix, 1, 1, se * sy * focal);
    set(matrix, 1, 2, -ce * focal);
    set(matrix, 1, 3, (-se * camera_horizontal + ce * camera.position[2]) * focal);
    set(matrix, 2, 0, depth_scale * ce * cy);
    set(matrix, 2, 1, depth_scale * ce * sy);
    set(matrix, 2, 2, depth_scale * se);
    set(matrix, 2, 3, -depth_scale * camera_depth - depth_bias);
    set(matrix, 3, 0, ce * cy);
    set(matrix, 3, 1, ce * sy);
    set(matrix, 3, 2, se);
    set(matrix, 3, 3, -camera_depth);
    return matrix;
}

std::array<float, 4> transform_position(const CameraMatrix& matrix,
                                        const std::array<float, 3>& position) noexcept {
    std::array<float, 4> result{};
    for (std::size_t row = 0; row < 4; ++row)
        result[row] = matrix[row] * position[0] + matrix[4 + row] * position[1] +
                      matrix[8 + row] * position[2] + matrix[12 + row];
    return result;
}

} // namespace libresource::render
