#include "libresource/app/sdl_viewer.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <exception>
#include <stdexcept>
#include <string>

namespace libresource::app {
namespace {
[[noreturn]] void throw_sdl_error(const char* operation) {
    throw std::runtime_error(std::string(operation) + ": " + SDL_GetError());
}

struct SdlSession {
    SDL_Window* window{};
    SDL_Renderer* renderer{};
    SDL_Texture* texture{};
    bool initialized{};
    ~SdlSession() {
        if (texture) SDL_DestroyTexture(texture);
        if (renderer) SDL_DestroyRenderer(renderer);
        if (window) SDL_DestroyWindow(window);
        if (initialized) SDL_Quit();
    }
};
} // namespace

int run_sdl_viewer(const std::string& title, InteractiveRender render_scene) {
    if (!render_scene) throw std::runtime_error("interactive viewer requires a scene renderer");
    SdlSession session;
    if (!SDL_Init(SDL_INIT_VIDEO)) throw_sdl_error("SDL_Init");
    session.initialized = true;
    session.window = SDL_CreateWindow(title.c_str(), 1280, 720, SDL_WINDOW_RESIZABLE);
    if (!session.window) throw_sdl_error("SDL_CreateWindow");
    session.renderer = SDL_CreateRenderer(session.window, nullptr);
    if (!session.renderer) throw_sdl_error("SDL_CreateRenderer");

    render::OrbitCamera camera;
    bool dirty = true;
    bool dragging = false;
    float last_mouse_x = 0.0F;
    float last_mouse_y = 0.0F;
    auto last_camera_change = std::chrono::steady_clock::now() - std::chrono::milliseconds(250);
    bool first_frame = true;
    int result = 0;
    while (result == 0) {
        SDL_Event event{};
        while (SDL_PollEvent(&event)) {
            if (event.type == SDL_EVENT_QUIT) result = 1;
            else if (event.type == SDL_EVENT_WINDOW_RESIZED) {
                dirty = true;
                last_camera_change = std::chrono::steady_clock::now();
            } else if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat) {
                if (event.key.key == SDLK_ESCAPE || event.key.key == SDLK_Q) result = 1;
                else if (event.key.key == SDLK_R) {
                    camera = {};
                    dirty = true;
                    last_camera_change = std::chrono::steady_clock::now();
                }
            } else if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN && event.button.button == SDL_BUTTON_LEFT) {
                dragging = true;
                last_mouse_x = event.button.x;
                last_mouse_y = event.button.y;
            } else if (event.type == SDL_EVENT_MOUSE_BUTTON_UP && event.button.button == SDL_BUTTON_LEFT) {
                dragging = false;
                last_camera_change = std::chrono::steady_clock::now();
            } else if (event.type == SDL_EVENT_MOUSE_MOTION && dragging) {
                const float dx = event.motion.x - last_mouse_x;
                const float dy = event.motion.y - last_mouse_y;
                last_mouse_x = event.motion.x;
                last_mouse_y = event.motion.y;
                camera.yaw_degrees += dx * 0.45F;
                camera.elevation_degrees = std::clamp(camera.elevation_degrees + dy * 0.35F, 5.0F, 85.0F);
                dirty = true;
                last_camera_change = std::chrono::steady_clock::now();
            } else if (event.type == SDL_EVENT_MOUSE_WHEEL) {
                camera.zoom = std::clamp(camera.zoom * std::exp(event.wheel.y * 0.12F), 0.1F, 12.0F);
                dirty = true;
                last_camera_change = std::chrono::steady_clock::now();
            }
        }
        if (result != 0) break;
        const auto now = std::chrono::steady_clock::now();
        const bool camera_settled = now - last_camera_change >= std::chrono::milliseconds(180);
        if (dirty && !dragging && (first_frame || camera_settled)) {
            int width = 0, height = 0;
            if (!SDL_GetCurrentRenderOutputSize(session.renderer, &width, &height))
                throw_sdl_error("SDL_GetCurrentRenderOutputSize");
            width = std::clamp(width, 1, 2048);
            height = std::clamp(height, 1, 2048);
            SDL_SetWindowTitle(session.window, (title + " — рендер...").c_str());
            const auto image = render_scene(static_cast<std::uint32_t>(width),
                                            static_cast<std::uint32_t>(height), camera);
            if (image.width != static_cast<std::uint32_t>(width) ||
                image.height != static_cast<std::uint32_t>(height) ||
                image.pixels.size() != static_cast<std::size_t>(width) * height * 4)
                throw std::runtime_error("scene renderer returned an invalid RGBA image");
            if (session.texture) SDL_DestroyTexture(session.texture);
            session.texture = SDL_CreateTexture(session.renderer, SDL_PIXELFORMAT_RGBA32,
                                                SDL_TEXTUREACCESS_STREAMING, width, height);
            if (!session.texture) throw_sdl_error("SDL_CreateTexture");
            if (!SDL_UpdateTexture(session.texture, nullptr, image.pixels.data(), width * 4))
                throw_sdl_error("SDL_UpdateTexture");
            if (!SDL_SetTextureScaleMode(session.texture, SDL_SCALEMODE_LINEAR))
                throw_sdl_error("SDL_SetTextureScaleMode");
            SDL_SetRenderDrawColor(session.renderer, 12, 16, 24, 255);
            if (!SDL_RenderClear(session.renderer)) throw_sdl_error("SDL_RenderClear");
            if (!SDL_RenderTexture(session.renderer, session.texture, nullptr, nullptr))
                throw_sdl_error("SDL_RenderTexture");
            if (!SDL_RenderPresent(session.renderer)) throw_sdl_error("SDL_RenderPresent");
            SDL_SetWindowTitle(session.window,
                (title + " — drag and release: orbit | wheel: zoom | R: reset | Esc: close").c_str());
            dirty = false;
            first_frame = false;
        } else {
            SDL_Delay(8);
        }
    }
    return 0;
}

} // namespace libresource::app
