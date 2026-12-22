#include "libresource/render/realtime_scene.hpp"
#include "libresource/model/scene.hpp"

#include <cmath>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

bool near(float lhs, float rhs, float epsilon = 1.0e-4F) {
    return std::abs(lhs - rhs) <= epsilon;
}

libresource::bsp::TriangleMesh make_mesh() {
    libresource::bsp::TriangleMesh mesh;
    mesh.materials = {{"mat0", ""}, {"mat1", ""}, {"mat2", ""}};
    mesh.vertices.resize(18);
    for (std::size_t i = 0; i < mesh.vertices.size(); ++i)
        mesh.vertices[i].position = {static_cast<float>(i % 3), static_cast<float>(i / 3), 0.0F};
    for (std::uint32_t i = 0; i < 18; ++i) mesh.indices.push_back(i);
    mesh.faces = {
        {0, 3, 0, 2}, {3, 3, 0, 0}, {6, 3, 0, 2},
        {9, 3, 0, 1}, {12, 3, 0, 1}, {15, 3, 0, 0}};
    return mesh;
}

void test_opaque_material_batches() {
    const auto mesh = make_mesh();
    const auto prepared = libresource::render::prepare_realtime_scene(mesh, {}, {});
    require(prepared.opaque_batches.size() == 3, "six faces across three materials should form three opaque batches");
    require(prepared.transparent_faces.empty(), "opaque mesh unexpectedly produced transparent faces");
    require(prepared.indices.size() == mesh.indices.size(), "batching dropped or duplicated source indices");
    require(prepared.source_drawable_index_count == mesh.indices.size(), "drawable index count does not match source ranges");
    for (const auto& batch : prepared.opaque_batches)
        require(batch.index_count == 6, "same-material opaque faces were not combined into one batch");
}

void test_entity_batches() {
    auto mesh = make_mesh();
    const auto owner = mesh.entities.add({});
    mesh.faces[0].owner = owner;
    mesh.faces[1].owner = owner;
    const std::vector<std::uint8_t> translucent{0, 0, 1};
    const auto prepared = libresource::render::prepare_realtime_scene(mesh, {}, translucent);
    require(prepared.opaque_batches.size() == 3 && prepared.opaque_batches[1].owner == owner &&
            prepared.opaque_batches[0].owner == 0 && prepared.transparent_faces[0].owner == owner &&
            prepared.transparent_faces[1].owner == 0, "shared materials merged independent entity draws");
}

void test_transparency_and_alpha_test() {
    const auto mesh = make_mesh();
    const std::vector<std::uint8_t> alpha_test{0, 1, 0};
    const std::vector<std::uint8_t> translucent{0, 1, 1};
    const auto prepared = libresource::render::prepare_realtime_scene(mesh, alpha_test, translucent);
    require(prepared.opaque_batches.size() == 2, "alpha-tested translucent material should remain in opaque batches");
    require(prepared.transparent_faces.size() == 2, "translucent material faces were not preserved separately");
    require(prepared.indices.size() == mesh.indices.size(), "transparent sorting data lost source indices");
    require(prepared.transparent_faces[0].material_index == 2, "transparent draw has wrong material slot");
}

void test_invalid_drawable_geometry_is_rejected() {
    auto mesh = make_mesh();
    mesh.indices[0] = static_cast<std::uint32_t>(mesh.vertices.size());
    bool invalid_vertex_rejected = false;
    try {
        (void)libresource::render::prepare_realtime_scene(mesh, {}, {});
    } catch (const std::runtime_error&) {
        invalid_vertex_rejected = true;
    }
    require(invalid_vertex_rejected, "drawable face with out-of-range vertex index was accepted");

    mesh = make_mesh();
    mesh.faces[0].first_index = static_cast<std::uint32_t>(mesh.indices.size() - 1);
    bool invalid_range_rejected = false;
    try {
        (void)libresource::render::prepare_realtime_scene(mesh, {}, {});
    } catch (const std::runtime_error&) {
        invalid_range_rejected = true;
    }
    require(invalid_range_rejected, "drawable face with out-of-range index range was accepted");
}

