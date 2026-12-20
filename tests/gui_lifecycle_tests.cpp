#include "libresource/app/gui_launcher.hpp"
#include "libresource/app/sdl_viewer.hpp"

#include <SDL3/SDL.h>

#include <array>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>

namespace {
int previews = 0;
SDL_WindowID browser_id{};
SDL_Renderer* browser_renderer{};

// The GUI handles std::exception from the viewer as a recoverable failure.
// Keep test failures separate so they never block in the error dialog.
struct TestFailure { const char* message; };

void require(bool value, const char* message) {
    if (!value) throw TestFailure{message};
}

void queue_event(SDL_EventType type, SDL_Keycode key = 0) {
    SDL_Event event{};
    event.type = type;
    if (type == SDL_EVENT_KEY_DOWN) {
        event.key.windowID = browser_id;
        event.key.key = key;
        event.key.down = true;
    }
    require(SDL_PushEvent(&event), "could not queue test event");
}
} // namespace

// Exercise the real browser and map preparation with a dummy video driver.
// Replace only the Vulkan viewer, which needs a GPU and a desktop session.
namespace libresource::app {
int run_sdl_viewer(const std::string&, const bsp::TriangleMesh&,
                   const model::SceneMaterialTextures&, std::shared_ptr<const bsp::Map>) {
    require(SDL_WasInit(SDL_INIT_VIDEO) != 0, "browser shut down SDL before preview");
    int count = 0;
    auto** windows = SDL_GetWindows(&count);
    auto* browser = windows && count == 1 ? windows[0] : nullptr;
    SDL_free(windows);
    require(browser && (SDL_GetWindowFlags(browser) & SDL_WINDOW_HIDDEN), "browser must be hidden");
    require(!SDL_TextInputActive(browser), "browser text input still active");
    if (previews == 0) {
        browser_id = SDL_GetWindowID(browser);
        browser_renderer = SDL_GetRenderer(browser);
    }
    require(browser_id && SDL_GetWindowID(browser) == browser_id, "browser window replaced");
    require(browser_renderer && SDL_GetRenderer(browser) == browser_renderer, "browser renderer replaced");
    require(SDL_InitSubSystem(SDL_INIT_VIDEO), "viewer video initialization failed");
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
    ++previews;
    if (previews == 2) {
        // Dismiss the error, then open the same map again.
        queue_event(SDL_EVENT_KEY_DOWN, SDLK_ESCAPE);
        queue_event(SDL_EVENT_KEY_DOWN, SDLK_RETURN);
        throw std::runtime_error("synthetic viewer failure");
    }
    if (previews == 1) queue_event(SDL_EVENT_KEY_DOWN, SDLK_RETURN);
    else queue_event(SDL_EVENT_QUIT);
    return 0;
}
} // namespace libresource::app

int main(int argc, char** argv) try {
    require(argc == 2, "expected fixture directory");
    const auto root = std::filesystem::path(argv[1]) / "test-game";
    std::filesystem::create_directories(root / "maps");
    std::ofstream(root / "gameinfo.txt") << R"("GameInfo" { "game" "Browser Test" })";
    std::array<char, 1036> bsp{'V', 'B', 'S', 'P', 20};
    std::ofstream(root / "maps" / "test.bsp", std::ios::binary).write(bsp.data(), bsp.size());

    require(SDL_Init(SDL_INIT_EVENTS), "could not start SDL events");
    queue_event(SDL_EVENT_KEY_DOWN, SDLK_RETURN);
    require(libresource::app::launch_gui(root) == 0, "GUI failed");
    require(previews == 3, "browser did not reopen the map after the viewer error");
    require(SDL_WasInit(SDL_INIT_VIDEO) == 0, "video still active after GUI shutdown");
    return 0;
} catch (const TestFailure& failure) {
    std::fprintf(stderr, "GUI lifecycle test failed: %s\n", failure.message);
    return 1;
} catch (const std::exception& error) {
    std::fprintf(stderr, "GUI lifecycle test failed: %s\n", error.what());
    return 1;
}
