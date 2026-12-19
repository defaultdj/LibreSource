#include "libresource/app/sdl_viewer.hpp"

#include "libresource/player/controller.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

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
    std::uint64_t generation{};
    bool draft{};
};

struct CompletedFrame {
    render::RgbaImage image;
    std::uint64_t generation{};
    bool draft{};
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
            request.generation = ++generation_;
            if (completed_ && !completed_->draft) completed_.reset();
            error_ = {};
            request_ = std::move(request); // Replace stale queued camera requests with the latest view.
        }
        condition_.notify_one();
    }

    void invalidate() {
        std::lock_guard lock(mutex_);
        ++generation_;
        request_.reset();
        if (completed_ && !completed_->draft) completed_.reset();
        error_ = {};
    }

    std::optional<CompletedFrame> take_completed() {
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
                // A draft may be one input event behind: keep it visible during continuous
                // motion instead of starving the preview. Final-quality frames must be current.
                if (!stopping_ && (request.generation == generation_ || request.draft) &&
                    (!completed_ || request.generation > completed_->generation)) {
                    completed_ = CompletedFrame{std::move(image), request.generation, request.draft};
                }
            } catch (...) {
                std::lock_guard lock(mutex_);
                if (!stopping_ && request.generation == generation_) error_ = std::current_exception();
            }
        }
    }

    InteractiveRender render_scene_;
    std::mutex mutex_;
    std::condition_variable condition_;
    std::optional<RenderRequest> request_;
    std::optional<CompletedFrame> completed_;
    std::exception_ptr error_;
    std::uint64_t generation_{};
    bool stopping_{};
    std::thread thread_;
};
} // namespace

