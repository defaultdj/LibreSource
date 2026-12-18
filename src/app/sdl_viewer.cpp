#include "libresource/app/sdl_viewer.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <exception>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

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

struct RenderRequest {
    std::uint32_t width{};
    std::uint32_t height{};
    render::OrbitCamera camera;
};

class RenderWorker {
public:
    explicit RenderWorker(InteractiveRender render_scene)
        : render_scene_(std::move(render_scene)), thread_([this] { run(); }) {}
    ~RenderWorker() { stop(); }
    RenderWorker(const RenderWorker&) = delete;
    RenderWorker& operator=(const RenderWorker&) = delete;

    void request(RenderRequest request) {
        {
            std::lock_guard lock(mutex_);
            if (stopping_) return;
            request_ = std::move(request); // Replace stale queued camera requests with the latest view.
        }
        condition_.notify_one();
    }

    std::optional<render::RgbaImage> take_completed() {
        std::lock_guard lock(mutex_);
        if (error_) {
            const auto error = std::exchange(error_, {});
            std::rethrow_exception(error);
        }
        auto image = std::move(completed_);
        completed_.reset();
        return image;
    }

private:
    void stop() noexcept {
        {
            std::lock_guard lock(mutex_);
            stopping_ = true;
            request_.reset();
        }
        condition_.notify_one();
        if (thread_.joinable()) thread_.join();
    }

    void run() noexcept {
        for (;;) {
            RenderRequest request;
            {
                std::unique_lock lock(mutex_);
                condition_.wait(lock, [this] { return stopping_ || request_.has_value(); });
                if (stopping_) return;
                request = std::move(*request_);
                request_.reset();
            }
            try {
                auto image = render_scene_(request.width, request.height, request.camera);
                std::lock_guard lock(mutex_);
                if (!stopping_) completed_ = std::move(image);
            } catch (...) {
                std::lock_guard lock(mutex_);
                if (!stopping_) error_ = std::current_exception();
            }
        }
    }

    InteractiveRender render_scene_;
    std::mutex mutex_;
    std::condition_variable condition_;
    std::optional<RenderRequest> request_;
    std::optional<render::RgbaImage> completed_;
    std::exception_ptr error_;
    bool stopping_{};
    std::thread thread_;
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
    SDL_SetRenderDrawColor(session.renderer, 12, 16, 24, 255);
    if (!SDL_RenderClear(session.renderer)) throw_sdl_error("SDL_RenderClear");
    if (!SDL_RenderPresent(session.renderer)) throw_sdl_error("SDL_RenderPresent");

    RenderWorker render_worker(std::move(render_scene));
    render::OrbitCamera camera;
    bool dirty = true;
    bool dragging = false;
    bool first_frame = true;
    bool needs_present = false;
    float last_mouse_x = 0.0F;
    float last_mouse_y = 0.0F;
    auto last_camera_change = std::chrono::steady_clock::now() - std::chrono::milliseconds(250);
    int result = 0;
    while (result == 0) {
        SDL_Event event{};
        while (SDL_PollEvent(&event)) {
            if (event.type == SDL_EVENT_QUIT) result = 1;
            else if (event.type == SDL_EVENT_WINDOW_EXPOSED) needs_present = true;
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

        if (auto image = render_worker.take_completed()) {
            if (image->width == 0 || image->height == 0 ||
                image->pixels.size() != static_cast<std::size_t>(image->width) * image->height * 4)
                throw std::runtime_error("scene renderer returned an invalid RGBA image");
            if (session.texture) SDL_DestroyTexture(session.texture);
            session.texture = SDL_CreateTexture(session.renderer, SDL_PIXELFORMAT_RGBA32,
                                                SDL_TEXTUREACCESS_STREAMING,
                                                static_cast<int>(image->width), static_cast<int>(image->height));
            if (!session.texture) throw_sdl_error("SDL_CreateTexture");
            if (!SDL_UpdateTexture(session.texture, nullptr, image->pixels.data(),
                                   static_cast<int>(image->width * 4)))
                throw_sdl_error("SDL_UpdateTexture");
            if (!SDL_SetTextureScaleMode(session.texture, SDL_SCALEMODE_LINEAR))
                throw_sdl_error("SDL_SetTextureScaleMode");
            needs_present = true;
            if (!dirty && !dragging)
                SDL_SetWindowTitle(session.window,
                    (title + " — drag and release: orbit | wheel: zoom | R: reset | Esc: close").c_str());
        }

        if (needs_present && session.texture) {
            if (!SDL_RenderClear(session.renderer)) throw_sdl_error("SDL_RenderClear");
            if (!SDL_RenderTexture(session.renderer, session.texture, nullptr, nullptr))
                throw_sdl_error("SDL_RenderTexture");
            if (!SDL_RenderPresent(session.renderer)) throw_sdl_error("SDL_RenderPresent");
            needs_present = false;
        }

        const auto now = std::chrono::steady_clock::now();
        const bool camera_settled = now - last_camera_change >= std::chrono::milliseconds(180);
        if (dirty && !dragging && (first_frame || camera_settled)) {
            int width = 0, height = 0;
            if (!SDL_GetCurrentRenderOutputSize(session.renderer, &width, &height))
                throw_sdl_error("SDL_GetCurrentRenderOutputSize");
            if (width > 0 && height > 0) {
                width = std::clamp(width, 1, 2048);
                height = std::clamp(height, 1, 2048);
                render_worker.request({static_cast<std::uint32_t>(width),
                                      static_cast<std::uint32_t>(height), camera});
                SDL_SetWindowTitle(session.window, (title + " — rendering view...").c_str());
                dirty = false;
                first_frame = false;
            }
        }
        SDL_Delay(8);
    }
    return 0;
}

} // namespace libresource::app
