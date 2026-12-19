#include "libresource/app/gui_launcher.hpp"

#include "libresource/app/map_preview.hpp"
#include "libresource/filesystem/game_filesystem.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifdef LIBRESOURCE_HAS_SDL3
#include <SDL3/SDL.h>
#include <SDL3/SDL_dialog.h>
#endif

namespace libresource::app {
#ifndef LIBRESOURCE_HAS_SDL3
int launch_gui(const std::filesystem::path& game_path) {
    (void)game_path;
    throw std::runtime_error("graphical launcher requires SDL3 development files at build time");
}
#else
namespace {
constexpr int kWindowWidth = 1120;
constexpr int kWindowHeight = 760;
constexpr int kListLeft = 28;
constexpr int kListTop = 132;
constexpr int kRowHeight = 34;
constexpr int kListWidth = 600;
constexpr int kVisibleRows = 15;

struct SdlSession {
    SDL_Window* window{};
    SDL_Renderer* renderer{};
    bool initialized{};
    ~SdlSession() {
        if (renderer) SDL_DestroyRenderer(renderer);
        if (window) SDL_DestroyWindow(window);
        if (initialized) SDL_Quit();
    }
    SdlSession() {
        if (!SDL_Init(SDL_INIT_VIDEO)) throw std::runtime_error(SDL_GetError());
        initialized = true;
        window = SDL_CreateWindow("LibreSource | Map Browser", kWindowWidth, kWindowHeight,
                                  SDL_WINDOW_RESIZABLE);
        if (!window) throw std::runtime_error(SDL_GetError());
        if (!SDL_SetWindowMinimumSize(window, 900, 720)) throw std::runtime_error(SDL_GetError());
        renderer = SDL_CreateRenderer(window, nullptr);
        if (!renderer) throw std::runtime_error(SDL_GetError());
    }
    SdlSession(const SdlSession&) = delete;
    SdlSession& operator=(const SdlSession&) = delete;
};

struct DialogResult {
    std::mutex mutex;
    bool done{};
    bool failed{};
    std::string folder;
    std::string error;
};

void SDLCALL folder_dialog_callback(void* userdata, const char* const* filelist, int) {
    auto& result = *static_cast<DialogResult*>(userdata);
    std::lock_guard lock(result.mutex);
    if (!filelist) {
        result.failed = true;
        if (const char* error = SDL_GetError()) result.error = error;
    } else if (filelist[0]) {
        result.folder = filelist[0];
    }
    result.done = true;
}

void color(SDL_Renderer* renderer, Uint8 r, Uint8 g, Uint8 b, Uint8 a = 255) {
    (void)SDL_SetRenderDrawColor(renderer, r, g, b, a);
}

void draw_text(SDL_Renderer* renderer, float x, float y, const std::string& text) {
    (void)SDL_RenderDebugText(renderer, x, y, text.c_str());
}

void draw_center_message(SdlSession& ui, const std::string& title, const std::string& detail,
                         const std::string& action) {
    color(ui.renderer, 13, 19, 29);
    (void)SDL_RenderClear(ui.renderer);
    color(ui.renderer, 93, 196, 255);
    draw_text(ui.renderer, 40.0F, 42.0F, "LIBRESOURCE  /  SOURCE MAP PREVIEW");
    color(ui.renderer, 238, 243, 250);
    draw_text(ui.renderer, 40.0F, 125.0F, title);
    color(ui.renderer, 167, 182, 202);
    draw_text(ui.renderer, 40.0F, 165.0F, detail);
    color(ui.renderer, 93, 196, 255);
    draw_text(ui.renderer, 40.0F, 235.0F, action);
    (void)SDL_RenderPresent(ui.renderer);
}

void erase_last_utf8_codepoint(std::string& text) {
    if (text.empty()) return;
    text.pop_back();
    while (!text.empty() && (static_cast<unsigned char>(text.back()) & 0xC0U) == 0x80U)
        text.pop_back();
}

std::optional<std::filesystem::path> enter_game_folder(SdlSession& ui, const std::string& message) {
    std::string path;
    (void)SDL_StartTextInput(ui.window);
    for (;;) {
        color(ui.renderer, 13, 19, 29);
        (void)SDL_RenderClear(ui.renderer);
        color(ui.renderer, 93, 196, 255);
        draw_text(ui.renderer, 40.0F, 42.0F, "LIBRESOURCE  /  SOURCE MAP PREVIEW");
        color(ui.renderer, 238, 243, 250);
        draw_text(ui.renderer, 40.0F, 125.0F, "Enter a Source game folder");
        color(ui.renderer, 167, 182, 202);
        draw_text(ui.renderer, 40.0F, 165.0F, message.substr(0, 110));
        color(ui.renderer, 23, 34, 49);
        const SDL_FRect path_box{32.0F, 220.0F, 840.0F, 44.0F};
        (void)SDL_RenderFillRect(ui.renderer, &path_box);
        color(ui.renderer, 238, 243, 250);
        const auto visible_path = path.size() > 100 ? path.substr(path.size() - 100) : path;
        draw_text(ui.renderer, 44.0F, 236.0F, visible_path.empty() ? "Type or paste a folder path..." : visible_path);
        color(ui.renderer, 93, 196, 255);
        draw_text(ui.renderer, 40.0F, 310.0F, "Enter: continue    Esc: cancel    Ctrl+V: paste path");
        (void)SDL_RenderPresent(ui.renderer);

        SDL_Event event{};
        while (SDL_PollEvent(&event)) {
            if (event.type == SDL_EVENT_QUIT || event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED ||
                (event.type == SDL_EVENT_KEY_DOWN && event.key.key == SDLK_ESCAPE)) {
                (void)SDL_StopTextInput(ui.window);
                return std::nullopt;
            }
            if (event.type == SDL_EVENT_TEXT_INPUT && path.size() < 4096) {
                path.append(event.text.text, std::min(std::strlen(event.text.text), 4096 - path.size()));
                continue;
            }
            if (event.type != SDL_EVENT_KEY_DOWN || event.key.repeat) continue;
            if (event.key.key == SDLK_BACKSPACE && !path.empty()) {
                erase_last_utf8_codepoint(path);
            } else if (event.key.key == SDLK_V && (event.key.mod & SDL_KMOD_CTRL) && path.size() < 4096) {
                if (char* clipboard = SDL_GetClipboardText()) {
                    path.append(clipboard, std::min(std::strlen(clipboard), 4096 - path.size()));
                    SDL_free(clipboard);
                }
            } else if ((event.key.key == SDLK_RETURN || event.key.key == SDLK_KP_ENTER) && !path.empty()) {
                (void)SDL_StopTextInput(ui.window);
                return std::filesystem::path(path);
            }
        }
        SDL_Delay(16);
    }
}

std::optional<std::filesystem::path> choose_game_folder(SdlSession& ui) {
    DialogResult result;
    SDL_ShowOpenFolderDialog(folder_dialog_callback, &result, ui.window, nullptr, false);
    bool quit_requested = false;
    for (;;) {
        bool done = false;
        bool failed = false;
        std::string folder;
        std::string error;
        {
            std::lock_guard lock(result.mutex);
            done = result.done;
            failed = result.failed;
            folder = result.folder;
            error = result.error;
        }
        if (done) {
            if (quit_requested) return std::nullopt;
            if (failed) return enter_game_folder(ui, "System folder picker failed: " + error);
            if (folder.empty()) return enter_game_folder(ui, "No folder was selected. Type or paste a game-folder path instead.");
            return std::filesystem::path(folder);
        }
        SDL_Event event{};
        while (SDL_PollEvent(&event))
            if (event.type == SDL_EVENT_QUIT) quit_requested = true;
        draw_center_message(ui, "Choose a Source game folder",
                            "Select the game folder that contains gameinfo.txt (for example, hl2).",
                            "The native folder picker will open automatically.");
        SDL_Delay(16);
    }
}

std::optional<std::filesystem::path> find_game_directory(const std::filesystem::path& requested) {
    std::error_code error;
    const auto root = std::filesystem::canonical(requested, error);
    if (error || !std::filesystem::is_directory(root)) return std::nullopt;
    if (std::filesystem::is_regular_file(root / "gameinfo.txt", error) && !error) return root;
    error.clear();
    std::vector<std::filesystem::path> children;
    for (std::filesystem::directory_iterator item(root, error), end; !error && item != end; item.increment(error)) {
        if (item->is_directory(error) && !error) children.push_back(item->path());
        error.clear();
    }
    std::sort(children.begin(), children.end());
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

std::string lowercase(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return text;
}

std::filesystem::path game_path_settings_file() {
#ifdef _WIN32
    if (const char* app_data = std::getenv("APPDATA"); app_data && *app_data)
        return std::filesystem::path(app_data) / "LibreSource" / "game-path.txt";
#endif
    if (const char* config_home = std::getenv("XDG_CONFIG_HOME"); config_home && *config_home)
        return std::filesystem::path(config_home) / "LibreSource" / "game-path.txt";
    if (const char* home = std::getenv("HOME"); home && *home)
        return std::filesystem::path(home) / ".config" / "LibreSource" / "game-path.txt";
    return {};
}

std::optional<std::filesystem::path> saved_game_path() {
    if (const char* override_path = std::getenv("LIBRESOURCE_GAME_PATH"); override_path && *override_path)
        return std::filesystem::path(override_path);
    const auto settings = game_path_settings_file();
    if (settings.empty()) return std::nullopt;
    std::ifstream input(settings);
    std::string path;
    if (input && std::getline(input, path) && !path.empty()) return std::filesystem::path(path);
    return std::nullopt;
}

void save_game_path(const std::filesystem::path& path) {
    const auto settings = game_path_settings_file();
    if (settings.empty()) return;
    std::error_code error;
    std::filesystem::create_directories(settings.parent_path(), error);
    if (error) return;
    std::ofstream output(settings, std::ios::trunc);
    if (output) output << path.string() << '\n';
}

std::vector<std::filesystem::path> steam_library_roots() {
    std::vector<std::filesystem::path> roots;
    const auto append = [&](const std::filesystem::path& path) {
        if (!path.empty()) roots.push_back(path);
    };
    if (const char* steam_dir = std::getenv("STEAM_DIR"); steam_dir && *steam_dir) append(steam_dir);
#ifdef _WIN32
    if (const char* program_files = std::getenv("PROGRAMFILES(X86)")) append(std::filesystem::path(program_files) / "Steam");
    if (const char* program_files = std::getenv("PROGRAMFILES")) append(std::filesystem::path(program_files) / "Steam");
    if (const char* local_app_data = std::getenv("LOCALAPPDATA")) append(std::filesystem::path(local_app_data) / "Steam");
#elif defined(__APPLE__)
    if (const char* home = std::getenv("HOME"); home && *home)
        append(std::filesystem::path(home) / "Library/Application Support/Steam");
#else
    if (const char* home = std::getenv("HOME"); home && *home) {
        append(std::filesystem::path(home) / ".steam/steam");
        append(std::filesystem::path(home) / ".steam/root");
        append(std::filesystem::path(home) / ".local/share/Steam");
    }
#endif

    const auto initial_count = roots.size();
    for (std::size_t i = 0; i < initial_count; ++i) {
        std::ifstream input(roots[i] / "steamapps/libraryfolders.vdf");
        std::string line;
        while (std::getline(input, line)) {
            const auto key = line.find("\"path\"");
            if (key == std::string::npos) continue;
            const auto start = line.find('"', key + 6);
            if (start == std::string::npos) continue;
            const auto end = line.find('"', start + 1);
            if (end != std::string::npos) append(line.substr(start + 1, end - start - 1));
        }
    }

    std::vector<std::filesystem::path> unique_roots;
    for (const auto& root : roots) {
        const auto normalized = root.lexically_normal();
        if (std::find(unique_roots.begin(), unique_roots.end(), normalized) == unique_roots.end())
            unique_roots.push_back(normalized);
    }
    return unique_roots;
}

std::optional<std::filesystem::path> discover_steam_game_path() {
    std::error_code error;
    for (const auto& library : steam_library_roots()) {
        const auto common = library / "steamapps" / "common";
        error.clear();
        for (std::filesystem::directory_iterator item(common, error), end; !error && item != end; item.increment(error)) {
            if (!item->is_directory(error) || error) {
                error.clear();
                continue;
            }
            if (lowercase(item->path().filename().string()) != "half-life 2") continue;
            const auto install = item->path();
            error.clear();
            if (std::filesystem::is_regular_file(install / "hl2" / "gameinfo.txt", error) && !error)
                return install;
            error.clear();
            if (std::filesystem::is_regular_file(install / "gameinfo.txt", error) && !error)
                return install;
        }
    }
    return std::nullopt;
}

struct BrowserResult {
    bool quit{};
    std::optional<std::string> preview_map;
    bool change_game_folder{};
};

struct BrowserState {
    std::string filter;
    std::size_t selected{};
};

void draw_browser(SdlSession& ui, const std::vector<std::string>& maps,
                  const std::vector<std::size_t>& visible, std::size_t selected,
                  const std::string& filter, const std::string& game_directory,
                  const std::string& message) {
    int width = kWindowWidth, height = kWindowHeight;
    (void)SDL_GetCurrentRenderOutputSize(ui.renderer, &width, &height);
    color(ui.renderer, 13, 19, 29);
    (void)SDL_RenderClear(ui.renderer);
    color(ui.renderer, 93, 196, 255);
    draw_text(ui.renderer, 28.0F, 24.0F, "LIBRESOURCE  /  SOURCE MAP PREVIEW");
    color(ui.renderer, 160, 177, 199);
    draw_text(ui.renderer, 28.0F, 48.0F, game_directory);

    color(ui.renderer, 23, 34, 49);
    const SDL_FRect search_box{24.0F, 72.0F, static_cast<float>(width - 48), 38.0F};
    (void)SDL_RenderFillRect(ui.renderer, &search_box);
    color(ui.renderer, 238, 243, 250);
    draw_text(ui.renderer, 38.0F, 86.0F, "Filter maps: " + (filter.empty() ? std::string("type to search...") : filter));

    color(ui.renderer, 23, 34, 49);
    const SDL_FRect list_box{24.0F, 120.0F, static_cast<float>(kListWidth), static_cast<float>(height - 205)};
    (void)SDL_RenderFillRect(ui.renderer, &list_box);
    const auto first = selected > static_cast<std::size_t>(kVisibleRows / 2)
        ? selected - static_cast<std::size_t>(kVisibleRows / 2) : 0;
    const auto last = std::min(visible.size(), first + static_cast<std::size_t>(kVisibleRows));
    for (std::size_t row = first; row < last; ++row) {
        const float y = static_cast<float>(kListTop + (row - first) * kRowHeight);
        if (row == selected) {
            color(ui.renderer, 39, 75, 106);
            const SDL_FRect highlight{30.0F, y - 7.0F, static_cast<float>(kListWidth - 12), 30.0F};
            (void)SDL_RenderFillRect(ui.renderer, &highlight);
        }
        color(ui.renderer, row == selected ? 247 : 187, row == selected ? 250 : 201,
              row == selected ? 255 : 220);
        draw_text(ui.renderer, 42.0F, y, std::filesystem::path(maps[visible[row]]).filename().string());
    }

    const auto selected_map = visible.empty() ? std::string{} : maps[visible[selected]];
    color(ui.renderer, 23, 34, 49);
    const SDL_FRect details{644.0F, 120.0F, static_cast<float>(width - 668), static_cast<float>(height - 205)};
    (void)SDL_RenderFillRect(ui.renderer, &details);
    color(ui.renderer, 238, 243, 250);
    draw_text(ui.renderer, 666.0F, 148.0F, "SELECTED MAP");
    color(ui.renderer, 93, 196, 255);
    draw_text(ui.renderer, 666.0F, 180.0F,
              selected_map.empty() ? "No maps matched this filter" : std::filesystem::path(selected_map).filename().string());
    color(ui.renderer, 167, 182, 202);
    draw_text(ui.renderer, 666.0F, 230.0F, std::to_string(visible.size()) + " / " +
              std::to_string(maps.size()) + " maps");
    draw_text(ui.renderer, 666.0F, 276.0F, "Enter or double-click opens preview.");
    draw_text(ui.renderer, 666.0F, 300.0F, "Drag to orbit; wheel to zoom; Esc closes preview.");
    if (!message.empty()) {
        color(ui.renderer, 255, 189, 99);
        draw_text(ui.renderer, 666.0F, 348.0F, message);
    }
    color(ui.renderer, 93, 196, 255);
    const SDL_FRect change_game_button{666.0F, 390.0F, 218.0F, 40.0F};
    (void)SDL_RenderFillRect(ui.renderer, &change_game_button);
    color(ui.renderer, 13, 19, 29);
    draw_text(ui.renderer, 690.0F, 404.0F, "CHANGE GAME FOLDER");

    color(ui.renderer, 93, 196, 255);
    const SDL_FRect open_button{644.0F, static_cast<float>(height - 72), 218.0F, 40.0F};
    (void)SDL_RenderFillRect(ui.renderer, &open_button);
    color(ui.renderer, 13, 19, 29);
    draw_text(ui.renderer, 675.0F, static_cast<float>(height - 58), "OPEN PREVIEW");
    color(ui.renderer, 167, 182, 202);
    draw_text(ui.renderer, 28.0F, static_cast<float>(height - 58),
              "Type to filter   Ctrl+V: paste   Up/Down: select   PgUp/PgDn: page   Home/End: jump   Esc: quit");
    (void)SDL_RenderPresent(ui.renderer);
}

std::vector<std::size_t> filtered_indices(const std::vector<std::string>& maps, const std::string& filter) {
    std::vector<std::size_t> indices;
    const auto needle = lowercase(filter);
    for (std::size_t i = 0; i < maps.size(); ++i)
        if (needle.empty() || lowercase(maps[i]).find(needle) != std::string::npos) indices.push_back(i);
    return indices;
}

BrowserResult browse_maps(SdlSession& ui, const std::vector<std::string>& maps,
                          const std::string& game_directory, BrowserState& state) {
    auto& filter = state.filter;
    auto& selected = state.selected;
    std::string message;
    (void)SDL_StartTextInput(ui.window);
    for (;;) {
        auto visible = filtered_indices(maps, filter);
        if (visible.empty()) selected = 0;
        else selected = std::min(selected, visible.size() - 1);
        draw_browser(ui, maps, visible, selected, filter, game_directory, message);
        message.clear();
        SDL_Event event{};
        while (SDL_PollEvent(&event)) {
            if (event.type == SDL_EVENT_QUIT || event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) {
                (void)SDL_StopTextInput(ui.window);
                return {true, std::nullopt};
            }
            if (event.type == SDL_EVENT_TEXT_INPUT && filter.size() < 80) {
                filter.append(event.text.text, std::min(std::strlen(event.text.text), 80 - filter.size()));
                selected = 0;
                continue;
            }
            if (event.type == SDL_EVENT_MOUSE_WHEEL && !visible.empty()) {
                selected = event.wheel.y > 0.0F
                    ? (selected > 0 ? selected - 1 : 0)
                    : std::min(selected + 1, visible.size() - 1);
                continue;
            }
            if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN && event.button.button == SDL_BUTTON_LEFT) {
                const auto y = static_cast<int>(event.button.y);
                if (y >= kListTop && y < kListTop + kVisibleRows * kRowHeight) {
                    const auto first = selected > static_cast<std::size_t>(kVisibleRows / 2)
                        ? selected - static_cast<std::size_t>(kVisibleRows / 2) : 0;
                    const auto row = first + static_cast<std::size_t>((y - kListTop) / kRowHeight);
                    if (row < visible.size()) {
                        selected = row;
                        if (event.button.clicks > 1) {
                            (void)SDL_StopTextInput(ui.window);
                            return {false, maps[visible[selected]]};
                        }
                    }
                }
                const SDL_FRect change_game_button{666.0F, 390.0F, 218.0F, 40.0F};
                if (event.button.x >= change_game_button.x && event.button.x <= change_game_button.x + change_game_button.w &&
                    event.button.y >= change_game_button.y && event.button.y <= change_game_button.y + change_game_button.h) {
                    (void)SDL_StopTextInput(ui.window);
                    return {false, std::nullopt, true};
                }
                int output_width = kWindowWidth, output_height = kWindowHeight;
                (void)SDL_GetCurrentRenderOutputSize(ui.renderer, &output_width, &output_height);
                const SDL_FRect open_button{644.0F, static_cast<float>(output_height - 72), 218.0F, 40.0F};
                if (event.button.x >= open_button.x && event.button.x <= open_button.x + open_button.w &&
                    event.button.y >= open_button.y && event.button.y <= open_button.y + open_button.h &&
                    !visible.empty()) {
                    (void)SDL_StopTextInput(ui.window);
                    return {false, maps[visible[selected]]};
                }
            }
            if (event.type != SDL_EVENT_KEY_DOWN || event.key.repeat) continue;
            const auto key = event.key.key;
            if ((event.key.mod & SDL_KMOD_CTRL) && key == SDLK_A) {
                filter.clear();
                selected = 0;
            } else if ((event.key.mod & SDL_KMOD_CTRL) && key == SDLK_V && filter.size() < 80) {
                if (char* clipboard = SDL_GetClipboardText()) {
                    filter.append(clipboard, std::min(std::strlen(clipboard), 80 - filter.size()));
                    SDL_free(clipboard);
                    selected = 0;
                }
            } else if (key == SDLK_ESCAPE) {
                if (!filter.empty()) { filter.clear(); selected = 0; }
                else {
                    (void)SDL_StopTextInput(ui.window);
                    return {true, std::nullopt};
                }
            } else if (key == SDLK_BACKSPACE && !filter.empty()) {
                erase_last_utf8_codepoint(filter);
                selected = 0;
            } else if (key == SDLK_UP && selected > 0) {
                --selected;
            } else if (key == SDLK_DOWN && !visible.empty()) {
                selected = std::min(selected + 1, visible.size() - 1);
            } else if (key == SDLK_PAGEUP && !visible.empty()) {
                selected = selected > kVisibleRows ? selected - kVisibleRows : 0;
            } else if (key == SDLK_PAGEDOWN && !visible.empty()) {
                selected = std::min(selected + kVisibleRows, visible.size() - 1);
            } else if (key == SDLK_HOME) {
                selected = 0;
            } else if (key == SDLK_END && !visible.empty()) {
                selected = visible.size() - 1;
            } else if ((key == SDLK_RETURN || key == SDLK_KP_ENTER) && !visible.empty()) {
                (void)SDL_StopTextInput(ui.window);
                return {false, maps[visible[selected]]};
            }
        }
        SDL_Delay(16);
    }
}

struct PrepareResult {
    bool quit{};
    std::optional<PreparedMapPreview> scene;
};

PrepareResult prepare_with_progress(
    SdlSession& ui, filesystem::GameFileSystem& files, const std::string& map_path) {
    struct LoadState {
        std::mutex mutex;
        bool done{};
        std::optional<PreparedMapPreview> scene;
        std::exception_ptr error;
        MapPreviewProgress progress{MapPreviewLoadStage::reading_map, 0, 1};
    } state;
    std::stop_source cancellation;
    const auto token = cancellation.get_token();
    std::thread loader([&] {
        try {
            auto scene = prepare_map_preview(files, map_path, [&](const MapPreviewProgress& progress) {
                std::lock_guard lock(state.mutex);
                state.progress = progress;
            }, token);
            std::lock_guard lock(state.mutex);
            state.scene = std::move(scene);
        } catch (const MapPreviewCancelled&) {
        } catch (...) {
            std::lock_guard lock(state.mutex);
            state.error = std::current_exception();
        }
        std::lock_guard lock(state.mutex);
        state.done = true;
    });

    constexpr SDL_FRect cancel_button{40.0F, 322.0F, 190.0F, 42.0F};
    bool quit = false;
    bool cancel_requested = false;
    for (;;) {
        MapPreviewProgress progress;
        bool done = false;
        {
            std::lock_guard lock(state.mutex);
            progress = state.progress;
            done = state.done;
        }
        if (done) break;
        SDL_Event event{};
        while (SDL_PollEvent(&event)) {
            if (event.type == SDL_EVENT_QUIT || event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) {
                quit = true;
                cancel_requested = true;
                cancellation.request_stop();
            } else if (event.type == SDL_EVENT_KEY_DOWN && event.key.key == SDLK_ESCAPE) {
                cancel_requested = true;
                cancellation.request_stop();
            } else if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN && event.button.button == SDL_BUTTON_LEFT &&
                       event.button.x >= cancel_button.x && event.button.x <= cancel_button.x + cancel_button.w &&
                       event.button.y >= cancel_button.y && event.button.y <= cancel_button.y + cancel_button.h) {
                cancel_requested = true;
                cancellation.request_stop();
            }
        }

        const char* stage = "Preparing map";
        switch (progress.stage) {
        case MapPreviewLoadStage::reading_map: stage = "Reading BSP"; break;
        case MapPreviewLoadStage::preparing_collision: stage = "Preparing collision"; break;
        case MapPreviewLoadStage::building_geometry: stage = "Building geometry"; break;
        case MapPreviewLoadStage::loading_static_props: stage = "Loading static props"; break;
        case MapPreviewLoadStage::loading_materials: stage = "Loading materials"; break;
        case MapPreviewLoadStage::ready: stage = "Scene ready"; break;
        }
        draw_center_message(ui,
            cancel_requested ? (quit ? "Stopping map preparation" : "Cancelling map preparation")
                             : "Preparing selected map",
            cancel_requested ? "Waiting for the current asset operation to finish..." : stage,
            cancel_requested ? "The map list will return when it is safe." : "Press Esc or click Cancel to stop.");
        if (!cancel_requested) {
            color(ui.renderer, 93, 196, 255);
            (void)SDL_RenderFillRect(ui.renderer, &cancel_button);
            color(ui.renderer, 13, 19, 29);
            draw_text(ui.renderer, 96.0F, 336.0F, "CANCEL LOAD");
        }
        if (progress.total != 0) {
            color(ui.renderer, 167, 182, 202);
            draw_text(ui.renderer, 40.0F, 275.0F,
                      std::to_string(progress.completed) + " / " + std::to_string(progress.total));
        }
        (void)SDL_RenderPresent(ui.renderer);
        SDL_Delay(16);
    }
    loader.join();
    if (state.error) std::rethrow_exception(state.error);
    return {quit, std::move(state.scene)};
}
} // namespace

