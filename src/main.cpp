#include "libresource/app/launch_menu.hpp"
#include "libresource/bsp/map.hpp"
#include "libresource/bsp/pakfile.hpp"
#include "libresource/bsp/geometry.hpp"
#include "libresource/bsp/visibility.hpp"
#include "libresource/filesystem/game_filesystem.hpp"
#include "libresource/material/keyvalues.hpp"
#include "libresource/model/studio_model.hpp"
#include "libresource/model/scene.hpp"
#include "libresource/texture/vtf.hpp"
#include "libresource/vpk/archive.hpp"
#ifdef LIBRESOURCE_HAS_VULKAN
#include "libresource/render/vulkan_context.hpp"
#endif
#ifdef LIBRESOURCE_HAS_VULKAN_RENDERER
#include "libresource/render/offscreen_renderer.hpp"
#endif

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {
void usage() {
    std::cerr << "LibreSource developer tools\n"
              << "Usage:\n"
              << "  libresource launch <game-directory-or-install-root>\n"
              << "  libresource scan <game-directory>\n"
              << "  libresource asset-cat <game-directory> <game-relative-path>\n"
              << "  libresource vpk-info <*_dir.vpk>\n"
              << "  libresource vpk-cat <*_dir.vpk> <game-relative-path>\n"
              << "  libresource bsp-info <map.bsp>\n"
              << "  libresource bsp-pak-list <map.bsp>\n"
              << "  libresource bsp-pak-cat <map.bsp> <game-relative-path>\n"
              << "  libresource bsp-vis <map.bsp> <cluster-index>\n"
              << "  libresource bsp-entities <map.bsp>\n"
              << "  libresource bsp-materials <game-directory> <map.bsp>\n"
              << "  libresource material-preview <game-directory> <material.vmt> <output.ppm>\n"
              << "  libresource vtf-convert <input.vtf> <output.ppm>\n"
              << "  libresource bsp-obj <map.bsp> <output.obj>\n"
              << "  libresource model-obj <model.mdl> <model.vvd> <model.dx90.vtx> <output.obj> [--skin id]\n"
              << "  libresource bsp-scene-obj <game-directory> <map.bsp> <output.obj> [--cluster id]\n"
              << "  libresource bsp-render <game-directory> <map.bsp> <output.ppm> [width height] [--cluster id]\n"
              << "  libresource bsp-render-scene <game-directory> <map.bsp> <output.ppm> [width height] [--cluster id]\n"
              << "  libresource vulkan-info\n";
}

void print_quoted(const std::string& value) {
    std::cout << '"';
    for (const char ch : value) {
        if (ch == '"' || ch == '\\') std::cout << '\\';
        if (ch == '\n') std::cout << "\\n";
        else if (ch == '\r') std::cout << "\\r";
        else std::cout << ch;
    }
    std::cout << '"';
}

std::vector<std::uint8_t> read_binary_file(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) throw std::runtime_error("cannot open file: " + path.string());
    const auto end = input.tellg();
    if (end < 0) throw std::runtime_error("cannot determine file size: " + path.string());
    const auto size = static_cast<std::uint64_t>(end);
    if (size > std::numeric_limits<std::size_t>::max()) throw std::runtime_error("file is too large: " + path.string());
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
    input.seekg(0);
    if (!bytes.empty() && !input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())))
        throw std::runtime_error("cannot read file: " + path.string());
    return bytes;
}

void write_ppm(const std::filesystem::path& path, std::uint32_t width, std::uint32_t height,
               std::span<const std::uint8_t> rgba) {
    const auto required = static_cast<std::uint64_t>(width) * height * 4;
    if (required != rgba.size()) throw std::runtime_error("RGBA pixel buffer has an unexpected size");
    std::ofstream output(path, std::ios::binary);
    if (!output) throw std::runtime_error("cannot create PPM file: " + path.string());
    output << "P6\n" << width << ' ' << height << "\n255\n";
    for (std::size_t i = 0; i < rgba.size(); i += 4) {
        output.put(static_cast<char>(rgba[i]));
        output.put(static_cast<char>(rgba[i + 1]));
        output.put(static_cast<char>(rgba[i + 2]));
    }
    if (!output) throw std::runtime_error("failed while writing PPM file: " + path.string());
}

