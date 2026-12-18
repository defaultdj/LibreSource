#include "libresource/model/scene.hpp"

#include "libresource/filesystem/game_filesystem.hpp"
#include "libresource/material/keyvalues.hpp"
#include "libresource/texture/vtf.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace libresource::model {
namespace {
std::array<float, 3> rotate(const std::array<float, 3>& value, const std::array<float, 3>& angles) {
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

std::string safe_name(std::string name) {
    for (auto& ch : name)
        if (!(std::isalnum(static_cast<unsigned char>(ch)) || ch == '_' || ch == '-' || ch == '.')) ch = '_';
    return name.empty() ? "prop" : name;
}
std::string bsp_material_id(std::size_t index, const bsp::MaterialSlot& material) {
    return "bsp_" + std::to_string(index) + "_" + safe_name(material.name.empty() ? "fallback" : material.name);
}
std::string model_material_id(const Mesh& mesh) {
    return "mdl_" + safe_name(mesh.material_name.empty() ? "unassigned" : mesh.material_name);
}

std::optional<texture::RgbaTexture> load_vmt_base_texture(
    filesystem::GameFileSystem& game_files, const std::string& vmt_path) {
    const auto vmt_bytes = game_files.read(vmt_path);
    if (!vmt_bytes) throw std::runtime_error("VMT is missing: " + vmt_path);
    std::string source(vmt_bytes->begin(), vmt_bytes->end());
    if (const auto nul = source.find('\0'); nul != std::string::npos) source.resize(nul);
    const auto material = material::KeyValues::parse(source);
    auto base_texture = material.base_texture();
    if (base_texture.empty()) {
        const auto* secondary_texture = material.find("$basetexture2");
        if (secondary_texture && !secondary_texture->is_object()) base_texture = secondary_texture->value;
    }
    if (base_texture.empty()) return std::nullopt;
    std::replace(base_texture.begin(), base_texture.end(), '\\', '/');
    if (base_texture.starts_with("materials/")) base_texture.erase(0, 10);
    std::string lowercase = base_texture;
    std::transform(lowercase.begin(), lowercase.end(), lowercase.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    if (lowercase.starts_with("_rt_")) return std::nullopt;
    if (lowercase.ends_with(".vtf")) base_texture.resize(base_texture.size() - 4);
    const auto vtf_path = "materials/" + base_texture + ".vtf";
    const auto vtf_bytes = game_files.read(vtf_path);
    if (!vtf_bytes) throw std::runtime_error("VTF is missing: " + vtf_path);
    return texture::decode_vtf(*vtf_bytes);
}

void write_texture_ppm(const std::filesystem::path& path, const texture::RgbaTexture& image) {
    const auto expected = static_cast<std::uint64_t>(image.width) * image.height * 4;
    if (image.width == 0 || image.height == 0 || expected != image.pixels.size())
        throw std::runtime_error("decoded texture has an invalid pixel buffer");
    std::ofstream output(path, std::ios::binary);
    if (!output) throw std::runtime_error("cannot create PPM texture: " + path.string());
    output << "P6\n" << image.width << ' ' << image.height << "\n255\n";
    for (std::size_t i = 0; i < image.pixels.size(); i += 4) {
        output.put(static_cast<char>(image.pixels[i]));
        output.put(static_cast<char>(image.pixels[i + 1]));
        output.put(static_cast<char>(image.pixels[i + 2]));
    }
    if (!output) throw std::runtime_error("failed while writing PPM texture: " + path.string());
}
}

std::vector<PlacedModel> load_static_prop_models(
    filesystem::GameFileSystem& game_files, const std::vector<bsp::StaticPropInstance>& static_props) {
    std::unordered_map<std::string, std::shared_ptr<const StaticModel>> model_cache;
    std::unordered_set<std::string> failed_models;
    std::vector<PlacedModel> placed_models;
    placed_models.reserve(static_props.size());
    for (const auto& prop : static_props) {
        const auto model_key = prop.model_path + "#skin=" + std::to_string(prop.skin);
        auto found = model_cache.find(model_key);
        if (found == model_cache.end() && !failed_models.contains(model_key)) {
            try {
                const std::filesystem::path model_file(prop.model_path);
                std::string extension = model_file.extension().string();
                std::transform(extension.begin(), extension.end(), extension.begin(),
                               [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
                if (extension != ".mdl") throw std::runtime_error("static-prop model path does not end in .mdl");
                if (prop.skin < 0) throw std::runtime_error("static-prop has a negative skin family");
                const auto stem = model_file.parent_path() / model_file.stem();
                auto vvd_path = stem; vvd_path += ".vvd";
                auto vtx_path = stem; vtx_path += ".dx90.vtx";
                const auto mdl_bytes = game_files.read(prop.model_path);
                const auto vvd_bytes = game_files.read(vvd_path.generic_string());
                const auto vtx_bytes = game_files.read(vtx_path.generic_string());
                if (!mdl_bytes || !vvd_bytes || !vtx_bytes)
                    throw std::runtime_error("one or more MDL/VVD/VTX assets are missing from mounted game files");
                auto loaded = std::make_shared<const StaticModel>(
                    load_static_model(*mdl_bytes, *vvd_bytes, *vtx_bytes, static_cast<std::uint32_t>(prop.skin)));
                found = model_cache.emplace(model_key, std::move(loaded)).first;
            } catch (const std::exception& error) {
                failed_models.insert(model_key);
                std::cerr << "warning: skipping static prop " << prop.model_path << " (skin " << prop.skin << "): "
                          << error.what() << '\n';
            }
        }
        if (found == model_cache.end()) continue;
        placed_models.push_back({std::filesystem::path(prop.model_path).stem().string(),
                                 prop.origin, prop.angles, found->second});
    }
    return placed_models;
}

void append_placed_models(bsp::TriangleMesh& world, const std::vector<PlacedModel>& props) {
    std::map<std::string, std::uint32_t> material_indices;
    for (std::uint32_t i = 0; i < world.materials.size(); ++i) {
        const auto& material = world.materials[i];
        const auto key = material.vmt_path.empty() ? "name:" + material.name : "vmt:" + material.vmt_path;
        material_indices.emplace(key, i);
    }
    for (const auto& prop : props) {
        if (!prop.model) continue;
        for (const auto& mesh : prop.model->meshes) {
            if (mesh.indices.empty()) continue;
            const auto max_index = static_cast<std::size_t>(std::numeric_limits<std::uint32_t>::max());
            if (mesh.vertices.size() > max_index || mesh.indices.size() > max_index ||
                world.vertices.size() > max_index - mesh.vertices.size() ||
                world.indices.size() > max_index - mesh.indices.size())
                throw std::runtime_error("combined BSP/static-prop scene exceeds 32-bit mesh limits");
            const auto vertex_base = static_cast<std::uint32_t>(world.vertices.size());
            const auto first_index = static_cast<std::uint32_t>(world.indices.size());
            for (const auto& vertex : mesh.vertices) {
                const auto position = rotate(vertex.position, prop.angles);
                bsp::MeshVertex combined;
                combined.position = {position[0] + prop.origin[0], position[1] + prop.origin[1], position[2] + prop.origin[2]};
                combined.uv = vertex.uv;
                world.vertices.push_back(combined);
            }
            for (const auto index : mesh.indices) {
                if (index >= mesh.vertices.size()) throw std::runtime_error("model mesh index exceeds its vertex buffer");
                world.indices.push_back(vertex_base + index);
            }
            const auto key = mesh.material_vmt_path.empty() ? "name:" + mesh.material_name : "vmt:" + mesh.material_vmt_path;
            auto found = material_indices.find(key);
            if (found == material_indices.end()) {
                const auto next = static_cast<std::uint32_t>(world.materials.size());
                world.materials.push_back({mesh.material_name.empty() ? "model_material" : mesh.material_name, mesh.material_vmt_path});
                found = material_indices.emplace(key, next).first;
            }
            const auto index_count = static_cast<std::uint32_t>(mesh.indices.size());
            world.faces.push_back({first_index, index_count, -1, found->second});
            const auto triangles = index_count / 3;
            if (triangles > std::numeric_limits<std::uint32_t>::max() - world.stats.triangles ||
                world.stats.rendered_faces == std::numeric_limits<std::uint32_t>::max() ||
                world.stats.source_faces == std::numeric_limits<std::uint32_t>::max())
                throw std::runtime_error("combined BSP/static-prop scene statistics overflow");
            world.stats.triangles += triangles;
            ++world.stats.rendered_faces;
            ++world.stats.source_faces;
        }
    }
}

void write_scene_obj(const bsp::TriangleMesh& world, const std::vector<PlacedModel>& props,
                     const std::filesystem::path& output_path,
                     const std::unordered_map<std::string, std::string>& diffuse_texture_files) {
    const auto material_path = output_path.parent_path() / (output_path.stem().string() + ".mtl");
    std::ofstream mtl(material_path);
    if (!mtl) throw std::runtime_error("cannot create material library: " + material_path.string());
    std::map<std::string, std::string> materials;
    for (std::size_t i = 0; i < world.materials.size(); ++i)
        materials.emplace(bsp_material_id(i, world.materials[i]), world.materials[i].vmt_path);
    for (const auto& prop : props) {
        if (!prop.model) continue;
        for (const auto& mesh : prop.model->meshes)
            if (!mesh.material_name.empty()) materials.emplace(model_material_id(mesh), mesh.material_vmt_path);
    }
    mtl.precision(9);
    for (const auto& [name, vmt_path] : materials) {
        mtl << "newmtl " << name << '\n' << "Kd 1 1 1\n" << "illum 2\n";
        if (!vmt_path.empty()) {
            mtl << "# Source VMT: " << vmt_path << '\n';
            const auto texture = diffuse_texture_files.find(vmt_path);
            if (texture != diffuse_texture_files.end()) mtl << "map_Kd " << texture->second << '\n';
        }
        mtl << '\n';
    }
    if (!mtl) throw std::runtime_error("failed writing material library: " + material_path.string());

    std::ofstream out(output_path);
    if (!out) throw std::runtime_error("cannot create OBJ file: " + output_path.string());
    out << "mtllib " << material_path.filename().string() << '\n';
    out.precision(9);
    std::uint64_t vertex_base = 1;
    std::uint64_t uv_base = 1;
    std::uint64_t normal_base = 1;

    out << "o world_bsp\n";
    for (const auto& vertex : world.vertices)
        out << "v " << vertex.position[0] << ' ' << vertex.position[1] << ' ' << vertex.position[2] << '\n';
    for (const auto& vertex : world.vertices) out << "vt " << vertex.uv[0] << ' ' << vertex.uv[1] << '\n';
    for (const auto& face : world.faces) {
        out << "g bsp_material_" << face.material_index << '\n';
        if (face.material_index < world.materials.size())
            out << "usemtl " << bsp_material_id(face.material_index, world.materials[face.material_index]) << '\n';
        const auto end = static_cast<std::size_t>(face.first_index) + face.index_count;
        for (std::size_t i = face.first_index; i + 2 < end; i += 3) {
            out << "f";
            for (std::size_t k = 0; k < 3; ++k) {
                const auto index = vertex_base + world.indices[i + k];
                out << ' ' << index << '/' << uv_base + world.indices[i + k];
            }
            out << '\n';
        }
    }
    vertex_base += world.vertices.size();
    uv_base += world.vertices.size();

    for (std::size_t prop_index = 0; prop_index < props.size(); ++prop_index) {
        const auto& prop = props[prop_index];
        if (!prop.model) continue;
        for (const auto& mesh : prop.model->meshes) {
            out << "o " << safe_name(prop.name) << '_' << prop_index << '_' << safe_name(mesh.name) << '\n';
            if (!mesh.material_name.empty()) out << "usemtl " << model_material_id(mesh) << '\n';
            for (const auto& vertex : mesh.vertices) {
                const auto position = rotate(vertex.position, prop.angles);
                out << "v " << position[0] + prop.origin[0] << ' '
                    << position[1] + prop.origin[1] << ' ' << position[2] + prop.origin[2] << '\n';
            }
            for (const auto& vertex : mesh.vertices) out << "vt " << vertex.uv[0] << ' ' << vertex.uv[1] << '\n';
            for (const auto& vertex : mesh.vertices) {
                auto normal = rotate(vertex.normal, prop.angles);
                const auto length = std::sqrt(normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2]);
                if (length > 0.0F) for (auto& component : normal) component /= length;
                out << "vn " << normal[0] << ' ' << normal[1] << ' ' << normal[2] << '\n';
            }
            for (std::size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
                out << "f";
                for (std::size_t k = 0; k < 3; ++k) {
                    const auto index = static_cast<std::uint64_t>(mesh.indices[i + k]);
                    out << ' ' << vertex_base + index << '/' << uv_base + index << '/' << normal_base + index;
                }
                out << '\n';
            }
            vertex_base += mesh.vertices.size();
            uv_base += mesh.vertices.size();
            normal_base += mesh.vertices.size();
        }
    }
    if (!out) throw std::runtime_error("failed while writing OBJ file: " + output_path.string());
}

std::vector<texture::RgbaTexture> load_scene_material_textures(
    const bsp::TriangleMesh& scene, filesystem::GameFileSystem& game_files) {
    std::vector<texture::RgbaTexture> images;
    images.reserve(scene.materials.size());
    std::size_t untextured_count = 0;
    for (const auto& material_slot : scene.materials) {
        if (material_slot.vmt_path.empty()) {
            images.push_back(texture::RgbaTexture{1, 1, 0, {255, 255, 255, 255}});
            ++untextured_count;
            continue;
        }
        try {
            auto image = load_vmt_base_texture(game_files, material_slot.vmt_path);
            if (image) images.push_back(std::move(*image));
            else {
                images.push_back(texture::RgbaTexture{1, 1, 0, {255, 255, 255, 255}});
                ++untextured_count;
            }
        } catch (const std::exception& error) {
            std::cerr << "warning: " << material_slot.name << ": " << error.what() << " (using magenta fallback)\n";
            images.push_back(texture::RgbaTexture{1, 1, 0, {255, 0, 255, 255}});
        }
    }
    if (untextured_count != 0)
        std::cerr << "info: " << untextured_count
                  << " materials have no diffuse texture (using white/vertex-light fallback)\n";
    return images;
}

std::size_t export_textured_scene_obj(const bsp::TriangleMesh& world, const std::vector<PlacedModel>& props,
                                      filesystem::GameFileSystem& game_files,
                                      const std::filesystem::path& output_path) {
    std::set<std::string> material_paths;
    for (const auto& material : world.materials)
        if (!material.vmt_path.empty()) material_paths.insert(material.vmt_path);
    for (const auto& prop : props) {
        if (!prop.model) continue;
        for (const auto& mesh : prop.model->meshes)
            if (!mesh.material_vmt_path.empty()) material_paths.insert(mesh.material_vmt_path);
    }

    const auto texture_directory = output_path.parent_path() / (output_path.stem().string() + "_textures");
    std::unordered_map<std::string, std::string> diffuse_texture_files;
    std::size_t texture_index = 0;
    for (const auto& vmt_path : material_paths) {
        try {
            const auto image = load_vmt_base_texture(game_files, vmt_path);
            if (!image) continue;
            std::filesystem::create_directories(texture_directory);
            const auto filename = "texture_" + std::to_string(texture_index++) + ".ppm";
            write_texture_ppm(texture_directory / filename, *image);
            diffuse_texture_files.emplace(vmt_path,
                (texture_directory.filename() / filename).generic_string());
        } catch (const std::exception& error) {
            std::cerr << "warning: no diffuse texture for " << vmt_path << ": " << error.what() << '\n';
        }
    }
    write_scene_obj(world, props, output_path, diffuse_texture_files);
    return diffuse_texture_files.size();
}

} // namespace libresource::model