int launch_gui(const std::filesystem::path& requested_path) {
    std::filesystem::path game_path = requested_path;
    if (game_path.empty()) {
        auto automatic_path = saved_game_path();
        if (!automatic_path) automatic_path = discover_steam_game_path();
        if (automatic_path) game_path = *automatic_path;
    }
    for (;;) {
        if (game_path.empty()) {
            SdlSession chooser;
            const auto selected = choose_game_folder(chooser);
            if (!selected) return 0;
            game_path = *selected;
        }

        std::optional<std::filesystem::path> game_directory;
        std::unique_ptr<filesystem::GameFileSystem> files;
        std::vector<std::string> maps;
        std::string setup_error;
        try {
            game_directory = find_game_directory(game_path);
            if (!game_directory)
                throw std::runtime_error("selected folder does not contain a Source gameinfo.txt");
            files = std::make_unique<filesystem::GameFileSystem>();
            files->mount_game_directory(*game_directory);
            maps = files->find_files("maps", ".bsp", std::numeric_limits<std::size_t>::max());
            if (maps.empty()) throw std::runtime_error("no BSP maps were found below the selected game content");
        } catch (const std::exception& error) {
            setup_error = error.what();
        }
        if (!setup_error.empty()) {
            SdlSession prompt;
            const auto selected = enter_game_folder(prompt, setup_error + " Enter another folder path, or press Esc to quit.");
            if (!selected) return 0;
            game_path = *selected;
            continue;
        }
        save_game_path(*game_directory);
        BrowserState browser_state;

        for (;;) {
            bool change_game_folder = false;
            std::optional<PreparedMapPreview> selected_scene;
            {
                SdlSession ui;
                const auto selection = browse_maps(ui, maps, game_directory->string(), browser_state);
                if (selection.quit) return 0;
                if (selection.change_game_folder) {
                    const auto selected = choose_game_folder(ui);
                    if (selected) {
                        game_path = *selected;
                        change_game_folder = true;
                    }
                } else if (selection.preview_map) {
#ifndef LIBRESOURCE_HAS_SDL3_VIEWER
                    draw_center_message(ui, "Interactive preview is unavailable",
                                        "This build has SDL3 but no Vulkan renderer.",
                                        "Install the Vulkan SDK and glslc, rebuild, then press any key to return.");
                    bool done = false;
                    while (!done) {
                        SDL_Event event{};
                        while (SDL_PollEvent(&event)) {
                            if (event.type == SDL_EVENT_QUIT || event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED)
                                return 0;
                            if (event.type == SDL_EVENT_KEY_DOWN) done = true;
                        }
                        SDL_Delay(16);
                    }
#else
                    try {
                        auto prepared = prepare_with_progress(ui, *files, *selection.preview_map);
                        if (prepared.quit) return 0;
                        selected_scene = std::move(prepared.scene);
                    } catch (const std::exception& error) {
                        draw_center_message(ui, "Could not prepare map", error.what(), "Press Esc to return.");
                        bool done = false;
                        while (!done) {
                            SDL_Event event{};
                            while (SDL_PollEvent(&event))
                                if (event.type == SDL_EVENT_QUIT || event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED ||
                                    (event.type == SDL_EVENT_KEY_DOWN && event.key.key == SDLK_ESCAPE)) done = true;
                            SDL_Delay(16);
                        }
                    }
#endif
                }
            }
            if (change_game_folder) break;
#ifdef LIBRESOURCE_HAS_SDL3_VIEWER
            if (selected_scene) (void)open_map_preview(std::move(*selected_scene));
#endif
        }
    }
}
#endif

} // namespace libresource::app
