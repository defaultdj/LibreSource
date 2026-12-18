#include "libresource/app/launch_menu.hpp"

#include "libresource/audio/menu_audio.hpp"
#include "libresource/filesystem/game_filesystem.hpp"
#include "libresource/material/keyvalues.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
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
enum class Key { up, down, enter, back, quit, other, option1, option2, option3, option4 };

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
        if (first == 'w' || first == 'W') return Key::up;
        if (first == 's' || first == 'S') return Key::down;
        if (first == '1') return Key::option1;
        if (first == '2') return Key::option2;
        if (first == '3') return Key::option3;
        if (first == '4') return Key::option4;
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
        if (first == 'w' || first == 'W') return Key::up;
        if (first == 's' || first == 'S') return Key::down;
        if (first == '1') return Key::option1;
        if (first == '2') return Key::option2;
        if (first == '3') return Key::option3;
        if (first == '4') return Key::option4;
        return Key::other;
    }
#endif
    std::string line;
    if (!std::getline(std::cin, line)) return Key::quit;
    if (line.empty()) return Key::enter;
    if (line == "q" || line == "Q") return Key::quit;
    if (line == "w" || line == "W") return Key::up;
    if (line == "s" || line == "S") return Key::down;
    if (line == "1") return Key::option1;
    if (line == "2") return Key::option2;
    if (line == "3") return Key::option3;
    if (line == "4") return Key::option4;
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

bool is_source_sample(const std::optional<std::vector<std::uint8_t>>& bytes) {
    return bytes && bytes->size() >= 12 && (*bytes)[0] == 'R' && (*bytes)[1] == 'I' &&
           (*bytes)[2] == 'F' && (*bytes)[3] == 'F' && (*bytes)[8] == 'W' &&
           (*bytes)[9] == 'A' && (*bytes)[10] == 'V' && (*bytes)[11] == 'E';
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
              << "VPK-архивов смонтировано: " << (files.mounts().empty() ? 0 : files.mounts().front().vpk_archives) << '\n'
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
            audio.play_cue(libresource::audio::MenuCue::back);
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
    constexpr std::array<std::string_view, 4> options{
        "Проверить установку и контент", "Прослушать звуки меню", "Инструменты и статус проекта", "Выход"};
    for (std::size_t i = 0; i < options.size(); ++i) {
        if (terminal) std::cout << (i == selected ? "  \033[96m> " : "    ") << options[i]
                                << (i == selected ? "\033[0m" : "") << '\n';
        else std::cout << (i == selected ? " > " : "   ") << (i + 1) << ". " << options[i] << '\n';
    }
    std::cout << "\n↑/↓ или W/S — выбор    Enter — открыть    Q/Esc — выход\n"
              << "Первая версия: меню и UI-звуки; запуск игровых карт появится позже.\n" << std::flush;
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
            selected = key == Key::up ? (selected + 3) % 4 : (selected + 1) % 4;
            if (sounds[0] && audio.play_wave(*sounds[0])) {}
            else audio.play_cue(libresource::audio::MenuCue::navigate);
            continue;
        }
        if (key == Key::quit || key == Key::back) {
            audio.play_cue(libresource::audio::MenuCue::back);
            return 0;
        }
        if (key == Key::option1 || key == Key::option2 || key == Key::option3 || key == Key::option4) {
            selected = key == Key::option1 ? 0 : key == Key::option2 ? 1 : key == Key::option3 ? 2 : 3;
        } else if (key != Key::enter) {
            continue;
        }
        if (sounds[1] && audio.play_wave(*sounds[1])) {}
        else audio.play_cue(libresource::audio::MenuCue::confirm);
        if (selected == 0) show_installation(*game_root, files, sounds, audio);
        else if (selected == 1) show_sound_test(sounds, audio);
        else if (selected == 2) show_tools();
        else return 0;
    }
}

} // namespace libresource::app
