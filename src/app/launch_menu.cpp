#include "libresource/app/launch_menu.hpp"

#include "libresource/audio/menu_audio.hpp"
#include "libresource/bsp/geometry.hpp"
#include "libresource/bsp/map.hpp"
#include "libresource/filesystem/game_filesystem.hpp"
#include "libresource/material/keyvalues.hpp"
#include "libresource/model/scene.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <span>
#include <system_error>
#include <unordered_set>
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
enum class Key { up, down, enter, back, quit, export_obj, other, option1, option2, option3, option4, option5 };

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
            return Key::other;
        }
        if (first == '\r') return Key::enter;
        if (first == 27) return Key::back;
        if (first == 'q' || first == 'Q') return Key::quit;
        if (first == 'e' || first == 'E') return Key::export_obj;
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
            if (second == '[') {
                if (poll(&descriptor, 1, 35) <= 0) return Key::back;
                const int arrow = read_byte();
                if (arrow == 'A') return Key::up;
                if (arrow == 'B') return Key::down;
            }
            return Key::back;
        }
        if (first == '\n' || first == '\r') return Key::enter;
        if (first == 'q' || first == 'Q') return Key::quit;
        if (first == 'e' || first == 'E') return Key::export_obj;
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

const libresource::material::KeyValue* find_key(
    const std::vector<libresource::material::KeyValue>& entries, std::string_view wanted) {
    for (const auto& entry : entries) {
        std::string key = entry.key;
        std::transform(key.begin(), key.end(), key.begin(),
                       [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        if (key == wanted) return &entry;
        if (entry.object) {
            if (const auto* found = find_key(entry.children, wanted)) return found;
        }
    }
    return nullptr;
}

std::vector<std::filesystem::path> resolve_game_search_paths(
    const std::filesystem::path& game_root, const libresource::filesystem::GameFileSystem& files) {
    const auto gameinfo = files.read("gameinfo.txt");
    if (!gameinfo) return {};
    const std::string source(gameinfo->begin(), gameinfo->end());
    const auto parsed = libresource::material::KeyValues::parse(source);
    const auto* search_paths = find_key(parsed.entries(), "searchpaths");
    if (!search_paths || !search_paths->object) return {};

    const auto install_root = game_root.parent_path();
    std::vector<std::filesystem::path> resolved;
    for (const auto& entry : search_paths->children) {
        std::string path_id = entry.key;
        std::transform(path_id.begin(), path_id.end(), path_id.begin(),
                       [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        if (entry.object || (path_id.find("game") == std::string::npos && path_id.find("mod") == std::string::npos))
            continue;

        auto value = entry.value;
        std::string lowercase = value;
        std::transform(lowercase.begin(), lowercase.end(), lowercase.begin(),
                       [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        std::filesystem::path base = install_root;
        constexpr std::string_view gameinfo_token = "|gameinfo_path|";
        constexpr std::string_view source_token = "|all_source_engine_paths|";
        if (lowercase.starts_with(gameinfo_token)) {
            value.erase(0, gameinfo_token.size());
            base = game_root;
        } else if (lowercase.starts_with(source_token)) {
            value.erase(0, source_token.size());
        } else if (lowercase.starts_with("|appid_")) {
            const auto token_end = value.find('|', 1);
            if (token_end == std::string::npos) continue;
            value.erase(0, token_end + 1);
        }
        std::filesystem::path candidate(value);
        if (candidate.is_relative()) candidate = base / candidate;

        const auto wildcard = candidate.string().find('*');
        if (wildcard != std::string::npos) {
            const auto wildcard_path = std::filesystem::path(candidate.string());
            const auto parent = wildcard_path.parent_path();
            std::error_code error;
            if (!std::filesystem::is_directory(parent, error) || error) continue;
            for (std::filesystem::directory_iterator item(parent, error), end; !error && item != end; item.increment(error)) {
                if (std::filesystem::is_directory(item->path(), error) && !error)
                    resolved.push_back(item->path());
                error.clear();
            }
            continue;
        }
        if (candidate.extension() == ".vpk") candidate = candidate.parent_path();
        std::error_code error;
        if (std::filesystem::is_directory(candidate, error) && !error) resolved.push_back(std::move(candidate));
    }
    return resolved;
}

void mount_game_search_paths(const std::filesystem::path& game_root,
                             libresource::filesystem::GameFileSystem& files) {
    std::unordered_set<std::string> mounted;
    std::error_code error;
    mounted.insert(std::filesystem::weakly_canonical(game_root, error).string());
    for (const auto& path : resolve_game_search_paths(game_root, files)) {
        error.clear();
        const auto canonical = std::filesystem::weakly_canonical(path, error);
        if (error || !mounted.insert(canonical.string()).second) continue;
        files.mount_game_directory(canonical);
    }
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
        try { static_props = map.static_props(); }
        catch (const std::exception& error) { static_props_error = error.what(); }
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
                  << "  triangles: " << mesh.stats.triangles << '\n';
        if (!message.empty()) std::cout << "World message: " << message << '\n';
        if (static_props_error.empty()) std::cout << "Static props: " << static_props.size() << '\n';
        else std::cout << "Static props: не удалось прочитать — " << static_props_error << '\n';
        std::cout << "\nE — экспортировать геометрию мира в OBJ   Q/Esc/Enter — назад\n" << std::flush;
        for (;;) {
            const auto key = read_key();
            if (key == Key::quit || key == Key::back || key == Key::enter) {
                play_back_sound(sounds, audio);
                return;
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
    const auto maps = files.find_files("maps", ".bsp", 512);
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
        std::cout << "\n↑/↓ — выбор   Enter — сведения о карте   Q/Esc — назад\n" << std::flush;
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
    try { mount_game_search_paths(*game_root, files); }
    catch (const std::exception& error) {
        std::cerr << "warning: could not mount all gameinfo search paths: " << error.what() << '\n';
    }
    std::string game_name = "Source game";
    if (const auto gameinfo = files.read("gameinfo.txt")) {
        const std::string text(gameinfo->begin(), gameinfo->end());
        try {
            const auto parsed = libresource::material::KeyValues::parse(text);
            find_game_name(parsed.entries(), game_name);
        } catch (...) {
        }
    }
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

} // namespace libresource::app