int run_sdl_viewer(const std::string& title, InteractiveRender render_scene,
                   std::shared_ptr<const bsp::Map> collision_map) {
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
    render::OrbitCamera saved_orbit_camera;
    player::Controller player_controller;
    std::vector<bsp::PlayerSpawnPoint> spawn_points;
    if (collision_map) spawn_points = collision_map->player_spawn_points();
    player::State player_state;
    float player_pitch = 0.0F;
    float last_player_mouse_x = 0.0F;
    float last_player_mouse_y = 0.0F;
    bool have_player_mouse_position = false;
    bool player_mode = false;
    bool dirty = true;
    bool dragging = false;
    bool first_frame = true;
    bool final_quality_pending = true;
    bool needs_present = false;
    float last_mouse_x = 0.0F;
    float last_mouse_y = 0.0F;
    auto last_camera_change = std::chrono::steady_clock::now() - std::chrono::milliseconds(250);
    auto last_preview_request = last_camera_change;
    auto last_tick = std::chrono::steady_clock::now();
    const auto queue_render = [&](bool draft) {
        int width = 0, height = 0;
        if (!SDL_GetCurrentRenderOutputSize(session.renderer, &width, &height))
            throw_sdl_error("SDL_GetCurrentRenderOutputSize");
        if (width <= 0 || height <= 0) return false;
        width = std::clamp(width, 1, 2048);
        height = std::clamp(height, 1, 2048);
        if (draft) {
            width = std::max(1, width / 2);
            height = std::max(1, height / 2);
        }
        render_worker.request({static_cast<std::uint32_t>(width),
                               static_cast<std::uint32_t>(height), camera, 0, draft});
        SDL_SetWindowTitle(session.window,
            (title + (draft ? " — rendering interactive draft..." : " — rendering final view...")).c_str());
        dirty = false;
        if (!draft) {
            first_frame = false;
            final_quality_pending = false;
        }
        return true;
    };
    const auto update_player_camera = [&] {
        camera.first_person = true;
        camera.position = player_state.origin;
        camera.position[2] += 64.0F;
        camera.yaw_degrees = player_state.yaw_degrees;
        camera.elevation_degrees = player_pitch;
        camera.zoom = 1.0F;
    };
    int result = 0;
    while (result == 0) {
        float player_mouse_dx = 0.0F;
        float player_mouse_dy = 0.0F;
        SDL_Event event{};
        while (SDL_PollEvent(&event)) {
            if (event.type == SDL_EVENT_QUIT) result = 1;
            else if (event.type == SDL_EVENT_WINDOW_EXPOSED) needs_present = true;
            else if (event.type == SDL_EVENT_WINDOW_RESIZED) {
                render_worker.invalidate();
                dirty = true;
                final_quality_pending = true;
                last_camera_change = std::chrono::steady_clock::now();
            } else if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat) {
                if (event.key.key == SDLK_ESCAPE || event.key.key == SDLK_Q) result = 1;
                else if (event.key.key == SDLK_P) {
                    if (!player_mode && !spawn_points.empty()) {
                        saved_orbit_camera = camera;
                        player_state = player_controller.spawn_at(spawn_points.front());
                        player_pitch = 0.0F;
                        player_mode = true;
                        if (!SDL_SetWindowRelativeMouseMode(session.window, true))
                            throw_sdl_error("SDL_SetWindowRelativeMouseMode");
                        SDL_GetRelativeMouseState(nullptr, nullptr);
                        (void)SDL_GetMouseState(&last_player_mouse_x, &last_player_mouse_y);
                        have_player_mouse_position = true;
                        update_player_camera();
                        SDL_SetWindowTitle(session.window,
                            (title + " — WASD move | Space jump | mouse or arrows look | P orbit | Esc close").c_str());
                    } else if (!player_mode) {
                        SDL_SetWindowTitle(session.window,
                            (title + " — no recognized player spawn in this BSP").c_str());
                    } else if (player_mode) {
                        player_mode = false;
                        if (!SDL_SetWindowRelativeMouseMode(session.window, false))
                            throw_sdl_error("SDL_SetWindowRelativeMouseMode");
                        camera = saved_orbit_camera;
                        SDL_SetWindowTitle(session.window,
                            (title + " — drag orbit | wheel zoom | P play | R reset | Esc close").c_str());
                    }
                    render_worker.invalidate();
                    dirty = true;
                    final_quality_pending = true;
                    last_camera_change = std::chrono::steady_clock::now();
                } else if (event.key.key == SDLK_R) {
                    render_worker.invalidate();
                    if (player_mode && !spawn_points.empty()) {
                        player_state = player_controller.spawn_at(spawn_points.front());
                        player_pitch = 0.0F;
                        update_player_camera();
                    } else {
                        camera = {};
                    }
                    dirty = true;
                    final_quality_pending = true;
                    last_camera_change = std::chrono::steady_clock::now();
                }
            } else if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN && event.button.button == SDL_BUTTON_LEFT && !player_mode) {
                dragging = true;
                last_mouse_x = event.button.x;
                last_mouse_y = event.button.y;
            } else if (event.type == SDL_EVENT_MOUSE_BUTTON_UP && event.button.button == SDL_BUTTON_LEFT) {
                dragging = false;
                if (final_quality_pending) dirty = true;
                last_camera_change = std::chrono::steady_clock::now();
            } else if (event.type == SDL_EVENT_MOUSE_MOTION && player_mode) {
                float dx = event.motion.xrel;
                float dy = event.motion.yrel;
                if (dx == 0.0F && dy == 0.0F && have_player_mouse_position) {
                    dx = event.motion.x - last_player_mouse_x;
                    dy = event.motion.y - last_player_mouse_y;
                }
                last_player_mouse_x = event.motion.x;
                last_player_mouse_y = event.motion.y;
                have_player_mouse_position = true;
                player_mouse_dx += dx;
                player_mouse_dy += dy;
            } else if (event.type == SDL_EVENT_MOUSE_MOTION && dragging) {
                const float dx = event.motion.x - last_mouse_x;
                const float dy = event.motion.y - last_mouse_y;
                last_mouse_x = event.motion.x;
                last_mouse_y = event.motion.y;
                render_worker.invalidate();
                camera.yaw_degrees += dx * 0.45F;
                camera.elevation_degrees = std::clamp(camera.elevation_degrees + dy * 0.35F, 5.0F, 85.0F);
                dirty = true;
                final_quality_pending = true;
                last_camera_change = std::chrono::steady_clock::now();
            } else if (event.type == SDL_EVENT_MOUSE_WHEEL && !player_mode) {
                render_worker.invalidate();
                camera.zoom = std::clamp(camera.zoom * std::exp(event.wheel.y * 0.12F), 0.1F, 12.0F);
                dirty = true;
                final_quality_pending = true;
                last_camera_change = std::chrono::steady_clock::now();
            }
        }
        if (result != 0) break;

        const auto tick = std::chrono::steady_clock::now();
        const float delta_seconds = std::chrono::duration<float>(tick - last_tick).count();
        last_tick = tick;
        if (player_mode) {
            float relative_x = 0.0F;
            float relative_y = 0.0F;
            (void)SDL_GetRelativeMouseState(&relative_x, &relative_y);
            if (relative_x != 0.0F || relative_y != 0.0F) {
                player_mouse_dx = relative_x;
                player_mouse_dy = relative_y;
            }
            if (player_mouse_dx != 0.0F || player_mouse_dy != 0.0F) {
                player_state.yaw_degrees += player_mouse_dx * 0.12F;
                player_pitch = std::clamp(player_pitch - player_mouse_dy * 0.12F, -85.0F, 85.0F);
                update_player_camera();
                dirty = true;
                final_quality_pending = true;
                last_camera_change = tick;
            }
        }
        if (player_mode && collision_map) {
            int key_count = 0;
            const bool* keys = SDL_GetKeyboardState(&key_count);
            const auto pressed = [keys, key_count](SDL_Scancode scan) {
                return static_cast<int>(scan) < key_count && keys[scan];
            };
            const float turn = static_cast<float>(pressed(SDL_SCANCODE_RIGHT)) -
                               static_cast<float>(pressed(SDL_SCANCODE_LEFT));
            const float look = static_cast<float>(pressed(SDL_SCANCODE_UP)) -
                               static_cast<float>(pressed(SDL_SCANCODE_DOWN));
            if (turn != 0.0F || look != 0.0F) {
                const float look_time = std::min(delta_seconds, 0.1F);
                player_state.yaw_degrees += turn * 100.0F * look_time;
                player_pitch = std::clamp(player_pitch + look * 80.0F * look_time, -85.0F, 85.0F);
                update_player_camera();
                dirty = true;
                final_quality_pending = true;
                last_camera_change = tick;
            }
            const player::Input input{
                static_cast<float>(pressed(SDL_SCANCODE_W)) - static_cast<float>(pressed(SDL_SCANCODE_S)),
                static_cast<float>(pressed(SDL_SCANCODE_D)) - static_cast<float>(pressed(SDL_SCANCODE_A)),
                pressed(SDL_SCANCODE_SPACE)
            };
            const auto old_origin = player_state.origin;
            player_controller.update(*collision_map, player_state, input, delta_seconds);
            if (old_origin != player_state.origin) {
                update_player_camera();
                dirty = true;
                final_quality_pending = true;
                last_camera_change = tick;
            }
        }

        if (auto frame = render_worker.take_completed()) {
            const auto& image = frame->image;
            if (image.width == 0 || image.height == 0 ||
                image.pixels.size() != static_cast<std::size_t>(image.width) * image.height * 4)
                throw std::runtime_error("scene renderer returned an invalid RGBA image");
            if (session.texture) SDL_DestroyTexture(session.texture);
            session.texture = SDL_CreateTexture(session.renderer, SDL_PIXELFORMAT_RGBA32,
                                                SDL_TEXTUREACCESS_STREAMING,
                                                static_cast<int>(image.width), static_cast<int>(image.height));
            if (!session.texture) throw_sdl_error("SDL_CreateTexture");
            if (!SDL_UpdateTexture(session.texture, nullptr, image.pixels.data(),
                                   static_cast<int>(image.width * 4)))
                throw_sdl_error("SDL_UpdateTexture");
            if (!SDL_SetTextureScaleMode(session.texture, SDL_SCALEMODE_LINEAR))
                throw_sdl_error("SDL_SetTextureScaleMode");
            needs_present = true;
            if (frame->draft) {
                SDL_SetWindowTitle(session.window, (title + " — interactive preview...").c_str());
            } else if (!dirty && !dragging && !player_mode) {
                SDL_SetWindowTitle(session.window,
                    (title + " — drag orbit | wheel zoom | P play | R reset | Esc close").c_str());
            }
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
        const bool draft_interval_elapsed = now - last_preview_request >= std::chrono::milliseconds(200);
        if (player_mode && final_quality_pending && camera_settled) {
            if (!dirty) dirty = true;
            (void)queue_render(false);
        } else if (dirty && (dragging || player_mode) && draft_interval_elapsed) {
            if (queue_render(true)) last_preview_request = now;
        } else if (dirty && !dragging && !player_mode && final_quality_pending && (first_frame || camera_settled)) {
            (void)queue_render(false);
        }
        SDL_Delay(8);
    }
    return 0;
}

} // namespace libresource::app
