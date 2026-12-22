#include "libresource/app/launch_menu.hpp"
#include "libresource/app/gui_launcher.hpp"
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
#ifdef LIBRESOURCE_HAS_SDL3_VIEWER
#include "libresource/app/sdl_viewer.hpp"
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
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
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {
class ProgressIndicator {
public:
    explicit ProgressIndicator(std::string label) : label_(std::move(label)), worker_([this] { run(); }) {}
    ~ProgressIndicator() {
        running_.store(false, std::memory_order_relaxed);
        if (worker_.joinable()) worker_.join();
        std::cout << '\r' << label_ << (complete_ ? " complete" : " stopped") << "                 \n" << std::flush;
    }
    void update(std::size_t current, std::size_t total) noexcept {
        current_.store(current, std::memory_order_relaxed);
        total_.store(total, std::memory_order_relaxed);
    }
    void mark_complete() noexcept { complete_ = true; }

private:
    void run() {
        constexpr char frames[] = {'|', '/', '-', '\\'};
        std::size_t frame = 0;
        while (running_.load(std::memory_order_relaxed)) {
            std::cout << '\r' << label_ << ' ' << frames[frame++ % 4] << ' '
                      << current_.load(std::memory_order_relaxed) << '/'
                      << total_.load(std::memory_order_relaxed) << "     " << std::flush;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }

    std::string label_;
    std::atomic<bool> running_{true};
    std::atomic<std::size_t> current_{};
    std::atomic<std::size_t> total_{};
    bool complete_{};
    std::thread worker_;
};

void usage() {
    std::cerr << "LibreSource developer tools\n"
              << "Usage:\n"
              << "  libresource launch <game-directory-or-install-root>\n"
              << "  libresource gui [game-directory-or-install-root]\n"
              << "  libresource scan <game-directory>\n"
              << "  libresource asset-cat <game-directory> <game-relative-path>\n"
              << "  libresource vpk-info <*_dir.vpk>\n"
              << "  libresource vpk-cat <*_dir.vpk> <game-relative-path>\n"
              << "  libresource bsp-info <map.bsp>\n"
              << "  libresource bsp-static-props <map.bsp> [--details [N]]\n"
              << "  libresource bsp-models <game-directory> <map.bsp>\n"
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
              << "  libresource bsp-view <game-directory> <map.bsp>\n"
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

}

int main(int argc, char** argv) {
    try {
        if (argc < 2) { usage(); return 2; }
        const std::string command = argv[1];
        if (command == "launch") {
            if (argc != 3) { usage(); return 2; }
            return libresource::app::launch_menu(argv[2]);
        }
        if (command == "launch-smoke") {
            if (argc != 3) { usage(); return 2; }
            return libresource::app::launch_menu_smoke(argv[2]);
        }
        if (command == "gui") {
            if (argc != 2 && argc != 3) { usage(); return 2; }
            return libresource::app::launch_gui(argc == 3 ? std::filesystem::path(argv[2]) : std::filesystem::path{});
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
            const auto spawn_points = map.player_spawn_points();
            std::cout << "Player spawn points: " << spawn_points.size() << '\n';
            for (std::size_t i = 0; i < spawn_points.size(); ++i) {
                const auto& spawn = spawn_points[i];
                std::cout << "  " << (i + 1) << ' ' << spawn.classname << " at ("
                          << spawn.origin[0] << ", " << spawn.origin[1] << ", " << spawn.origin[2]
                          << "), yaw " << spawn.yaw_degrees << " degrees\n";
            }
            std::cout << map.inspect_static_props().describe();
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
            const auto mesh = libresource::bsp::build_render_mesh(map, pvs_cluster);
            const auto texture_images = libresource::model::load_offscreen_materials(mesh, filesystem);
            const libresource::render::VulkanContext context;
            const libresource::render::OffscreenRenderer renderer(context);
            const auto image = renderer.render_scene(mesh, texture_images, width, height);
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
            auto mesh = libresource::bsp::build_render_mesh(map, pvs_cluster);
            auto props = map.static_props(pvs_cluster);
            props.insert(props.end(), mesh.entity_models.begin(), mesh.entity_models.end());
            const auto placed_models = libresource::model::load_static_prop_models(game_files, props);
            libresource::model::append_placed_models(mesh, placed_models, &map);
            const auto texture_images = libresource::model::load_offscreen_materials(mesh, game_files);
            const libresource::render::VulkanContext context;
            const libresource::render::OffscreenRenderer renderer(context);
            const auto image = renderer.render_scene(mesh, texture_images, width, height);
            write_ppm(argv[4], image.width, image.height, image.pixels);
            std::cout << "Rendered scene: " << mesh.stats.triangles << " triangles including "
                      << placed_models.size() << " static prop instances to " << argv[4] << '\n';
            return 0;
#endif
        }
        if (command == "bsp-view") {
            if (argc != 4) { usage(); return 2; }
#if !defined(LIBRESOURCE_HAS_VULKAN_RENDERER)
            std::cerr << "Interactive BSP viewing requires the Vulkan SDK and glslc at configure time.\n";
            return 2;
#elif !defined(LIBRESOURCE_HAS_SDL3_VIEWER)
            std::cerr << "Interactive BSP viewing requires SDL3 development files at configure time.\\n";
            return 2;
#else
            std::cout << "[1/5] Mounting game files...\n" << std::flush;
            libresource::filesystem::GameFileSystem game_files;
            game_files.mount_game_directory(argv[2]);
            std::cout << "[2/5] Reading BSP map...\n" << std::flush;
            auto map = std::make_shared<libresource::bsp::Map>(libresource::bsp::Map::open(argv[3]));
            const auto map_pakfile = map->lump_bytes(40);
            if (!map_pakfile.empty()) game_files.mount_bsp_pakfile(map_pakfile);
            std::cout << "[3/5] Building world geometry and loading models...\n" << std::flush;
            auto mesh = libresource::bsp::build_render_mesh(*map);
            const auto triangles_before_props = mesh.stats.triangles;
            libresource::bsp::StaticPropInspection static_prop_inspection;
            std::vector<libresource::bsp::StaticPropInstance> static_props;
            try {
                static_props = map->static_props(std::nullopt, &static_prop_inspection);
            } catch (const std::exception& error) {
                std::cerr << "[StaticProps] unavailable: " << error.what() << '\n';
            }
            std::cerr << static_prop_inspection.describe();
            static_props.insert(static_props.end(), mesh.entity_models.begin(), mesh.entity_models.end());
            libresource::model::StaticPropLoadStats model_stats;
            const auto placed_models = libresource::model::load_static_prop_models(
                game_files, static_props, {}, &model_stats);
            libresource::model::append_placed_models(mesh, placed_models, map.get());
            std::cerr << "[ModelScene] World triangles before props: " << triangles_before_props << '\n'
                      << "[ModelScene] World triangles after props: " << mesh.stats.triangles << '\n'
                      << "[ModelScene] Added prop triangles: " << (mesh.stats.triangles - triangles_before_props) << '\n';
            std::cout << "[4/5] Loading material textures...\n" << std::flush;
            libresource::model::SceneMaterialTextures texture_images;
            {
                ProgressIndicator progress("Decoding material textures");
                texture_images = libresource::model::load_scene_material_texture_sets(
                    mesh, game_files, [&progress](std::size_t current, std::size_t total) {
                        progress.update(current, total);
                    });
                progress.mark_complete();
            }
            std::cout << "[5/5] Initializing Vulkan realtime renderer...\n"
                      << "Controls: drag to orbit, wheel to zoom, P player mode, WASD move, Space jump, R reset, F5 toggle entity geometry, Esc closes.\n"
                      << std::flush;
            const auto title = std::filesystem::path(argv[3]).filename().string() + " — LibreSource viewer";
            return libresource::app::run_sdl_viewer(title, mesh, texture_images, std::move(map));
#endif
        }
        if (command == "bsp-static-props") {
            if (argc != 3 && argc != 4 && argc != 5) { usage(); return 2; }
            bool show_details = false;
            std::size_t detail_limit = 0; // with --details and no N: print every instance
            if (argc >= 4) {
                if (std::string(argv[3]) != "--details") { usage(); return 2; }
                show_details = true;
                if (argc == 5) {
                    const auto parsed = std::stoull(argv[4]);
                    detail_limit = static_cast<std::size_t>(parsed);
                }
            }
            const auto map = libresource::bsp::Map::open(argv[2]);
            libresource::bsp::StaticPropInspection inspection;
            std::vector<libresource::bsp::StaticPropInstance> props;
            std::string parse_failure;
            try {
                props = map.static_props(std::nullopt, &inspection);
            } catch (const std::exception& error) {
                parse_failure = error.what();
            }
            std::cout << inspection.describe();
            if (!parse_failure.empty()) {
                std::cout << "[StaticProps] Parse failed: " << parse_failure << '\n';
                return 1;
            }
            if (show_details) {
                const auto limit = detail_limit == 0 ? props.size() : std::min(props.size(), detail_limit);
                std::cout << "[StaticProps] Instances: " << props.size() << '\n';
                for (std::size_t i = 0; i < limit; ++i) {
                    const auto& prop = props[i];
                    std::cout << "  " << i << ' ' << prop.model_path << " origin=("
                              << prop.origin[0] << ", " << prop.origin[1] << ", " << prop.origin[2]
                              << ") angles=(" << prop.angles[0] << ", " << prop.angles[1]
                              << ", " << prop.angles[2] << ") skin=" << prop.skin << '\n';
                }
                if (limit < props.size())
                    std::cout << "  ... " << (props.size() - limit) << " more instance(s) not shown\n";
            }
            return 0;
        }
        if (command == "bsp-models") {
            if (argc != 4) { usage(); return 2; }
            libresource::filesystem::GameFileSystem game_files;
            game_files.mount_game_directory(argv[2]);
            const auto map = libresource::bsp::Map::open(argv[3]);
            const auto map_pakfile = map.lump_bytes(40);
            if (!map_pakfile.empty()) game_files.mount_bsp_pakfile(map_pakfile);
            libresource::bsp::StaticPropInspection inspection;
            std::vector<libresource::bsp::StaticPropInstance> static_props;
            try {
                static_props = map.static_props(std::nullopt, &inspection);
            } catch (const std::exception& error) {
                std::cout << inspection.describe();
                std::cout << "[StaticProps] Parse failed: " << error.what() << '\n';
                return 1;
            }
            std::cout << inspection.describe();
            auto mesh = libresource::bsp::build_triangle_mesh(map);
            libresource::model::StaticPropLoadStats stats;
            const auto placed = libresource::model::load_static_prop_models(
                game_files, static_props, {}, &stats);
            const auto before_vertices = mesh.vertices.size();
            const auto before_indices = mesh.indices.size();
            const auto before_materials = mesh.materials.size();
            const auto before_faces = mesh.faces.size();
            libresource::model::append_placed_models(mesh, placed);
            std::cout << "[ModelScene] World vertices=" << before_vertices << " indices=" << before_indices
                      << " triangles=" << before_indices / 3 << " materials=" << before_materials
                      << "\n[ModelScene] Added meshes=" << mesh.faces.size() - before_faces
                      << " vertices=" << mesh.vertices.size() - before_vertices
                      << " indices=" << mesh.indices.size() - before_indices
                      << " triangles=" << (mesh.indices.size() - before_indices) / 3
                      << " materials=" << mesh.materials.size() - before_materials << '\n';
            std::set<std::string> material_paths;
            for (const auto& slot : mesh.materials)
                if (!slot.vmt_path.empty()) material_paths.insert(slot.vmt_path);
            std::size_t present_materials = 0;
            std::vector<std::string> missing_materials;
            for (const auto& path : material_paths) {
                if (game_files.read(path)) ++present_materials;
                else missing_materials.push_back(path);
            }
            std::cout << "[ModelMaterials] Unique material VMTs referenced: " << material_paths.size()
                      << ", present: " << present_materials
                      << ", missing: " << missing_materials.size() << '\n';
            for (std::size_t i = 0; i < std::min(missing_materials.size(), std::size_t{10}); ++i)
                std::cout << "[ModelMaterials] missing: " << missing_materials[i] << '\n';
            if (missing_materials.size() > 10)
                std::cout << "[ModelMaterials] ... and " << (missing_materials.size() - 10)
                          << " more missing material(s)\n";
            // Full VMT/VTF decode pass over world + model materials; the
            // [ModelMaterials] summary is printed by the loader itself.
            (void)libresource::model::load_scene_material_texture_sets(mesh, game_files);
            std::cout << "[Models] Headless load: " << stats.placed_instances << '/'
                      << stats.instances_found << " instances placed ("
                      << stats.skipped_instances << " skipped), "
                      << stats.unique_models_loaded << " unique model(s) decoded, "
                      << stats.unique_models_failed << " failed, "
                      << mesh.materials.size() << " material slot(s), "
                      << mesh.stats.triangles << " triangles\n";
            return stats.unique_models_failed == 0 ? 0 : 1;
        }
        if (command == "bsp-obj") {
            if (argc != 4) { usage(); return 2; }
            const auto map = libresource::bsp::Map::open(argv[2]);
            const auto mesh = libresource::bsp::build_triangle_mesh(map);
            libresource::bsp::write_triangle_mesh_obj(mesh, argv[3]);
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
            const auto placed_models = libresource::model::load_static_prop_models(game_files, static_props);
            const std::filesystem::path output_path(argv[4]);
            const auto texture_count = libresource::model::export_textured_scene_obj(
                world, placed_models, game_files, output_path);
            std::cout << "Exported BSP world and " << placed_models.size() << '/' << static_props.size()
                      << " static props to " << argv[4] << " (" << world.stats.triangles << " world triangles, "
                      << texture_count << " material textures)";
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
                for (const auto& output : map.entities()[i].outputs) sorted.erase(output.first);
                for (const auto& [key, value] : sorted) {
                    std::cout << "  "; print_quoted(key); std::cout << ' '; print_quoted(value); std::cout << '\n';
                }
                for (const auto& [key, value] : map.entities()[i].outputs) {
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
