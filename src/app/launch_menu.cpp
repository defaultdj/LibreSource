#include "libresource/app/launch_menu.hpp"
#include "libresource/app/map_preview.hpp"

#include "libresource/audio/menu_audio.hpp"
#include "libresource/bsp/geometry.hpp"
#include "libresource/bsp/map.hpp"
#include "libresource/filesystem/game_filesystem.hpp"
#include "libresource/material/keyvalues.hpp"
#include "libresource/model/scene.hpp"
#ifdef LIBRESOURCE_HAS_VULKAN_RENDERER
#include "libresource/render/offscreen_renderer.hpp"
#endif

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <span>
#include <system_error>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <conio.h>
#include <io.h>
#else
#include <poll.h>
#include <termios.h>
#include <unistd.h>
#endif

namespace libresource::app {
namespace {
enum class Key { up, down, page_up, page_down, home, end, enter, back, quit, export_obj, preview, interactive_preview, other, option1, option2, option3, option4, option5 };

bool input_is_terminal() {
#ifdef _WIN32
    return _isatty(_fileno(stdin)) != 0;
#else
    return isatty(STDIN_FILENO) != 0;
#endif
}

void prepare_terminal() {
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
    HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD mode = 0;
    if (output != INVALID_HANDLE_VALUE && GetConsoleMode(output, &mode))
        SetConsoleMode(output, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
#endif
}

class ScopedBspPakfileMount {
public:
    explicit ScopedBspPakfileMount(libresource::filesystem::GameFileSystem& files) : files_(files) {}
    ~ScopedBspPakfileMount() { if (mounted_) files_.unmount_last_bsp_pakfile(); }
    void mount(std::span<const std::uint8_t> bytes) {
        if (bytes.empty()) return;
        files_.mount_bsp_pakfile(bytes);
        mounted_ = true;
    }
    ScopedBspPakfileMount(const ScopedBspPakfileMount&) = delete;
    ScopedBspPakfileMount& operator=(const ScopedBspPakfileMount&) = delete;
private:
    libresource::filesystem::GameFileSystem& files_;
    bool mounted_{};
};

class TerminalMode {
public:
    TerminalMode() {
#ifndef _WIN32
        if (!input_is_terminal()) return;
        if (tcgetattr(STDIN_FILENO, &original_) != 0) return;
        auto raw = original_;
        raw.c_lflag &= static_cast<tcflag_t>(~(ICANON | ECHO));
        raw.c_iflag &= static_cast<tcflag_t>(~(IXON | ICRNL));
        raw.c_cc[VMIN] = 1;
        raw.c_cc[VTIME] = 0;
        active_ = tcsetattr(STDIN_FILENO, TCSANOW, &raw) == 0;
#endif
    }
    ~TerminalMode() {
#ifndef _WIN32
        if (active_) tcsetattr(STDIN_FILENO, TCSANOW, &original_);
#endif
    }
private:
#ifndef _WIN32
    termios original_{};
    bool active_{};
#endif
};

Key read_key() {
#ifdef _WIN32
    if (input_is_terminal()) {
        const int first = _getch();
        if (first == 0 || first == 224) {
            const int arrow = _getch();
            if (arrow == 72) return Key::up;
            if (arrow == 80) return Key::down;
            if (arrow == 73) return Key::page_up;
            if (arrow == 81) return Key::page_down;
            if (arrow == 71) return Key::home;
            if (arrow == 79) return Key::end;
            return Key::other;
        }
        if (first == '\r') return Key::enter;
        if (first == 27) return Key::back;
        if (first == 'q' || first == 'Q') return Key::quit;
        if (first == 'e' || first == 'E') return Key::export_obj;
        if (first == 'r' || first == 'R') return Key::preview;
        if (first == 'v' || first == 'V') return Key::interactive_preview;
        if (first == 'w' || first == 'W') return Key::up;
        if (first == 's' || first == 'S') return Key::down;
        if (first == '1') return Key::option1;
        if (first == '2') return Key::option2;
        if (first == '3') return Key::option3;
        if (first == '4') return Key::option4;
        if (first == '5') return Key::option5;
        return Key::other;
    }
#else
    if (input_is_terminal()) {
        const auto read_byte = [] {
            unsigned char value = 0;
            return ::read(STDIN_FILENO, &value, 1) == 1 ? static_cast<int>(value) : -1;
        };
        const int first = read_byte();
        if (first == 27) {
            pollfd descriptor{STDIN_FILENO, POLLIN, 0};
            if (poll(&descriptor, 1, 35) <= 0) return Key::back;
            const int second = read_byte();
            if (second == '[' || second == 'O') {
                if (poll(&descriptor, 1, 35) <= 0) return Key::back;
                const int code = read_byte();
                if (code == 'A') return Key::up;
                if (code == 'B') return Key::down;
                if (code == 'H') return Key::home;
                if (code == 'F') return Key::end;
                if (second == '[' && (code == '5' || code == '6')) {
                    if (poll(&descriptor, 1, 35) <= 0) return Key::other;
                    if (read_byte() == '~') return code == '5' ? Key::page_up : Key::page_down;
                }
            }
            return Key::back;
        }
        if (first == '\n' || first == '\r') return Key::enter;
        if (first == 'q' || first == 'Q') return Key::quit;
        if (first == 'e' || first == 'E') return Key::export_obj;
        if (first == 'r' || first == 'R') return Key::preview;
        if (first == 'v' || first == 'V') return Key::interactive_preview;
        if (first == 'w' || first == 'W') return Key::up;
        if (first == 's' || first == 'S') return Key::down;
        if (first == '1') return Key::option1;
        if (first == '2') return Key::option2;
        if (first == '3') return Key::option3;
        if (first == '4') return Key::option4;
        if (first == '5') return Key::option5;
        return Key::other;
    }
#endif
    std::string line;
    if (!std::getline(std::cin, line)) return Key::quit;
    if (line.empty()) return Key::enter;
    if (line == "q" || line == "Q") return Key::quit;
    if (line == "e" || line == "E") return Key::export_obj;
    if (line == "r" || line == "R") return Key::preview;
    if (line == "v" || line == "V") return Key::interactive_preview;
    if (line == "pageup" || line == "PageUp") return Key::page_up;
    if (line == "pagedown" || line == "PageDown") return Key::page_down;
    if (line == "home" || line == "Home") return Key::home;
    if (line == "end" || line == "End") return Key::end;
    if (line == "w" || line == "W") return Key::up;
    if (line == "s" || line == "S") return Key::down;
    if (line == "1") return Key::option1;
    if (line == "2") return Key::option2;
    if (line == "3") return Key::option3;
    if (line == "4") return Key::option4;
    if (line == "5") return Key::option5;
    return Key::other;
}

std::optional<std::filesystem::path> find_game_directory(const std::filesystem::path& requested) {
    std::error_code error;
    const auto root = std::filesystem::canonical(requested, error);
    if (error || !std::filesystem::is_directory(root))
        throw std::runtime_error("game path is not a readable directory: " + requested.string());
    if (std::filesystem::is_regular_file(root / "gameinfo.txt", error) && !error) return root;
    error.clear();
    std::vector<std::filesystem::path> children;
    for (std::filesystem::directory_iterator item(root, error), end; !error && item != end; item.increment(error)) {
        if (item->is_directory(error) && !error) children.push_back(item->path());
        error.clear();
    }
    std::sort(children.begin(), children.end());
    // When an install root contains several Source games, prefer the base HL2
    // directory instead of whichever episode happens to sort first.
    for (const auto& child : children) {
        auto name = child.filename().string();
        std::transform(name.begin(), name.end(), name.begin(),
                       [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        if (name != "hl2") continue;
        error.clear();
        if (std::filesystem::is_regular_file(child / "gameinfo.txt", error) && !error) return child;
    }
    for (const auto& child : children) {
        error.clear();
        if (std::filesystem::is_regular_file(child / "gameinfo.txt", error) && !error) return child;
    }
    return std::nullopt;
}

void find_game_name(const std::vector<libresource::material::KeyValue>& entries, std::string& name) {
    for (const auto& entry : entries) {
        std::string key = entry.key;
        std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (!entry.object && (key == "game" || key == "title") && !entry.value.empty()) {
            name = entry.value;
            return;
        }
        if (entry.object) {
            find_game_name(entry.children, name);
            if (name != "Source game") return;
        }
    }
}

std::string load_game_name(libresource::filesystem::GameFileSystem& files) {
    std::string name = "Source game";
    if (const auto gameinfo = files.read("gameinfo.txt")) {
        const std::string text(gameinfo->begin(), gameinfo->end());
        try {
            const auto parsed = libresource::material::KeyValues::parse(text);
            find_game_name(parsed.entries(), name);
        } catch (...) {
        }
    }
    return name;
}

bool is_source_sample(const std::optional<std::vector<std::uint8_t>>& bytes) {
    return bytes && bytes->size() >= 12 && (*bytes)[0] == 'R' && (*bytes)[1] == 'I' &&
           (*bytes)[2] == 'F' && (*bytes)[3] == 'F' && (*bytes)[8] == 'W' &&
           (*bytes)[9] == 'A' && (*bytes)[10] == 'V' && (*bytes)[11] == 'E';
}

void play_back_sound(const std::array<std::optional<std::vector<std::uint8_t>>, 3>& sounds,
                     libresource::audio::MenuAudio& audio) {
    if (!sounds[2] || !audio.play_wave(*sounds[2]))
        audio.play_cue(libresource::audio::MenuCue::back);
}

void clear_screen() {
    if (input_is_terminal()) std::cout << "\033[2J\033[H";
}

void pause_for_key() {
    std::cout << "\nНажмите любую клавишу, чтобы вернуться в меню..." << std::flush;
    (void)read_key();
}

#ifdef LIBRESOURCE_HAS_VULKAN_RENDERER
void write_preview_ppm(const std::filesystem::path& path, const libresource::render::RgbaImage& image) {
    const auto expected = static_cast<std::uint64_t>(image.width) * image.height * 4;
    if (image.width == 0 || image.height == 0 || expected != image.pixels.size())
        throw std::runtime_error("renderer returned an invalid image buffer");
    std::ofstream output(path, std::ios::binary);
    if (!output) throw std::runtime_error("cannot create preview image: " + path.string());
    output << "P6\n" << image.width << ' ' << image.height << "\n255\n";
    for (std::size_t i = 0; i < image.pixels.size(); i += 4) {
        output.put(static_cast<char>(image.pixels[i]));
        output.put(static_cast<char>(image.pixels[i + 1]));
        output.put(static_cast<char>(image.pixels[i + 2]));
    }
    if (!output) throw std::runtime_error("failed while writing preview image: " + path.string());
}

libresource::render::RgbaImage compose_four_views(
    const std::array<libresource::render::RgbaImage, 4>& views) {
    const auto width = views[0].width, height = views[0].height;
    if (width == 0 || height == 0 || width > 4096 || height > 4096)
        throw std::runtime_error("invalid render dimensions for view sheet");
    for (const auto& view : views) {
        const auto expected = static_cast<std::uint64_t>(width) * height * 4;
        if (view.width != width || view.height != height || view.pixels.size() != expected)
            throw std::runtime_error("four-view sheet requires equally-sized valid images");
    }
    libresource::render::RgbaImage sheet{width * 2, height * 2,
        std::vector<std::uint8_t>(static_cast<std::size_t>(width) * height * 16)};
    for (std::size_t view_index = 0; view_index < views.size(); ++view_index) {
        const auto x_offset = (view_index % 2) * width * 4;
        const auto y_offset = (view_index / 2) * height;
        for (std::uint32_t row = 0; row < height; ++row) {
            const auto source_offset = static_cast<std::size_t>(row) * width * 4;
            const auto destination_offset = (y_offset + row) * width * 2 * 4 + x_offset;
            std::copy_n(views[view_index].pixels.begin() + static_cast<std::ptrdiff_t>(source_offset),
                        static_cast<std::size_t>(width) * 4,
                        sheet.pixels.begin() + static_cast<std::ptrdiff_t>(destination_offset));
        }
    }
    return sheet;
}
#endif

void render_map_preview(const libresource::bsp::Map& map,
                        libresource::filesystem::GameFileSystem& files,
                        const std::vector<libresource::bsp::StaticPropInstance>& static_props,
                        const std::string& static_props_error,
                        const std::filesystem::path& output_path) {
#ifndef LIBRESOURCE_HAS_VULKAN_RENDERER
    (void)map; (void)files; (void)static_props; (void)static_props_error; (void)output_path;
    throw std::runtime_error("render preview requires the Vulkan SDK and glslc at build time");
#else
    constexpr std::uint32_t width = 960;
    constexpr std::uint32_t height = 540;
    std::cout << "\nПодготавливаю геометрию и ресурсы карты...\n" << std::flush;
    const auto map_pakfile = map.lump_bytes(40);
    ScopedBspPakfileMount pakfile_mount(files);
    pakfile_mount.mount(map_pakfile);
    auto mesh = libresource::bsp::build_triangle_mesh(map);
    std::vector<libresource::model::PlacedModel> placed_models;
    if (static_props_error.empty())
        placed_models = libresource::model::load_static_prop_models(files, static_props);
    else
        std::cerr << "warning: static props omitted from preview: " << static_props_error << '\n';
    libresource::model::append_placed_models(mesh, placed_models);
    const auto textures = libresource::model::load_scene_material_texture_sets(mesh, files);
    std::cout << "Ресурсы готовы; создаю Vulkan renderer...\n" << std::flush;
    const libresource::render::VulkanContext context;
    const libresource::render::OffscreenRenderer renderer(context);
    constexpr std::array<float, 4> yaws{45.0F, 135.0F, 225.0F, 315.0F};
    std::array<libresource::render::RgbaImage, 4> views;
    for (std::size_t i = 0; i < views.size(); ++i) {
        std::cout << "[" << i + 1 << "/5] Рендер ракурса " << i + 1 << "/4...\n" << std::flush;
        views[i] = renderer.render(mesh, textures.base, textures.secondary, textures.alpha_test,
                                   textures.alpha_test_reference, textures.translucent, width, height, true, yaws[i]);
    }
    std::cout << "[5/5] Рендер albedo-диагностики...\n" << std::flush;
    const auto albedo_image = renderer.render(mesh, textures.base, textures.secondary, textures.alpha_test,
                                               textures.alpha_test_reference, textures.translucent, width, height, false, yaws[0]);
    const auto view_sheet = compose_four_views(views);
    auto albedo_path = output_path;
    albedo_path.replace_filename(output_path.stem().string() + "_albedo" + output_path.extension().string());
    auto views_path = output_path;
    views_path.replace_filename(output_path.stem().string() + "_views" + output_path.extension().string());
    std::filesystem::create_directories(output_path.parent_path());
    write_preview_ppm(output_path, views[0]);
    write_preview_ppm(albedo_path, albedo_image);
    write_preview_ppm(views_path, view_sheet);
    std::cout << "\nAlbedo-only diagnostic: " << albedo_path.string()
              << "\n2x2 sheet: top-left yaw 45°, top-right 135°, bottom-left 225°, bottom-right 315°: "
              << views_path.string() << '\n';
#endif
}

void show_installation(const std::filesystem::path& game_root,
                       const libresource::filesystem::GameFileSystem& files,
                       const std::array<std::optional<std::vector<std::uint8_t>>, 3>& sounds,
                       const libresource::audio::MenuAudio& audio) {
    clear_screen();
    std::cout << "УСТАНОВКА ИГРЫ\n\n"
              << "Папка игры: " << game_root.string() << '\n'
              << "VPK-архивов смонтировано: " << [&files] {
                     std::size_t count = 0;
                     for (const auto& mount : files.mounts()) count += mount.vpk_archives;
                     return count;
                 }() << '\n'
              << "gameinfo.txt: найден\n"
              << "Звуковые WAV из игры:\n";
    constexpr std::array<std::string_view, 3> paths{
        "sound/ui/buttonrollover.wav", "sound/ui/buttonclick.wav", "sound/ui/buttonclickrelease.wav"};
    for (std::size_t i = 0; i < paths.size(); ++i)
        std::cout << "  " << paths[i] << (is_source_sample(sounds[i]) ? " [найден]" : " [не найден; будет синтезирован короткий UI-звук]") << '\n';
    std::cout << "\nВывод звука: " << (audio.output_available() ? "готов" : audio.output_error()) << '\n';
    pause_for_key();
}

void show_sound_test(const std::array<std::optional<std::vector<std::uint8_t>>, 3>& sounds,
                     libresource::audio::MenuAudio& audio) {
    clear_screen();
    std::cout << "ЗВУКИ МЕНЮ\n\n";
    constexpr std::array<std::string_view, 3> names{"Навигация", "Подтверждение", "Назад"};
    for (std::size_t i = 0; i < names.size(); ++i) {
        std::cout << "  " << (i + 1) << ". " << names[i] << " — нажмите клавишу " << (i + 1) << '\n';
    }
    std::cout << "  Q. Вернуться\n\n";
    if (!audio.output_available()) std::cout << "Устройство вывода недоступно: " << audio.output_error() << '\n';
    std::cout << std::flush;
    for (;;) {
        const auto key = read_key();
        if (key == Key::quit || key == Key::back) {
            play_back_sound(sounds, audio);
            return;
        }
        int sample_index = -1;
        if (key == Key::option1) sample_index = 0;
        else if (key == Key::option2) sample_index = 1;
        else if (key == Key::option3) sample_index = 2;
        if (sample_index < 0) continue;
        const auto cue = sample_index == 0 ? libresource::audio::MenuCue::navigate :
                         sample_index == 1 ? libresource::audio::MenuCue::confirm : libresource::audio::MenuCue::back;
        if (sounds[static_cast<std::size_t>(sample_index)] &&
            audio.play_wave(*sounds[static_cast<std::size_t>(sample_index)]))
            std::cout << "\rВоспроизвожу WAV игры: " << names[static_cast<std::size_t>(sample_index)] << "          " << std::flush;
        else {
            audio.play_cue(cue);
            std::cout << "\rВоспроизвожу UI-сигнал: " << names[static_cast<std::size_t>(sample_index)] << "              " << std::flush;
        }
    }
}

void inspect_map(libresource::filesystem::GameFileSystem& files, const std::string& game_path,
                 const std::array<std::optional<std::vector<std::uint8_t>>, 3>& sounds,
                 libresource::audio::MenuAudio& audio) {
    clear_screen();
    std::cout << "ОБЗОР КАРТЫ\n\nФайл: " << game_path << '\n';
    try {
        auto bytes = files.read(game_path);
        if (!bytes) throw std::runtime_error("файл карты не найден в игровых данных");
        const auto byte_size = bytes->size();
        const auto map = libresource::bsp::Map::from_bytes(std::move(*bytes), game_path);
        const auto mesh = libresource::bsp::build_triangle_mesh(map);
        std::vector<libresource::bsp::StaticPropInstance> static_props;
        std::string static_props_error;
        libresource::bsp::StaticPropInspection static_prop_inspection;
        try { static_props = map.static_props(std::nullopt, &static_prop_inspection); }
        catch (const std::exception& error) { static_props_error = error.what(); }
        std::cerr << static_prop_inspection.describe();
        std::string message;
        for (const auto& entity : map.entities()) {
            if (entity.value("classname") == "worldspawn") {
                message = entity.value("message");
                break;
            }
        }
        std::cout << "BSP version: " << map.version() << "  revision: " << map.revision() << '\n'
                  << "Размер: " << byte_size << " байт\n"
                  << "Сущностей: " << map.entities().size() << "  материалов: " << map.materials().size() << '\n'
                  << "BSP faces: " << map.lumps()[7].record_count()
                  << "  отрисовываемых faces: " << mesh.stats.rendered_faces
                  << "  triangles: " << mesh.stats.triangles
                  << "  displacement faces: " << mesh.stats.displacement_faces << '\n';
        if (!message.empty()) std::cout << "World message: " << message << '\n';
        if (static_props_error.empty()) std::cout << "Static props: " << static_props.size() << '\n';
        else std::cout << "Static props: не удалось прочитать — " << static_props_error << '\n';
        std::cout << "\nE — экспортировать геометрию мира в OBJ   R — render multi-angle previews   Q/Esc/Enter — назад\n" << std::flush;
        for (;;) {
            const auto key = read_key();
            if (key == Key::quit || key == Key::back || key == Key::enter) {
                play_back_sound(sounds, audio);
                return;
            }
            if (key == Key::preview) {
                std::cout << "\nR нажата — запрос принят, запускаю генерацию предпросмотра.\n" << std::flush;
                const auto preview_directory = std::filesystem::current_path() / "libresource-previews";
                const auto preview_path = preview_directory /
                    (std::filesystem::path(game_path).stem().string() + "_preview.ppm");
                try {
                    render_map_preview(map, files, static_props, static_props_error, preview_path);
                    if (sounds[1] && audio.play_wave(*sounds[1])) {}
                    else audio.play_cue(libresource::audio::MenuCue::confirm);
                    std::cout << "\nПредпросмотр записан в файл:\n  " << preview_path.string() << '\n';
                } catch (const std::exception& error) {
                    std::cerr << "\nНе удалось отрисовать карту: " << error.what() << '\n';
                }
                pause_for_key();
                continue;
            }
            if (key != Key::export_obj) continue;
            const auto filename = std::filesystem::path(game_path).stem().string() + "_scene.obj";
            const auto output_directory = std::filesystem::current_path() / "libresource-previews";
            std::filesystem::create_directories(output_directory);
            const auto output_path = output_directory / filename;
            const auto map_pakfile = map.lump_bytes(40);
            std::vector<libresource::model::PlacedModel> placed_models;
            std::size_t texture_count = 0;
            {
                ScopedBspPakfileMount pakfile_mount(files);
                try { pakfile_mount.mount(map_pakfile); }
                catch (const std::exception& error) {
                    std::cerr << "warning: cannot mount map pakfile while exporting scene assets: " << error.what() << '\n';
                }
                if (static_props_error.empty())
                    placed_models = libresource::model::load_static_prop_models(files, static_props);
                else std::cerr << "warning: static props omitted: " << static_props_error << '\n';
                texture_count = libresource::model::export_textured_scene_obj(mesh, placed_models, files, output_path);
            }
            audio.play_cue(libresource::audio::MenuCue::confirm);
            auto material_path = output_path;
            material_path.replace_extension(".mtl");
            std::cout << "\nЭкспортированы " << mesh.stats.triangles << " world triangles и "
                      << placed_models.size() << '/' << static_props.size() << " prop instances:\n  "
                      << output_path.string() << "\n  " << material_path.string()
                      << "\nVTF textures exported to PPM: " << texture_count
                      << " (материалы без доступных текстур остаются незатекстурированными).\n" << std::flush;
            pause_for_key();
            return;
        }
    } catch (const std::exception& error) {
        std::cout << "\nНе удалось обработать карту: " << error.what() << '\n';
        pause_for_key();
    }
}

void show_map_browser(libresource::filesystem::GameFileSystem& files,
                      libresource::audio::MenuAudio& audio,
                      const std::array<std::optional<std::vector<std::uint8_t>>, 3>& sounds) {
    const auto maps = files.find_files("maps", ".bsp", std::numeric_limits<std::size_t>::max());
    if (maps.empty()) {
        clear_screen();
        std::cout << "КАРТЫ\n\nВ смонтированной игре не найдено файлов maps/*.bsp.\n"
                  << "Проверьте, что указана папка игры с gameinfo.txt.\n";
        pause_for_key();
        return;
    }
    std::size_t selected = 0;
    for (;;) {
        clear_screen();
        std::cout << "КАРТЫ ИЗ УСТАНОВКИ  (" << maps.size() << ")\n\n";
        const auto first = selected > 7 ? selected - 7 : 0;
        const auto last = std::min(maps.size(), first + 15);
        for (std::size_t i = first; i < last; ++i) {
            const auto name = std::filesystem::path(maps[i]).filename().string();
            std::cout << (i == selected ? "  > " : "    ") << name << '\n';
        }
        std::cout << "\n↑/↓ — выбор   PgUp/PgDn — листать   Home/End — начало/конец\n"
                  << "V — предпросмотр   Enter — сведения   Q/Esc — назад\n" << std::flush;
        const auto key = read_key();
        if (key == Key::quit || key == Key::back) {
            play_back_sound(sounds, audio);
            return;
        }
        if (key == Key::up && selected > 0) {
            selected--;
            if (sounds[0] && audio.play_wave(*sounds[0])) {}
            else audio.play_cue(libresource::audio::MenuCue::navigate);
        } else if (key == Key::down && selected + 1 < maps.size()) {
            selected++;
            if (sounds[0] && audio.play_wave(*sounds[0])) {}
            else audio.play_cue(libresource::audio::MenuCue::navigate);
        } else if (key == Key::page_up || key == Key::page_down || key == Key::home || key == Key::end) {
            if (key == Key::page_up) selected = selected > 15 ? selected - 15 : 0;
            else if (key == Key::page_down)
                selected += maps.size() - selected > 15 ? 15 : maps.size() - selected - 1;
            else selected = key == Key::home ? 0 : maps.size() - 1;
            if (sounds[0] && audio.play_wave(*sounds[0])) {}
            else audio.play_cue(libresource::audio::MenuCue::navigate);
        } else if (key == Key::interactive_preview) {
            if (sounds[1] && audio.play_wave(*sounds[1])) {}
            else audio.play_cue(libresource::audio::MenuCue::confirm);
            try {
                (void)open_map_preview(files, maps[selected], [](const MapPreviewProgress& progress) {
                    const char* phase = "Подготовка карты";
                    switch (progress.stage) {
                    case MapPreviewLoadStage::reading_map: phase = "Чтение BSP"; break;
                    case MapPreviewLoadStage::preparing_collision: phase = "Подготовка столкновений"; break;
                    case MapPreviewLoadStage::building_geometry: phase = "Построение геометрии"; break;
                    case MapPreviewLoadStage::loading_static_props: phase = "Загрузка static props"; break;
                    case MapPreviewLoadStage::loading_materials: phase = "Загрузка материалов"; break;
                    case MapPreviewLoadStage::ready: phase = "Сцена готова"; break;
                    }
                    std::cout << '\r' << phase;
                    if (progress.total != 0)
                        std::cout << " " << progress.completed << '/' << progress.total;
                    std::cout << "                         " << std::flush;
                });
                std::cout << '\n';
                play_back_sound(sounds, audio);
            } catch (const std::exception& error) {
                clear_screen();
                std::cout << "Не удалось открыть предпросмотр карты " << maps[selected] << ":\n"
                          << error.what() << '\n';
                pause_for_key();
            }
        } else if (key == Key::enter) {
            if (sounds[1] && audio.play_wave(*sounds[1])) {}
            else audio.play_cue(libresource::audio::MenuCue::confirm);
            inspect_map(files, maps[selected], sounds, audio);
        }
    }
}

void show_tools() {
    clear_screen();
    std::cout << "РЕЖИМ ИССЛЕДОВАНИЯ\n\n"
              << "Эта сборка пока открывает стартовое меню, а не запускает оригинальную игру.\n"
              << "Для проверки карты доступны CLI-инструменты:\n\n"
              << "  libresource bsp-info <map.bsp>\n"
              << "  libresource bsp-scene-obj <game-dir> <map.bsp> <scene.obj>\n"
              << "  libresource bsp-render-scene <game-dir> <map.bsp> <scene.ppm> [width height]\n\n"
              << "Рендер PPM требует сборки с Vulkan SDK и glslc.\n";
    pause_for_key();
}

void draw_menu(std::size_t selected, const std::string& game_name, bool terminal,
               const libresource::audio::MenuAudio& audio) {
    clear_screen();
    std::cout << "LIBRESOURCE  /  SOURCE COMPATIBILITY PREVIEW\n"
              << "══════════════════════════════════════════════\n"
              << "Игра: " << game_name << '\n'
              << "Аудио: " << (audio.output_available() ? "готово" : audio.output_error()) << "\n\n";
    constexpr std::array<std::string_view, 5> options{
        "Проверить установку и контент", "Просмотреть карты", "Прослушать звуки меню",
        "Инструменты и статус проекта", "Выход"};
    for (std::size_t i = 0; i < options.size(); ++i) {
        if (terminal) std::cout << "  " << (i == selected ? "\033[96m> " : "  ") << (i + 1) << ". " << options[i]
                                << (i == selected ? "\033[0m" : "") << '\n';
        else std::cout << (i == selected ? " > " : "   ") << (i + 1) << ". " << options[i] << '\n';
    }
    std::cout << "\n↑/↓ или W/S — выбор    Enter — открыть    Q/Esc — выход\n"
              << "Можно просматривать BSP-данные; запуск карты пока не реализован.\n" << std::flush;
}
} // namespace

int launch_menu(const std::filesystem::path& requested_path) {
    prepare_terminal();
    const auto game_root = find_game_directory(requested_path);
    if (!game_root) {
        throw std::runtime_error("gameinfo.txt не найден. Укажите папку игры (например, .../Half-Life 2/hl2) "
                                 "или её родительскую папку (например, .../Half-Life 2).");
    }
    libresource::filesystem::GameFileSystem files;
    files.mount_game_directory(*game_root);
    const std::string game_name = load_game_name(files);
    constexpr std::array<std::string_view, 3> sound_paths{
        "sound/ui/buttonrollover.wav", "sound/ui/buttonclick.wav", "sound/ui/buttonclickrelease.wav"};
    std::array<std::optional<std::vector<std::uint8_t>>, sound_paths.size()> sounds;
    for (std::size_t i = 0; i < sound_paths.size(); ++i) {
        try { sounds[i] = files.read(sound_paths[i]); } catch (...) {}
    }

    libresource::audio::MenuAudio audio;
    const bool terminal = input_is_terminal();
    std::size_t selected = 0;
    audio.play_cue(libresource::audio::MenuCue::confirm);
    TerminalMode terminal_mode;
    for (;;) {
        draw_menu(selected, game_name, terminal, audio);
        const auto key = read_key();
        if (key == Key::up || key == Key::down) {
            selected = key == Key::up ? (selected + 4) % 5 : (selected + 1) % 5;
            if (sounds[0] && audio.play_wave(*sounds[0])) {}
            else audio.play_cue(libresource::audio::MenuCue::navigate);
            continue;
        }
        if (key == Key::quit || key == Key::back) {
            play_back_sound(sounds, audio);
            return 0;
        }
        if (key == Key::option1 || key == Key::option2 || key == Key::option3 || key == Key::option4 || key == Key::option5) {
            selected = key == Key::option1 ? 0 : key == Key::option2 ? 1 : key == Key::option3 ? 2 :
                       key == Key::option4 ? 3 : 4;
        } else if (key != Key::enter) {
            continue;
        }
        if (sounds[1] && audio.play_wave(*sounds[1])) {}
        else audio.play_cue(libresource::audio::MenuCue::confirm);
        if (selected == 0) show_installation(*game_root, files, sounds, audio);
        else if (selected == 1) show_map_browser(files, audio, sounds);
        else if (selected == 2) show_sound_test(sounds, audio);
        else if (selected == 3) show_tools();
        else return 0;
    }
}

int launch_menu_smoke(const std::filesystem::path& requested_path) {
    const auto game_root = find_game_directory(requested_path);
    if (!game_root)
        throw std::runtime_error("gameinfo.txt was not found in the requested game directory");
    libresource::filesystem::GameFileSystem files;
    files.mount_game_directory(*game_root);
    const auto game_name = load_game_name(files);
    std::cout << "Launch menu initialized for " << game_name << '\n';
    return 0;
}

} // namespace libresource::app