libresource::texture::RgbaTexture load_vmt_base_texture(
    libresource::filesystem::GameFileSystem& filesystem, const std::string& vmt_path) {
    const auto vmt_bytes = filesystem.read(vmt_path);
    if (!vmt_bytes) throw std::runtime_error("VMT is missing: " + vmt_path);
    std::string source(vmt_bytes->begin(), vmt_bytes->end());
    if (const auto nul = source.find('\0'); nul != std::string::npos) source.resize(nul);
    const auto material = libresource::material::KeyValues::parse(source);
    auto base_texture = material.base_texture();
    if (base_texture.empty()) throw std::runtime_error("VMT has no $basetexture");
    std::replace(base_texture.begin(), base_texture.end(), '\\', '/');
    if (base_texture.starts_with("materials/")) base_texture.erase(0, 10);
    std::string lower = base_texture;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (lower.ends_with(".vtf")) base_texture.resize(base_texture.size() - 4);
    const auto vtf_path = "materials/" + base_texture + ".vtf";
    const auto vtf_bytes = filesystem.read(vtf_path);
    if (!vtf_bytes) throw std::runtime_error("VTF is missing: " + vtf_path);
    return libresource::texture::decode_vtf(*vtf_bytes);
}

#ifdef LIBRESOURCE_HAS_VULKAN_RENDERER
libresource::texture::RgbaTexture load_material_texture(
    libresource::filesystem::GameFileSystem& filesystem, const libresource::bsp::MaterialSlot& slot) {
    const auto fallback = [] { return libresource::texture::RgbaTexture{1, 1, 0, {255, 0, 255, 255}}; };
    if (slot.vmt_path.empty()) return fallback();
    try {
        const auto vmt_bytes = filesystem.read(slot.vmt_path);
        if (!vmt_bytes) throw std::runtime_error("VMT missing: " + slot.vmt_path);
        std::string source(vmt_bytes->begin(), vmt_bytes->end());
        if (const auto nul = source.find('\0'); nul != std::string::npos) source.resize(nul);
        const auto material = libresource::material::KeyValues::parse(source);
        auto base_texture = material.base_texture();
        if (base_texture.empty()) throw std::runtime_error("VMT has no $basetexture: " + slot.vmt_path);
        std::replace(base_texture.begin(), base_texture.end(), '\\', '/');
        if (base_texture.starts_with("materials/")) base_texture.erase(0, 10);
        std::string lower = base_texture;
        std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (lower.ends_with(".vtf")) base_texture.resize(base_texture.size() - 4);
        const auto texture_path = "materials/" + base_texture + ".vtf";
        const auto vtf_bytes = filesystem.read(texture_path);
        if (!vtf_bytes) throw std::runtime_error("VTF missing: " + texture_path);
        return libresource::texture::decode_vtf(*vtf_bytes);
    } catch (const std::exception& error) {
        std::cerr << "warning: " << slot.name << ": " << error.what() << " (using fallback)\n";
        return fallback();
    }
}
#endif

std::vector<libresource::model::PlacedModel> load_static_prop_models(
    libresource::filesystem::GameFileSystem& game_files,
    const std::vector<libresource::bsp::StaticPropInstance>& static_props) {
    std::unordered_map<std::string, std::shared_ptr<const libresource::model::StaticModel>> model_cache;
    std::unordered_set<std::string> failed_models;
    std::vector<libresource::model::PlacedModel> placed_models;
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
                auto loaded = std::make_shared<const libresource::model::StaticModel>(
                    libresource::model::load_static_model(*mdl_bytes, *vvd_bytes, *vtx_bytes,
                                                           static_cast<std::uint32_t>(prop.skin)));
                found = model_cache.emplace(model_key, std::move(loaded)).first;
            } catch (const std::exception& error) {
                failed_models.insert(model_key);
                std::cerr << "warning: skipping static prop " << prop.model_path << " (skin " << prop.skin << "): " << error.what() << '\n';
            }
        }
        if (found == model_cache.end()) continue;
        placed_models.push_back({std::filesystem::path(prop.model_path).stem().string(),
                                 prop.origin, prop.angles, found->second});
    }
    return placed_models;
}
}