void test_camera_matrices() {
    using namespace libresource::render;
    const std::array<float, 3> bounds_min{-1.0F, -1.0F, -1.0F};
    const std::array<float, 3> bounds_max{1.0F, 1.0F, 1.0F};
    OrbitCamera orbit;
    const auto orbit_matrix = make_camera_matrix(orbit, bounds_min, bounds_max, 1920, 1080);
    const auto center = transform_position(orbit_matrix, {0.0F, 0.0F, 0.0F});
    require(near(center[0], 0.0F) && near(center[1], 0.0F), "orbit fit did not center the world origin");
    require(center[2] >= 0.05F && center[2] <= 0.95F, "orbit depth escaped the Vulkan 0..1 range");
    const auto orbit_corner = transform_position(orbit_matrix, bounds_max);
    require(std::abs(orbit_corner[0]) <= 1.0F && std::abs(orbit_corner[1]) <= 1.0F,
            "orbit AABB corner is outside clip space");

    OrbitCamera first_person;
    first_person.first_person = true;
    first_person.elevation_degrees = 0.0F;
    first_person.yaw_degrees = 0.0F;
    const auto forward_x = transform_position(make_camera_matrix(first_person, bounds_min, bounds_max, 1920, 1080),
                                              {2.0F, 0.0F, 0.0F});
    require(near(forward_x[0] / forward_x[3], 0.0F) && near(forward_x[1] / forward_x[3], 0.0F),
            "yaw zero should look along positive X");
    require(near(forward_x[2] / forward_x[3], 0.0F), "near plane should map to Vulkan depth zero");

    first_person.position = {10, 20, 30};
    const auto view = make_camera_matrix(first_person, bounds_min, bounds_max, 1920, 1080);
    require(transform_position(view, {16, 19, 30})[0] > 0 && transform_position(view, {16, 21, 30})[0] < 0,
            "positive world Y must project left when looking along X");
    orbit.yaw_degrees = 0;
    require(transform_position(make_camera_matrix(orbit, bounds_min, bounds_max, 1920, 1080), {0, 1, 0})[0] > 0,
            "orbit looking back along negative X must project positive Y to the right");
    first_person.position = {};
    first_person.yaw_degrees = 90.0F;
    const auto forward_y = transform_position(make_camera_matrix(first_person, bounds_min, bounds_max, 1920, 1080),
                                              {0.0F, 2.0F, 0.0F});
    require(near(forward_y[0] / forward_y[3], 0.0F) && near(forward_y[1] / forward_y[3], 0.0F),
            "positive yaw should turn the view toward positive Y");

    first_person.yaw_degrees = 0.0F;
    const auto far_point = transform_position(make_camera_matrix(first_person, bounds_min, bounds_max, 1920, 1080),
                                              {32768.0F, 0.0F, 0.0F});
    require(near(far_point[2] / far_point[3], 1.0F, 2.0e-4F), "far plane should map to Vulkan depth one");

    const auto wide = transform_position(make_camera_matrix(first_person, bounds_min, bounds_max, 1920, 1080),
                                         {2.0F, 0.5F, 0.0F});
    const auto tall = transform_position(make_camera_matrix(first_person, bounds_min, bounds_max, 1080, 1920),
                                         {2.0F, 0.5F, 0.0F});
    require(!near(wide[0] / wide[3], tall[0] / tall[3]), "first-person projection ignored viewport aspect ratio");
}
}

// LS-004: static-prop model geometry must batch together with world geometry
// in the realtime scene while keeping per-material transparency semantics.
void test_combined_world_and_model_scene() {
    using libresource::bsp::TriangleMesh;
    TriangleMesh combined = make_mesh(); // 3 world materials, 6 faces, 18 indices
    libresource::model::StaticModel unit;
    libresource::model::Mesh model_mesh;
    model_mesh.name = "prop";
    model_mesh.material_name = "model_mat";
    model_mesh.vertices = {
        {{1.0F, 0.0F, 0.0F}, {0.0F, 0.0F, 1.0F}, {0.0F, 0.0F}},
        {{0.0F, 1.0F, 0.0F}, {0.0F, 0.0F, 1.0F}, {0.0F, 0.0F}},
        {{0.0F, 0.0F, 1.0F}, {0.0F, 0.0F, 1.0F}, {0.0F, 0.0F}},
    };
    model_mesh.indices = {0, 1, 2};
    unit.meshes.push_back(model_mesh);
    unit.triangles = 1;
    unit.body_parts = 1;
    unit.source_meshes = 1;
    const auto shared = std::make_shared<const libresource::model::StaticModel>(unit);
    libresource::model::append_placed_models(
        combined, {libresource::model::PlacedModel{"prop", {0, 0, 0}, {0, 0, 0}, shared}});
    require(combined.materials.size() == 4, "model material must be appended to the world materials");
    require(combined.indices.size() == 21, "combined scene must chain world and model indices");

    const auto prepared = libresource::render::prepare_realtime_scene(combined, {}, {});
    require(prepared.opaque_batches.size() == 4,
            "three world materials plus the model material must form four opaque batches");
    require(prepared.source_drawable_index_count == 21 &&
            prepared.indices.size() == 21,
            "batching must keep every world and model index");

    // The model's material becomes translucent: its face moves to the
    // transparent pass while the world faces stay opaque.
    const std::vector<std::uint8_t> translucent{0, 0, 0, 1};
    const auto prepared_translucent = libresource::render::prepare_realtime_scene(combined, {}, translucent);
    require(prepared_translucent.opaque_batches.size() == 3,
            "translucent model face must leave the opaque batches");
    require(prepared_translucent.transparent_faces.size() == 1 &&
            prepared_translucent.transparent_faces[0].material_index == 3,
            "exactly the model face must be scheduled for transparent sorting");
    require(prepared_translucent.source_drawable_index_count == 21,
            "transparent scheduling must not drop drawable indices");
}

int main() {
    test_opaque_material_batches();
    test_entity_batches();
    test_transparency_and_alpha_test();
    test_invalid_drawable_geometry_is_rejected();
    test_combined_world_and_model_scene();
    test_camera_matrices();
    return 0;
}
