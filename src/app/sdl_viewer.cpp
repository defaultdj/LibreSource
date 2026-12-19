#include "libresource/app/sdl_viewer.hpp"

#include "libresource/player/controller.hpp"
#include "libresource/render/realtime_renderer.hpp"
#include "libresource/render/vulkan_context.hpp"

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace libresource::app {
namespace {
[[noreturn]] void throw_sdl_error(const char* operation) {
    throw std::runtime_error(std::string(operation) + ": " + SDL_GetError());
}

struct SdlWindow {
    SDL_Window* handle{};
    bool video_initialized{};
    bool vulkan_loaded{};
    ~SdlWindow() {
        if (handle) SDL_DestroyWindow(handle);
        if (vulkan_loaded) SDL_Vulkan_UnloadLibrary();
        if (video_initialized) SDL_QuitSubSystem(SDL_INIT_VIDEO);
    }
};

std::vector<const char*> get_vulkan_extensions() {
    Uint32 count = 0;
    const char* const* names = SDL_Vulkan_GetInstanceExtensions(&count);
    if (count == 0 || names == nullptr) throw_sdl_error("SDL_Vulkan_GetInstanceExtensions");
    return {names, names + count};
}

void get_pixel_size(SDL_Window* window, std::uint32_t& width, std::uint32_t& height) {
    int pixel_width = 0;
    int pixel_height = 0;
    if (!SDL_GetWindowSizeInPixels(window, &pixel_width, &pixel_height))
        throw_sdl_error("SDL_GetWindowSizeInPixels");
    width = pixel_width > 0 ? static_cast<std::uint32_t>(pixel_width) : 0U;
    height = pixel_height > 0 ? static_cast<std::uint32_t>(pixel_height) : 0U;
}
} // namespace

int run_sdl_viewer(const std::string& title, const bsp::TriangleMesh& mesh,
                   const model::SceneMaterialTextures& textures,
                   std::shared_ptr<const bsp::Map> collision_map) {
    SdlWindow window;
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) throw_sdl_error("SDL_InitSubSystem(SDL_INIT_VIDEO)");
    window.video_initialized = true;
    if (!SDL_Vulkan_LoadLibrary(nullptr)) throw_sdl_error("SDL_Vulkan_LoadLibrary");
    window.vulkan_loaded = true;
    window.handle = SDL_CreateWindow(title.c_str(), 1280, 720,
        SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!window.handle) throw_sdl_error("SDL_CreateWindow(Vulkan)");

    const auto extensions = get_vulkan_extensions();
    const render::VulkanContext context(extensions, [&window](VkInstance instance) {
        VkSurfaceKHR surface = VK_NULL_HANDLE;
        if (!SDL_Vulkan_CreateSurface(window.handle, instance, nullptr, &surface))
            throw_sdl_error("SDL_Vulkan_CreateSurface");
        return surface;
    });
    std::uint32_t pixel_width = 0;
    std::uint32_t pixel_height = 0;
    get_pixel_size(window.handle, pixel_width, pixel_height);
    if (pixel_width == 0 || pixel_height == 0) throw std::runtime_error("new Vulkan window has zero drawable size");

    std::cout << "[Renderer] Backend: Vulkan Realtime\n"
              << "[Renderer] Device: " << context.device_name() << '\n'
              << "[Renderer] API version: " << VK_VERSION_MAJOR(context.api_version()) << '.'
              << VK_VERSION_MINOR(context.api_version()) << '.' << VK_VERSION_PATCH(context.api_version()) << '\n'
              << "[Renderer] Graphics queue family: " << context.graphics_queue_family() << '\n'
              << "[Renderer] Present queue family: " << context.present_queue_family() << '\n';
    render::RealtimeRenderer renderer(context, mesh, textures, pixel_width, pixel_height);

    player::Controller player_controller;
    std::vector<bsp::PlayerSpawnPoint> spawn_points;
    if (collision_map) spawn_points = collision_map->player_spawn_points();
    render::OrbitCamera camera;
    render::OrbitCamera saved_orbit_camera;
    player::State player_state;
    float player_pitch = 0.0F;
    float last_player_mouse_x = 0.0F;
    float last_player_mouse_y = 0.0F;
    bool have_player_mouse_position = false;
    bool player_mode = false;
    bool dragging = false;
    bool minimized = false;
    bool focused = true;
    float last_mouse_x = 0.0F;
    float last_mouse_y = 0.0F;
    const auto update_player_camera = [&] {
        camera.first_person = true;
        camera.position = player_state.origin;
        camera.position[2] += 64.0F;
        camera.yaw_degrees = player_state.yaw_degrees;
        camera.elevation_degrees = player_pitch;
        camera.zoom = 1.0F;
    };

    int result = 0;
    auto last_tick = std::chrono::steady_clock::now();
    auto fps_window_start = last_tick;
    std::uint32_t presented_frames = 0;
    while (result == 0) {
        float mouse_dx = 0.0F;
        float mouse_dy = 0.0F;
        SDL_Event event{};
        while (SDL_PollEvent(&event)) {
            if (event.type == SDL_EVENT_QUIT || event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) {
                result = 1;
            } else if (event.type == SDL_EVENT_WINDOW_MINIMIZED) {
                minimized = true;
            } else if (event.type == SDL_EVENT_WINDOW_RESTORED || event.type == SDL_EVENT_WINDOW_MAXIMIZED) {
                minimized = false;
                last_tick = std::chrono::steady_clock::now();
            } else if (event.type == SDL_EVENT_WINDOW_FOCUS_LOST) {
                focused = false;
                if (player_mode) (void)SDL_SetWindowRelativeMouseMode(window.handle, false);
            } else if (event.type == SDL_EVENT_WINDOW_FOCUS_GAINED) {
                focused = true;
                if (player_mode && !SDL_SetWindowRelativeMouseMode(window.handle, true))
                    throw_sdl_error("SDL_SetWindowRelativeMouseMode");
            } else if (event.type == SDL_EVENT_WINDOW_RESIZED || event.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED) {
                get_pixel_size(window.handle, pixel_width, pixel_height);
                minimized = pixel_width == 0 || pixel_height == 0;
            } else if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat) {
                if (event.key.key == SDLK_ESCAPE || event.key.key == SDLK_Q) {
                    result = 1;
                } else if (event.key.key == SDLK_P) {
                    if (!player_mode && !spawn_points.empty()) {
                        saved_orbit_camera = camera;
                        player_state = player_controller.spawn_at(spawn_points.front());
                        player_pitch = 0.0F;
                        player_mode = true;
                        if (focused && !SDL_SetWindowRelativeMouseMode(window.handle, true))
                            throw_sdl_error("SDL_SetWindowRelativeMouseMode");
                        SDL_GetRelativeMouseState(nullptr, nullptr);
                        (void)SDL_GetMouseState(&last_player_mouse_x, &last_player_mouse_y);
                        have_player_mouse_position = true;
                        update_player_camera();
                    } else if (player_mode) {
                        player_mode = false;
                        (void)SDL_SetWindowRelativeMouseMode(window.handle, false);
                        camera = saved_orbit_camera;
                    }
                } else if (event.key.key == SDLK_R) {
                    if (player_mode && !spawn_points.empty()) {
                        player_state = player_controller.spawn_at(spawn_points.front());
                        player_pitch = 0.0F;
                        update_player_camera();
                    } else {
                        camera = {};
                    }
                }
            } else if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN && event.button.button == SDL_BUTTON_LEFT && !player_mode) {
                dragging = true;
                last_mouse_x = event.button.x;
                last_mouse_y = event.button.y;
            } else if (event.type == SDL_EVENT_MOUSE_BUTTON_UP && event.button.button == SDL_BUTTON_LEFT) {
                dragging = false;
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
                mouse_dx += dx;
                mouse_dy += dy;
            } else if (event.type == SDL_EVENT_MOUSE_MOTION && dragging) {
                const float dx = event.motion.x - last_mouse_x;
                const float dy = event.motion.y - last_mouse_y;
                last_mouse_x = event.motion.x;
                last_mouse_y = event.motion.y;
                camera.yaw_degrees += dx * 0.45F;
                camera.elevation_degrees = std::clamp(camera.elevation_degrees + dy * 0.35F, 5.0F, 85.0F);
            } else if (event.type == SDL_EVENT_MOUSE_WHEEL && !player_mode) {
                camera.zoom = std::clamp(camera.zoom * std::exp(event.wheel.y * 0.12F), 0.1F, 12.0F);
            }
        }
        if (result != 0) break;
        if (minimized || pixel_width == 0 || pixel_height == 0) {
            SDL_Delay(50);
            last_tick = std::chrono::steady_clock::now();
            continue;
        }
        get_pixel_size(window.handle, pixel_width, pixel_height);
        minimized = pixel_width == 0 || pixel_height == 0;
        if (minimized) continue;

        const auto now = std::chrono::steady_clock::now();
        const float delta_seconds = std::min(0.1F, std::chrono::duration<float>(now - last_tick).count());
        last_tick = now;
        if (player_mode) {
            float relative_x = 0.0F;
            float relative_y = 0.0F;
            if (focused) (void)SDL_GetRelativeMouseState(&relative_x, &relative_y);
            if (relative_x != 0.0F || relative_y != 0.0F) {
                mouse_dx = relative_x;
                mouse_dy = relative_y;
            }
            if (mouse_dx != 0.0F || mouse_dy != 0.0F) {
                player_state.yaw_degrees += mouse_dx * 0.12F;
                player_pitch = std::clamp(player_pitch - mouse_dy * 0.12F, -85.0F, 85.0F);
                update_player_camera();
            }
            if (collision_map) {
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
                    player_state.yaw_degrees += turn * 100.0F * delta_seconds;
                    player_pitch = std::clamp(player_pitch + look * 80.0F * delta_seconds, -85.0F, 85.0F);
                    update_player_camera();
                }
                const player::Input input{
                    static_cast<float>(pressed(SDL_SCANCODE_W)) - static_cast<float>(pressed(SDL_SCANCODE_S)),
                    static_cast<float>(pressed(SDL_SCANCODE_D)) - static_cast<float>(pressed(SDL_SCANCODE_A)),
                    pressed(SDL_SCANCODE_SPACE)};
                player_controller.update(*collision_map, player_state, input, delta_seconds);
                update_player_camera();
            }
        }

        if (renderer.draw(camera, pixel_width, pixel_height)) ++presented_frames;
        const auto fps_now = std::chrono::steady_clock::now();
        const double fps_elapsed = std::chrono::duration<double>(fps_now - fps_window_start).count();
        if (fps_elapsed >= 0.4) {
            const double fps = static_cast<double>(presented_frames) / fps_elapsed;
            const double frame_ms = presented_frames == 0 ? 0.0 : 1000.0 / fps;
            const auto title_text = title + " | " + std::to_string(static_cast<unsigned>(std::lround(fps))) +
                " FPS | " + std::to_string(frame_ms).substr(0, 5) + " ms";
            SDL_SetWindowTitle(window.handle, title_text.c_str());
            presented_frames = 0;
            fps_window_start = fps_now;
        }
    }
    if (player_mode) (void)SDL_SetWindowRelativeMouseMode(window.handle, false);
    return 0;
}

} // namespace libresource::app