int main(int argc, char** argv) {
    try {
        if (argc < 2) { usage(); return 2; }
        const std::string command = argv[1];
        if (command == "launch") {
            if (argc != 3) { usage(); return 2; }
            return libresource::app::launch_menu(argv[2]);
        }
        if (command == "vulkan-info") {
            if (argc != 2) { usage(); return 2; }
#ifdef LIBRESOURCE_HAS_VULKAN
            const libresource::render::VulkanContext context;
            const auto version = context.api_version();
            std::cout << "Vulkan device: " << context.device_name() << '\n'
                      << "Device API: " << VK_VERSION_MAJOR(version) << '.'
                      << VK_VERSION_MINOR(version) << '.' << VK_VERSION_PATCH(version) << '\n'
                      << "Graphics queue family: " << context.graphics_queue_family() << '\n';
#else
            std::cout << "LibreSource was built without Vulkan support. Install the Vulkan SDK/development package and reconfigure with LIBRESOURCE_ENABLE_VULKAN=ON.\n";
#endif
            return 0;
        }
        if (command == "bsp-pak-list") {
            if (argc != 3) { usage(); return 2; }
            const auto map = libresource::bsp::Map::open(argv[2]);
            const auto bytes = map.lump_bytes(40);
            if (bytes.empty()) { std::cout << "BSP pakfile is empty\n"; return 0; }
            const auto archive = libresource::bsp::PakFile::parse(bytes);
            for (const auto& entry : archive.entries()) std::cout << entry << '\n';
            std::cout << archive.entries().size() << " entries\n";
            return 0;
        }
        if (command == "bsp-pak-cat") {
            if (argc != 4) { usage(); return 2; }
            const auto map = libresource::bsp::Map::open(argv[2]);
            const auto archive = libresource::bsp::PakFile::parse(map.lump_bytes(40));
            const auto asset = archive.read(argv[3]);
            if (!asset) { std::cerr << "Asset not found in BSP pakfile: " << argv[3] << '\n'; return 1; }
            std::cout.write(reinterpret_cast<const char*>(asset->data()), static_cast<std::streamsize>(asset->size()));
            return std::cout ? 0 : 1;
        }
        if (command == "bsp-info") {
            if (argc != 3) { usage(); return 2; }
            const auto map = libresource::bsp::Map::open(argv[2]);
            std::cout << "Source BSP: " << map.file_path().string() << '\n'
                      << "Version: " << map.version() << "  Revision: " << map.revision() << '\n'
                      << "Entities: " << map.entities().size() << '\n'
                      << "Lumps:\n";
            for (std::size_t i = 0; i < map.lumps().size(); ++i) {
                const auto& lump = map.lumps()[i];
                if (lump.length == 0) continue;
                std::cout << "  " << i << ' ' << lump.name << ": " << lump.length << " bytes";
                if (lump.record_size != 0) {
                    std::cout << ", " << lump.record_count() << " records";
                    if (lump.trailing_bytes() != 0) std::cout << " + " << lump.trailing_bytes() << " trailing bytes";
                }
                if (lump.four_cc != 0) {
#ifdef LIBRESOURCE_HAS_LZMA
                    std::cout << " [Source LZMA compressed; decoded]";
#else
                    std::cout << " [Source LZMA compressed; install liblzma and rebuild to decode]";
#endif
                }
                std::cout << '\n';
            }
            const auto& world = map.entities().empty() ? libresource::bsp::Entity{} : map.entities().front();
            if (!map.entities().empty()) {
                std::cout << "World: " << world.value("classname");
                if (!world.value("message").empty()) std::cout << " — " << world.value("message");
                std::cout << '\n';
            }
            return 0;
        }
        if (command == "bsp-vis") {
            if (argc != 4) { usage(); return 2; }
            const auto parsed = std::stoul(argv[3]);
            if (parsed > std::numeric_limits<std::uint32_t>::max()) throw std::runtime_error("visibility cluster index is too large");
            const auto map = libresource::bsp::Map::open(argv[2]);
            const auto visibility = libresource::bsp::Visibility::parse(map.lump_bytes(4));
            const auto cluster = static_cast<std::uint32_t>(parsed);
            const auto visible = visibility.visible_clusters(cluster);
            std::cout << "PVS cluster " << cluster << ": " << visible.size() << '/' << visibility.cluster_count()
                      << " clusters visible\n  ";
            for (std::size_t i = 0; i < visible.size(); ++i) std::cout << (i == 0 ? "" : ", ") << visible[i];
            std::cout << '\n';
            return 0;
        }
        if (command == "vtf-convert") {
            if (argc != 4) { usage(); return 2; }
            const auto input = read_binary_file(argv[2]);
            const auto texture = libresource::texture::decode_vtf(input);
            write_ppm(argv[3], texture.width, texture.height, texture.pixels);
            std::cout << texture.width << 'x' << texture.height << ' ' << libresource::texture::vtf_format_name(texture.image_format)
                      << " -> " << argv[3] << '\n';
            return 0;
        }
        if (command == "material-preview") {
            if (argc != 5) { usage(); return 2; }
            libresource::filesystem::GameFileSystem filesystem;
            filesystem.mount_game_directory(argv[2]);
            const auto vmt_bytes = filesystem.read(argv[3]);
            if (!vmt_bytes) throw std::runtime_error("VMT not found in game data: " + std::string(argv[3]));
            std::string vmt_source(vmt_bytes->begin(), vmt_bytes->end());
            if (const auto nul = vmt_source.find('\0'); nul != std::string::npos) vmt_source.resize(nul);
            const auto material = libresource::material::KeyValues::parse(vmt_source);
            auto texture_name = material.base_texture();
            if (texture_name.empty()) throw std::runtime_error("VMT has no $basetexture property");
            std::replace(texture_name.begin(), texture_name.end(), '\\', '/');
            if (texture_name.starts_with("materials/")) texture_name.erase(0, 10);
            std::string lowercase_name = texture_name;
            std::transform(lowercase_name.begin(), lowercase_name.end(), lowercase_name.begin(),
                           [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
            if (lowercase_name.ends_with(".vtf")) texture_name.resize(texture_name.size() - 4);
            const auto vtf_path = "materials/" + texture_name + ".vtf";
            const auto vtf_bytes = filesystem.read(vtf_path);
            if (!vtf_bytes) throw std::runtime_error("base texture not found: " + vtf_path);
            const auto texture = libresource::texture::decode_vtf(*vtf_bytes);
            write_ppm(argv[4], texture.width, texture.height, texture.pixels);
            std::cout << material.shader_name() << " / " << material.base_texture() << " -> " << argv[4] << '\n';
            return 0;
        }
        if (command == "bsp-materials") {
            if (argc != 4) { usage(); return 2; }
            libresource::filesystem::GameFileSystem filesystem;
            filesystem.mount_game_directory(argv[2]);
            const auto map = libresource::bsp::Map::open(argv[3]);
            const auto materials = map.materials();
            std::cout << "BSP references " << materials.size() << " material(s):\n";
            for (const auto& reference : materials) {
                std::cout << "  " << reference.name << " - " << reference.face_count << " face(s)";
                const auto bytes = filesystem.read(reference.game_path);
                if (!bytes) { std::cout << " [missing " << reference.game_path << "]\n"; continue; }
                std::string source(bytes->begin(), bytes->end());
                if (const auto nul = source.find('\0'); nul != std::string::npos) source.resize(nul);
                try {
                    const auto document = libresource::material::KeyValues::parse(source);
                    std::cout << " | " << document.shader_name();
                    if (!document.base_texture().empty()) std::cout << " | base: " << document.base_texture();
                    std::cout << '\n';
                } catch (const std::exception& error) {
                    std::cout << " [invalid VMT: " << error.what() << "]\n";
                }
            }
            return 0;
        }
        if (command == "bsp-render") {
            if (argc != 5 && argc != 7 && argc != 9) { usage(); return 2; }
#ifndef LIBRESOURCE_HAS_VULKAN_RENDERER
            std::cerr << "Textured BSP Vulkan rendering requires the Vulkan SDK and glslc at configure time.\n";
            return 2;
#else
            const auto dimension = [](const char* text) {
                const auto parsed = std::stoul(text);
                if (parsed == 0 || parsed > 4096) throw std::runtime_error("render dimensions must be between 1 and 4096 pixels");
                return static_cast<std::uint32_t>(parsed);
            };
            const auto cluster_index = [](const char* text) {
                const auto parsed = std::stoul(text);
                if (parsed > std::numeric_limits<std::uint32_t>::max()) throw std::runtime_error("PVS cluster index is too large");
                return static_cast<std::uint32_t>(parsed);
            };
            std::uint32_t width = 1280, height = 720;
            std::optional<std::uint32_t> pvs_cluster;
            if (argc == 7) {
                if (std::string(argv[5]) == "--cluster") pvs_cluster = cluster_index(argv[6]);
                else { width = dimension(argv[5]); height = dimension(argv[6]); }
            } else if (argc == 9) {
                if (std::string(argv[7]) != "--cluster") { usage(); return 2; }
                width = dimension(argv[5]); height = dimension(argv[6]);
                pvs_cluster = cluster_index(argv[8]);
            }
            libresource::filesystem::GameFileSystem filesystem;
            filesystem.mount_game_directory(argv[2]);
            const auto map = libresource::bsp::Map::open(argv[3]);
            const auto mesh = libresource::bsp::build_triangle_mesh(map, pvs_cluster);
            std::vector<libresource::texture::RgbaTexture> texture_images;
            texture_images.reserve(mesh.materials.size());
            for (const auto& material : mesh.materials)
                texture_images.push_back(load_material_texture(filesystem, material));
            const libresource::render::VulkanContext context;
            const libresource::render::OffscreenRenderer renderer(context);
            const auto image = renderer.render(mesh, texture_images, width, height);
            write_ppm(argv[4], image.width, image.height, image.pixels);
            std::cout << "Rendered " << mesh.stats.triangles << " BSP triangles to " << argv[4] << '\n';
            return 0;
#endif
        }
        if (command == "bsp-render-scene") {
            if (argc != 5 && argc != 7 && argc != 9) { usage(); return 2; }
#ifndef LIBRESOURCE_HAS_VULKAN_RENDERER
            std::cerr << "Textured BSP/static-prop Vulkan rendering requires the Vulkan SDK and glslc at configure time.\n";
            return 2;
#else
            const auto dimension = [](const char* text) {
                const auto parsed = std::stoul(text);
                if (parsed == 0 || parsed > 4096) throw std::runtime_error("render dimensions must be between 1 and 4096 pixels");
                return static_cast<std::uint32_t>(parsed);
            };
            const auto cluster_index = [](const char* text) {
                const auto parsed = std::stoul(text);
                if (parsed > std::numeric_limits<std::uint32_t>::max()) throw std::runtime_error("PVS cluster index is too large");
                return static_cast<std::uint32_t>(parsed);
            };
            std::uint32_t width = 1280, height = 720;
            std::optional<std::uint32_t> pvs_cluster;
            if (argc == 7) {
                if (std::string(argv[5]) == "--cluster") pvs_cluster = cluster_index(argv[6]);
                else { width = dimension(argv[5]); height = dimension(argv[6]); }
            } else if (argc == 9) {
                if (std::string(argv[7]) != "--cluster") { usage(); return 2; }
                width = dimension(argv[5]); height = dimension(argv[6]);
                pvs_cluster = cluster_index(argv[8]);
            }
            libresource::filesystem::GameFileSystem game_files;
            game_files.mount_game_directory(argv[2]);
            const auto map = libresource::bsp::Map::open(argv[3]);
            const auto map_pakfile = map.lump_bytes(40);
            if (!map_pakfile.empty()) game_files.mount_bsp_pakfile(map_pakfile);
            auto mesh = libresource::bsp::build_triangle_mesh(map, pvs_cluster);
            const auto placed_models = load_static_prop_models(game_files, map.static_props(pvs_cluster));
            libresource::model::append_placed_models(mesh, placed_models);
            std::vector<libresource::texture::RgbaTexture> texture_images;
            texture_images.reserve(mesh.materials.size());
            for (const auto& material : mesh.materials) texture_images.push_back(load_material_texture(game_files, material));
            const libresource::render::VulkanContext context;
            const libresource::render::OffscreenRenderer renderer(context);
            const auto image = renderer.render(mesh, texture_images, width, height);
            write_ppm(argv[4], image.width, image.height, image.pixels);
            std::cout << "Rendered scene: " << mesh.stats.triangles << " triangles including "
                      << placed_models.size() << " static prop instances to " << argv[4] << '\n';
            return 0;
#endif
        }
        if (command == "bsp-obj") {
            if (argc != 4) { usage(); return 2; }
            const auto map = libresource::bsp::Map::open(argv[2]);
            const auto mesh = libresource::bsp::build_triangle_mesh(map);
            std::ofstream output(argv[3]);
            if (!output) throw std::runtime_error("cannot create OBJ file: " + std::string(argv[3]));
            output << "# LibreSource BSP mesh export: " << map.file_path().filename().string() << '\n'
                   << "o source_bsp\n" << std::setprecision(9);
            for (const auto& vertex : mesh.vertices)
                output << "v " << vertex.position[0] << ' ' << vertex.position[1] << ' ' << vertex.position[2] << '\n';
            for (const auto& face : mesh.faces) {
                output << "g texinfo_" << face.texinfo << '\n';
                const auto end = static_cast<std::size_t>(face.first_index) + face.index_count;
                for (std::size_t i = face.first_index; i + 2 < end; i += 3)
                    output << "f " << mesh.indices[i] + 1 << ' ' << mesh.indices[i + 1] + 1 << ' ' << mesh.indices[i + 2] + 1 << '\n';
            }
            if (!output) throw std::runtime_error("failed while writing OBJ file: " + std::string(argv[3]));
            std::cout << "Exported " << mesh.stats.triangles << " triangles from " << mesh.stats.rendered_faces
                      << " faces to " << argv[3] << '\n';
            return 0;
        }
        if (command == "model-obj") {
            if (argc != 6 && argc != 8) { usage(); return 2; }
            std::uint32_t skin = 0;
            if (argc == 8) {
                if (std::string(argv[6]) != "--skin") { usage(); return 2; }
                const auto parsed = std::stoul(argv[7]);
                if (parsed > std::numeric_limits<std::uint32_t>::max()) throw std::runtime_error("skin family index is too large");
                skin = static_cast<std::uint32_t>(parsed);
            }
            const auto model = libresource::model::load_static_model(argv[2], argv[3], argv[4], skin);
            libresource::model::write_obj(model, argv[5]);
            std::cout << "Exported " << model.triangles << " triangles from " << model.meshes.size()
                      << " meshes (" << model.body_parts << " body parts) to " << argv[5]
                      << " [LOD0 bind-pose preview; materials and skinning omitted]\n";
            return 0;
        }
        if (command == "bsp-scene-obj") {
            if (argc != 5 && argc != 7) { usage(); return 2; }
            std::optional<std::uint32_t> visibility_cluster;
            if (argc == 7) {
                if (std::string(argv[5]) != "--cluster") { usage(); return 2; }
                const auto parsed = std::stoul(argv[6]);
                if (parsed > std::numeric_limits<std::uint32_t>::max()) throw std::runtime_error("visibility cluster index is too large");
                visibility_cluster = static_cast<std::uint32_t>(parsed);
            }
            libresource::filesystem::GameFileSystem game_files;
            game_files.mount_game_directory(argv[2]);
            const auto map = libresource::bsp::Map::open(argv[3]);
            const auto map_pakfile = map.lump_bytes(40);
            if (!map_pakfile.empty()) game_files.mount_bsp_pakfile(map_pakfile);
            const auto world = libresource::bsp::build_triangle_mesh(map, visibility_cluster);
            const auto static_props = map.static_props(visibility_cluster);
            const auto placed_models = load_static_prop_models(game_files, static_props);
            std::set<std::string> material_paths;
            for (const auto& material : world.materials) if (!material.vmt_path.empty()) material_paths.insert(material.vmt_path);
            for (const auto& prop : placed_models)
                for (const auto& mesh : prop.model->meshes)
                    if (!mesh.material_vmt_path.empty()) material_paths.insert(mesh.material_vmt_path);
            const std::filesystem::path output_path(argv[4]);
            const auto texture_directory = output_path.parent_path() / (output_path.stem().string() + "_textures");
            std::unordered_map<std::string, std::string> diffuse_texture_files;
            std::size_t texture_index = 0;
            for (const auto& vmt_path : material_paths) {
                try {
                    const auto texture = load_vmt_base_texture(game_files, vmt_path);
                    std::filesystem::create_directories(texture_directory);
                    const auto filename = "texture_" + std::to_string(texture_index++) + ".ppm";
                    write_ppm(texture_directory / filename, texture.width, texture.height, texture.pixels);
                    diffuse_texture_files.emplace(vmt_path, (texture_directory.filename() / filename).generic_string());
                } catch (const std::exception& error) {
                    std::cerr << "warning: no diffuse texture for " << vmt_path << ": " << error.what() << '\n';
                }
            }
            libresource::model::write_scene_obj(world, placed_models, output_path, diffuse_texture_files);
            std::cout << "Exported BSP world and " << placed_models.size() << '/' << static_props.size()
                      << " static props to " << argv[4] << " (" << world.stats.triangles << " world triangles, "
                      << diffuse_texture_files.size() << " material textures)";
            if (visibility_cluster) std::cout << " [PVS cluster " << *visibility_cluster << ']';
            std::cout << '\n';
            return 0;
        }
        if (command == "bsp-entities") {
            if (argc != 3) { usage(); return 2; }
            const auto map = libresource::bsp::Map::open(argv[2]);
            for (std::size_t i = 0; i < map.entities().size(); ++i) {
                std::cout << "entity " << i << " {\n";
                std::map<std::string, std::string> sorted(map.entities()[i].properties.begin(), map.entities()[i].properties.end());
                for (const auto& [key, value] : sorted) {
                    std::cout << "  "; print_quoted(key); std::cout << ' '; print_quoted(value); std::cout << '\n';
                }
                std::cout << "}\n";
            }
            return 0;
        }
        if (command == "asset-cat") {
            if (argc != 4) { usage(); return 2; }
            libresource::filesystem::GameFileSystem filesystem;
            filesystem.mount_game_directory(argv[2]);
            const auto data = filesystem.read(argv[3]);
            if (!data) { std::cerr << "Asset not found in mounted game data: " << argv[3] << '\n'; return 1; }
            std::cout.write(reinterpret_cast<const char*>(data->data()), static_cast<std::streamsize>(data->size()));
            return std::cout ? 0 : 1;
        }
        if (argc < 3) { usage(); return 2; }
        if (command == "vpk-info") {
            if (argc != 3) { usage(); return 2; }
            const auto archive = libresource::vpk::Archive::open(argv[2]);
            const auto& info = archive.info();
            std::cout << "VPK version: " << info.version << "\n"
                      << "Files: " << info.entries.size() << "\n"
                      << "Tree bytes: " << info.tree_size << "\n"
                      << "Inline data bytes (declared): " << info.inline_data_size << "\n";
            for (const auto& entry : info.entries)
                std::cout << entry.path << " (" << entry.length + entry.preload_data.size() << " bytes)\n";
            return 0;
        }
        if (command == "vpk-cat") {
            if (argc != 4) { usage(); return 2; }
            const auto archive = libresource::vpk::Archive::open(argv[2]);
            const auto data = archive.read(argv[3]);
            if (!data) { std::cerr << "File not found in VPK: " << argv[3] << '\n'; return 1; }
            std::cout.write(reinterpret_cast<const char*>(data->data()), static_cast<std::streamsize>(data->size()));
            return std::cout ? 0 : 1;
        }
        if (command == "scan") {
            if (argc != 3) { usage(); return 2; }
            const std::filesystem::path root(argv[2]);
            if (!std::filesystem::is_directory(root)) throw std::runtime_error("not a directory: " + root.string());
            std::size_t count = 0;
            for (const auto& item : std::filesystem::recursive_directory_iterator(root)) {
                if (!item.is_regular_file()) continue;
                const auto filename = item.path().filename().string();
                if (!filename.ends_with("_dir.vpk")) continue;
                const auto archive = libresource::vpk::Archive::open(item.path());
                std::cout << item.path().lexically_relative(root).string() << " - "
                          << archive.info().entries.size() << " files, VPK v" << archive.info().version << '\n';
                ++count;
            }
            std::cout << "Found " << count << " directory archive(s).\n";
            return 0;
        }
        usage();
        return 2;
    } catch (const std::exception& error) {
        std::cerr << "libresource: " << error.what() << '\n';
        return 1;
    }
}
