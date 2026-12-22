#include "libresource/app/sdl_viewer.hpp"

#include "libresource/player/controller.hpp"
#include "libresource/render/realtime_renderer.hpp"
#include "libresource/render/vulkan_context.hpp"

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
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

bool env_enabled(const char* name, bool fallback = false) {
    const char* value = std::getenv(name);
    if (!value) return fallback;
    return std::string_view(value) != "0" && std::string_view(value) != "false" &&
           std::string_view(value) != "off";
}

std::uint32_t max_fps_limit() {
    const char* value = std::getenv("LIBRESOURCE_MAX_FPS");
    if (!value || !*value) return 0;
    unsigned parsed = 0;
    const std::string_view text(value);
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), parsed);
    if (error != std::errc{} || end != text.data() + text.size() || parsed > 1000U) {
        std::cerr << "[Renderer] Ignoring invalid LIBRESOURCE_MAX_FPS='" << value << "' (expected 0..1000)\n";
        return 0;
    }
    return parsed;
}

class FramePacer {
public:
    using Clock = std::chrono::steady_clock;
    using FloatingTimePoint = std::chrono::time_point<Clock, std::chrono::duration<double>>;

    explicit FramePacer(std::uint32_t limit) : limit_(limit), period_(limit ? 1.0 / limit : 0.0) {
        reset();
    }

    void reset() noexcept {
        deadline_ = now();
        overshoot_estimate_ = 0.00005;
    }

    struct Result { double sleep_overshoot_seconds{}; std::uint64_t missed_deadlines{}; };

    Result wait() {
        if (limit_ == 0) return {};
        deadline_ += std::chrono::duration<double>(period_);
        constexpr double fine_window = 0.00012;
        auto current = now();
        if (current < deadline_) {
            const double lead = std::clamp(overshoot_estimate_, 0.0, fine_window);
            const auto coarse_deadline = deadline_ - std::chrono::duration<double>(lead);
            if (current < coarse_deadline) std::this_thread::sleep_until(coarse_deadline);
            // The active wait is deliberately bounded to at most the fine window
            // after the coarse sleep target. No whole-frame busy wait is used.
            current = now();
            while (current < deadline_ && (deadline_ - current).count() <= fine_window) {
                std::this_thread::yield();
                current = now();
            }
            if (current < deadline_) std::this_thread::sleep_until(deadline_);
        }
        current = now();
        const double overshoot = std::max(0.0, (current - deadline_).count());
        overshoot_estimate_ = std::clamp(overshoot_estimate_ * 0.9 + overshoot * 0.1, 0.0, 0.01);
        std::uint64_t missed = 0;
        const double late = (current - deadline_).count();
        if (late >= period_) {
            missed = static_cast<std::uint64_t>(late / period_);
            deadline_ += std::chrono::duration<double>(period_ * static_cast<double>(missed));
        }
        return {overshoot, missed};
    }

private:
    static FloatingTimePoint now() noexcept {
        return std::chrono::time_point_cast<std::chrono::duration<double>>(Clock::now());
    }

    std::uint32_t limit_{};
    double period_{};
    double overshoot_estimate_{};
    FloatingTimePoint deadline_{};
};

class PacingIntervals {
public:
    static constexpr std::size_t capacity = 4096;
    void record(double seconds) noexcept {
        if (!std::isfinite(seconds) || seconds < 0.0) return;
        values_[next_] = seconds * 1000.0;
        next_ = (next_ + 1) % capacity;
        count_ = std::min(count_ + 1, capacity);
    }
    void reset() noexcept { count_ = 0; next_ = 0; }
    struct Summary {
        double mean{};
        double median{};
        double p95{};
        double p99{};
        double maximum{};
        std::size_t samples{};
    };
    [[nodiscard]] Summary summary() const {
        Summary result;
        result.samples = count_;
        if (count_ == 0) return result;
        auto sorted = values_;
        std::sort(sorted.begin(), sorted.begin() + static_cast<std::ptrdiff_t>(count_));
        double total = 0.0;
        for (std::size_t i = 0; i < count_; ++i) total += sorted[i];
        const auto at = [&](double percentile) {
            const auto index = static_cast<std::size_t>(
                std::ceil(percentile * static_cast<double>(count_))) - 1;
            return sorted[std::min(index, count_ - 1)];
        };
        result.mean = total / static_cast<double>(count_);
        result.median = at(0.50);
        result.p95 = at(0.95);
        result.p99 = at(0.99);
        result.maximum = sorted[count_ - 1];
        return result;
    }
private:
    std::array<double, capacity> values_{};
    std::size_t count_{};
    std::size_t next_{};
};

float env_float_range(const char* name, float fallback, float minimum, float maximum) {
    const char* text = std::getenv(name);
    if (!text || !*text) return fallback;
    float value = 0.0F;
    const std::string_view view(text);
    const auto [end, error] = std::from_chars(view.data(), view.data() + view.size(), value);
    if (error != std::errc{} || end != view.data() + view.size() || !std::isfinite(value) ||
        value < minimum || value > maximum) {
        std::cerr << "[Player] Ignoring invalid " << name << "='" << text << "' (expected "
                  << minimum << ".." << maximum << ")\n";
        return fallback;
    }
    return value;
}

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

std::string_view window_event_name(Uint32 type) {
    switch (type) {
    case SDL_EVENT_WINDOW_RESIZED: return "RESIZED";
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED: return "PIXEL_SIZE_CHANGED";
    case SDL_EVENT_WINDOW_MINIMIZED: return "MINIMIZED";
    case SDL_EVENT_WINDOW_RESTORED: return "RESTORED";
    case SDL_EVENT_WINDOW_MAXIMIZED: return "MAXIMIZED";
    case SDL_EVENT_WINDOW_FOCUS_GAINED: return "FOCUS_GAINED";
    case SDL_EVENT_WINDOW_FOCUS_LOST: return "FOCUS_LOST";
    case SDL_EVENT_WINDOW_MOUSE_ENTER: return "MOUSE_ENTER";
    case SDL_EVENT_WINDOW_MOUSE_LEAVE: return "MOUSE_LEAVE";
    default: return "OTHER";
    }
}

void log_window_size(SDL_Window* window, const char* reason) {
    int logical_width = 0;
    int logical_height = 0;
    int pixel_width = 0;
    int pixel_height = 0;
    if (!SDL_GetWindowSize(window, &logical_width, &logical_height) ||
        !SDL_GetWindowSizeInPixels(window, &pixel_width, &pixel_height)) {
        std::cerr << "[Window] " << reason << ": SDL size query failed: " << SDL_GetError() << '\n';
        return;
    }
    std::cerr << "[Window] " << reason << " logical=" << logical_width << 'x' << logical_height
              << " pixels=" << pixel_width << 'x' << pixel_height << '\n';
}

bool request_relative_mouse(SDL_Window* window, bool enabled, bool debug) {
    const bool set_succeeded = SDL_SetWindowRelativeMouseMode(window, enabled);
    if (!set_succeeded)
        std::cerr << "[Input] SDL_SetWindowRelativeMouseMode(" << (enabled ? "on" : "off")
                  << ") failed: " << SDL_GetError() << '\n';
    const bool actual = SDL_GetWindowRelativeMouseMode(window);
    if (debug || actual != enabled)
        std::cerr << "[Input] relative mouse requested=" << (enabled ? "on" : "off")
                  << " actual=" << (actual ? "on" : "off") << '\n';
    if (actual != enabled)
        std::cerr << "[Input] SDL relative mode did not take effect; using focused-window motion fallback\n";
    // Drain motion accumulated by the old mode to prevent a view jump.
    (void)SDL_GetRelativeMouseState(nullptr, nullptr);
    return actual == enabled;
}

void clear_mouse_deltas() {
    (void)SDL_GetRelativeMouseState(nullptr, nullptr);
}

std::string format_player_diagnostic(const player::State& state, bool noclip,
                                     float forward, float side) {
    std::ostringstream output;
    output << std::fixed << std::setprecision(2);
    const auto collision_line = [&](const char* label, const player::CollisionDebug& collision) {
        output << '[' << label << "] brush=";
        if (collision.brush_index == UINT32_MAX) output << "none";
        else output << collision.brush_index;
        output << " contents=0x" << std::hex << collision.contents << std::dec
               << " normal=(" << collision.normal[0] << ',' << collision.normal[1] << ',' << collision.normal[2]
               << ") fraction=" << collision.fraction
               << " start_solid=" << (collision.start_solid ? "true" : "false") << '\n';
    };
    output << "[Player] pos=(" << state.origin[0] << ',' << state.origin[1] << ',' << state.origin[2]
           << ") vel=(" << state.velocity[0] << ',' << state.velocity[1] << ',' << state.velocity[2]
           << ") grounded=" << (state.grounded ? "true" : "false")
           << " surface=" << player::to_string(state.surface)
           << " mode=" << (noclip ? "noclip" : "player")
           << " horizontal_speed=" << std::hypot(state.velocity[0], state.velocity[1]) << '\n'
           << "[Input] forward=" << forward << " side=" << side
           << " wish_dir=(" << state.wish_direction[0] << ',' << state.wish_direction[1] << ','
           << state.wish_direction[2] << ") wish_velocity=(" << state.wish_velocity[0] << ','
           << state.wish_velocity[1] << ',' << state.wish_velocity[2] << ")\n";
    collision_line("Ground", state.ground_collision);
    collision_line("Blocking", state.blocking_collision);
    collision_line("TraceContact", state.last_collision);
    output << "[Slide] planes=" << state.slide_plane_count << " iterations=" << state.slide_iterations
           << " step=" << player::to_string(state.last_step) << '\n';
    return output.str();
}
} // namespace

int run_sdl_viewer(const std::string& title, const bsp::TriangleMesh& mesh,
                   const model::SceneMaterialTextures& textures,
                   std::shared_ptr<const bsp::Map> collision_map) {
    const bool window_debug = env_enabled("LIBRESOURCE_DEBUG_WINDOW");
    const bool fps_title = env_enabled("LIBRESOURCE_FPS_TITLE", true);
    const bool pacing_debug = env_enabled("LIBRESOURCE_DEBUG_PACING");
    const std::uint32_t fps_limit = max_fps_limit();
    SdlWindow window;
    // Hold our own video reference for standalone bsp-view and nested GUI previews.
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) throw_sdl_error("SDL_InitSubSystem(SDL_INIT_VIDEO)");
    window.video_initialized = true;
    if (window_debug) {
        const char* driver = SDL_GetCurrentVideoDriver();
        std::cerr << "[Window] SDL video driver: " << (driver ? driver : "unknown") << '\n';
    }
    if (!SDL_Vulkan_LoadLibrary(nullptr)) throw_sdl_error("SDL_Vulkan_LoadLibrary");
    window.vulkan_loaded = true;
    window.handle = SDL_CreateWindow(title.c_str(), 1280, 720,
        SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!window.handle) throw_sdl_error("SDL_CreateWindow(Vulkan)");
    if (window_debug) log_window_size(window.handle, "created");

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

    bool show_brushes = true;
    const player::Controller player_controller;
    const auto& movement = player_controller.config();
    render::StepSmoothingConfig step_smoothing;
    step_smoothing.enabled = env_enabled("LIBRESOURCE_STEP_SMOOTHING", true);
    step_smoothing.time_constant_seconds = env_float_range(
        "LIBRESOURCE_STEP_SMOOTHING_TIME", 0.11F, 0.03F, 0.5F);
    step_smoothing.maximum_vertical_offset = movement.step_height * 2.0F;
    render::StepCameraSmoother step_camera_smoother;
    std::vector<bsp::PlayerSpawnPoint> spawn_points;
    if (collision_map) spawn_points = collision_map->player_spawn_points();
    player::State player_state;
    player::State previous_player_state;
    render::OrbitCamera orbit_camera;
    render::OrbitCamera camera;
    const render::OrbitCamera initial_orbit_camera = orbit_camera;
    float player_pitch = 0.0F;
    bool player_mode = false;
    bool noclip = false;
    bool show_player_debug = false;
    bool minimized = false;
    bool keyboard_focus = (SDL_GetWindowFlags(window.handle) & SDL_WINDOW_INPUT_FOCUS) != 0;
    bool mouse_focus = (SDL_GetWindowFlags(window.handle) & SDL_WINDOW_MOUSE_FOCUS) != 0;
    bool relative_mouse = false;
    bool have_absolute_mouse = false;
    float last_absolute_x = 0.0F;
    float last_absolute_y = 0.0F;
    float frame_mouse_dx = 0.0F;
    float frame_mouse_dy = 0.0F;
    bool jump_queued = false;
    player::State last_safe_state = player_state;
    const auto clear_collision_diagnostics = [&] {
        player_state.last_collision = {};
        player_state.ground_collision = {};
        player_state.blocking_collision = {};
        player_state.slide_plane_count = 0;
        player_state.slide_iterations = 0;
    };
    bool orbit_dragging = false;
    float last_orbit_x = 0.0F;
    float last_orbit_y = 0.0F;

    std::array<float, 3> scene_center{};
    if (!mesh.vertices.empty()) {
        std::array<float, 3> low = mesh.vertices.front().position;
        std::array<float, 3> high = low;
        for (const auto& vertex : mesh.vertices)
            for (std::size_t axis = 0; axis < 3; ++axis) {
                low[axis] = std::min(low[axis], vertex.position[axis]);
                high[axis] = std::max(high[axis], vertex.position[axis]);
            }
        for (std::size_t axis = 0; axis < 3; ++axis) scene_center[axis] = (low[axis] + high[axis]) * 0.5F;
    }
    const auto spawn_player = [&] {
        if (!spawn_points.empty()) return player_controller.spawn_at(spawn_points.front());
        player::State state;
        state.origin = {scene_center[0], scene_center[1], scene_center[2] - movement.eye_height};
        return state;
    };
    const auto update_render_camera = [&](float interpolation) {
        if (!player_mode) {
            camera = orbit_camera;
            return;
        }
        camera.first_person = true;
        for (std::size_t axis = 0; axis < 3; ++axis)
            camera.position[axis] = previous_player_state.origin[axis] * (1.0F - interpolation) +
                                    player_state.origin[axis] * interpolation;
        camera.position[2] += movement.eye_height;
        float visual_offset = step_camera_smoother.vertical_offset();
        if (visual_offset != 0.0F && collision_map) {
            const auto physical_eye = camera.position;
            auto visual_eye = physical_eye;
            visual_eye[2] += visual_offset;
            const auto clearance = collision_map->trace_hull(
                physical_eye, visual_eye, {0.0F, 0.0F, 0.0F}, {0.0F, 0.0F, 0.0F},
                bsp::kPlayerCollisionMask, movement.collision_epsilon);
            if (clearance.start_solid) visual_offset = 0.0F;
            else if (clearance.hit) visual_offset = clearance.end_position[2] - physical_eye[2];
            step_camera_smoother.set_vertical_offset(visual_offset, step_smoothing);
        }
        camera.position[2] += visual_offset;
        camera.yaw_degrees = player_state.yaw_degrees;
        camera.elevation_degrees = player_pitch;
        camera.zoom = 1.0F;
    };
    const auto activate_player_mode = [&](bool use_noclip) {
        orbit_camera = camera.first_person ? orbit_camera : camera;
        player_state = spawn_player();
        previous_player_state = player_state;
        last_safe_state = player_state;
        step_camera_smoother.reset();
        jump_queued = false;
        player_mode = true;
        noclip = use_noclip;
        player_pitch = 0.0F;
        frame_mouse_dx = frame_mouse_dy = 0.0F;
        have_absolute_mouse = false;
        if (keyboard_focus) relative_mouse = request_relative_mouse(window.handle, true, window_debug);
        clear_mouse_deltas();
        update_render_camera(1.0F);
        if (use_noclip && spawn_points.empty())
            std::cerr << "[Player] Noclip started at scene bounds center; no recognized spawn is available\n";
    };
    const auto deactivate_player_mode = [&] {
        if (relative_mouse) (void)request_relative_mouse(window.handle, false, window_debug);
        relative_mouse = false;
        player_mode = false;
        noclip = false;
        step_camera_smoother.reset();
        jump_queued = false;
        frame_mouse_dx = frame_mouse_dy = 0.0F;
        have_absolute_mouse = false;
        camera = orbit_camera;
    };

    player::FixedStepAccumulator simulation_clock(movement);
    using Clock = std::chrono::steady_clock;
    auto last_tick_time = Clock::now();
    FramePacer frame_pacer(fps_limit);
    auto fps_window_start = last_tick_time;
    auto pacing_window_start = last_tick_time;
    auto previous_frame_start = last_tick_time;
    bool have_previous_frame_start = false;
    PacingIntervals pacing_intervals;
    std::uint64_t pacing_rendered_frames = 0;
    std::uint64_t pacing_simulation_ticks = 0;
    std::uint64_t pacing_missed_deadlines = 0;
    double pacing_sleep_overshoot_sum = 0.0;
    double pacing_sleep_overshoot_max = 0.0;
    std::uint64_t pacing_wait_samples = 0;
    double pacing_dropped_seconds_start = 0.0;
    const auto reset_pacing_window = [&] {
        pacing_intervals.reset();
        pacing_window_start = Clock::now();
        previous_frame_start = pacing_window_start;
        have_previous_frame_start = false;
        pacing_rendered_frames = 0;
        pacing_simulation_ticks = 0;
        pacing_missed_deadlines = 0;
        pacing_sleep_overshoot_sum = 0.0;
        pacing_sleep_overshoot_max = 0.0;
        pacing_wait_samples = 0;
        pacing_dropped_seconds_start = simulation_clock.dropped_seconds();
    };
    std::uint32_t presented_frames = 0;
    auto last_debug_log = last_tick_time;
    std::string last_player_diagnostic;
    bool print_debug_snapshot = false;
    bool running = true;
    while (running) {
        const auto frame_loop_start = Clock::now();
        SDL_Event event{};
        bool saw_resize_event = false;
        while (SDL_PollEvent(&event)) {
            const auto window_id = SDL_GetWindowID(window.handle);
            if (event.type == SDL_EVENT_QUIT ||
                (event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED && event.window.windowID == window_id)) {
                running = false;
                continue;
            }
            const bool is_window_event = event.type >= SDL_EVENT_WINDOW_FIRST &&
                event.type <= SDL_EVENT_WINDOW_LAST && event.window.windowID == window_id;
            if (is_window_event) {
                const auto name = window_event_name(event.type);
                if (event.type == SDL_EVENT_WINDOW_RESIZED || event.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED) {
                    saw_resize_event = true;
                    if (window_debug) std::cerr << "[Window] event=" << name << '\n';
                } else if (event.type == SDL_EVENT_WINDOW_MINIMIZED) {
                    minimized = true;
                    simulation_clock.reset();
                    step_camera_smoother.reset();
                    previous_player_state = player_state;
                    frame_pacer.reset();
                    reset_pacing_window();
                    last_tick_time = Clock::now();
                    jump_queued = false;
                    if (window_debug) std::cerr << "[Window] event=MINIMIZED\n";
                } else if (event.type == SDL_EVENT_WINDOW_RESTORED || event.type == SDL_EVENT_WINDOW_MAXIMIZED) {
                    minimized = false;
                    simulation_clock.reset();
                    step_camera_smoother.reset();
                    previous_player_state = player_state;
                    frame_pacer.reset();
                    reset_pacing_window();
                    last_tick_time = Clock::now();
                    clear_mouse_deltas();
                    have_absolute_mouse = false;
                    if (player_mode && keyboard_focus) relative_mouse = request_relative_mouse(window.handle, true, window_debug);
                    if (window_debug) std::cerr << "[Window] event=" << name << '\n';
                } else if (event.type == SDL_EVENT_WINDOW_FOCUS_LOST) {
                    keyboard_focus = false;
                    jump_queued = false;
                    step_camera_smoother.reset();
                    previous_player_state = player_state;
                    frame_pacer.reset();
                    reset_pacing_window();
                    frame_mouse_dx = frame_mouse_dy = 0.0F;
                    have_absolute_mouse = false;
                    if (relative_mouse) {
                        (void)request_relative_mouse(window.handle, false, window_debug);
                        relative_mouse = false;
                    }
                    if (window_debug) std::cerr << "[Window] event=FOCUS_LOST\n";
                } else if (event.type == SDL_EVENT_WINDOW_FOCUS_GAINED) {
                    keyboard_focus = true;
                    simulation_clock.reset();
                    step_camera_smoother.reset();
                    previous_player_state = player_state;
                    frame_pacer.reset();
                    reset_pacing_window();
                    last_tick_time = Clock::now();
                    frame_mouse_dx = frame_mouse_dy = 0.0F;
                    have_absolute_mouse = false;
                    clear_mouse_deltas();
                    if (player_mode) relative_mouse = request_relative_mouse(window.handle, true, window_debug);
                    if (window_debug) std::cerr << "[Window] event=FOCUS_GAINED\n";
                } else if (event.type == SDL_EVENT_WINDOW_MOUSE_ENTER) {
                    mouse_focus = true;
                    if (player_mode && keyboard_focus && !relative_mouse)
                        relative_mouse = request_relative_mouse(window.handle, true, window_debug);
                    if (window_debug) std::cerr << "[Window] event=MOUSE_ENTER\n";
                } else if (event.type == SDL_EVENT_WINDOW_MOUSE_LEAVE) {
                    mouse_focus = false;
                    have_absolute_mouse = false;
                    if (window_debug) std::cerr << "[Window] event=MOUSE_LEAVE\n";
                }
            }

            if (event.type == SDL_EVENT_KEY_DOWN && event.key.windowID == window_id && !event.key.repeat && keyboard_focus) {
                if (event.key.key == SDLK_ESCAPE || event.key.key == SDLK_Q) {
                    running = false;
                } else if (event.key.key == SDLK_P) {
                    if (player_mode) deactivate_player_mode();
                    else if (!spawn_points.empty()) activate_player_mode(false);
                    else std::cerr << "[Player] No recognized spawn point; press V for diagnostic noclip\n";
                } else if (event.key.key == SDLK_V) {
                    if (!player_mode) activate_player_mode(true);
                    else if (!noclip) {
                        noclip = true;
                        jump_queued = false;
                        step_camera_smoother.reset();
                        clear_collision_diagnostics();
                        player_state.wish_direction = {};
                        player_state.wish_velocity = {};
                        player_state.velocity = {};
                        player_state.grounded = false;
                        player_state.surface = player::SurfaceState::airborne;
                        std::cerr << "[Player] Noclip enabled; previous collision contacts cleared\n";
                    } else {
                        jump_queued = false;
                        step_camera_smoother.reset();
                        const auto validation = collision_map
                            ? collision_map->trace_hull(player_state.origin, player_state.origin,
                                movement.hull_mins, movement.hull_maxs, bsp::kPlayerCollisionMask,
                                movement.collision_epsilon)
                            : bsp::TraceResult{};
                        if (validation.start_solid) {
                            std::cerr << "[Player] Noclip exit rejected: start_solid brush="
                                      << validation.brush_index << " contents=0x" << std::hex
                                      << validation.contents << std::dec << '\n';
                            if (last_safe_state.origin != player_state.origin) {
                                player_state = last_safe_state;
                                player_state.velocity = {};
                                player_state.grounded = false;
                                clear_collision_diagnostics();
                                player_state.wish_direction = {};
                                player_state.wish_velocity = {};
                                noclip = false;
                                std::cerr << "[Player] Returned to last safe position with velocity cleared\n";
                            } else {
                                std::cerr << "[Player] Still inside solid geometry; remaining in noclip\n";
                            }
                        } else {
                            noclip = false;
                            player_state.velocity = {};
                            player_state.grounded = false;
                            clear_collision_diagnostics();
                            player_state.wish_direction = {};
                            player_state.wish_velocity = {};
                            std::cerr << "[Player] Noclip disabled at a collision-free position\n";
                        }
                    }
                    previous_player_state = player_state;
                } else if (event.key.key == SDLK_F3) {
                    show_player_debug = !show_player_debug;
                    if (show_player_debug) {
                        last_player_diagnostic.clear();
                        last_debug_log = Clock::time_point{};
                    }
                    std::cerr << "[Player] Periodic diagnostics " << (show_player_debug ? "enabled" : "disabled") << '\n';
                } else if (event.key.key == SDLK_F5) {
                    show_brushes = !show_brushes;
                    renderer.show_brush_entities(show_brushes);
                    std::cerr << "[Entities] Entity geometry " << (show_brushes ? "shown" : "hidden") << '\n';
                } else if (event.key.key == SDLK_F4) {
                    print_debug_snapshot = true;
                } else if (event.key.key == SDLK_R && player_mode) {
                    player_state = spawn_player();
                    previous_player_state = player_state;
                    last_safe_state = player_state;
                    step_camera_smoother.reset();
                    jump_queued = false;
                    clear_collision_diagnostics();
                    std::cerr << "[Player] Reset to recognized spawn / scene center\n";
                } else if (event.key.key == SDLK_R) {
                    orbit_camera = initial_orbit_camera;
                    camera = orbit_camera;
                } else if (event.key.key == SDLK_SPACE && player_mode && !noclip) {
                    jump_queued = true;
                }
            } else if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN &&
                       event.button.windowID == SDL_GetWindowID(window.handle)) {
                if (event.button.button == SDL_BUTTON_LEFT && player_mode && keyboard_focus && !relative_mouse) {
                    mouse_focus = true;
                    relative_mouse = request_relative_mouse(window.handle, true, window_debug);
                    frame_mouse_dx = frame_mouse_dy = 0.0F;
                    have_absolute_mouse = false;
                } else if (event.button.button == SDL_BUTTON_LEFT && !player_mode) {
                    orbit_dragging = true;
                    last_orbit_x = event.button.x;
                    last_orbit_y = event.button.y;
                }
            } else if (event.type == SDL_EVENT_MOUSE_BUTTON_UP &&
                       event.button.windowID == SDL_GetWindowID(window.handle) &&
                       event.button.button == SDL_BUTTON_LEFT) {
                orbit_dragging = false;
            } else if (event.type == SDL_EVENT_MOUSE_MOTION &&
                       event.motion.windowID == SDL_GetWindowID(window.handle)) {
                if (player_mode && keyboard_focus && (relative_mouse || mouse_focus)) {
                    if (relative_mouse && SDL_GetWindowRelativeMouseMode(window.handle)) {
                        frame_mouse_dx += event.motion.xrel;
                        frame_mouse_dy += event.motion.yrel;
                    } else {
                        if (have_absolute_mouse) {
                            frame_mouse_dx += event.motion.x - last_absolute_x;
                            frame_mouse_dy += event.motion.y - last_absolute_y;
                        }
                        last_absolute_x = event.motion.x;
                        last_absolute_y = event.motion.y;
                        have_absolute_mouse = true;
                    }
                } else if (!player_mode && orbit_dragging) {
                    orbit_camera.yaw_degrees -= (event.motion.x - last_orbit_x) * 0.45F;
                    orbit_camera.elevation_degrees = std::clamp(
                        orbit_camera.elevation_degrees + (event.motion.y - last_orbit_y) * 0.35F, 5.0F, 85.0F);
                    last_orbit_x = event.motion.x;
                    last_orbit_y = event.motion.y;
                    camera = orbit_camera;
                }
            } else if (event.type == SDL_EVENT_MOUSE_WHEEL && event.wheel.windowID == window_id && !player_mode) {
                orbit_camera.zoom = std::clamp(orbit_camera.zoom * std::exp(event.wheel.y * 0.12F), 0.1F, 12.0F);
                camera = orbit_camera;
            }
        }
        if (!running) break;
        if (saw_resize_event && window_debug) log_window_size(window.handle, "after resize event batch");

        get_pixel_size(window.handle, pixel_width, pixel_height);
        minimized = pixel_width == 0 || pixel_height == 0;
        if (minimized) {
            simulation_clock.reset();
            step_camera_smoother.reset();
            frame_pacer.reset();
            reset_pacing_window();
            last_tick_time = Clock::now();
            SDL_Delay(25);
            continue;
        }
        if (pixel_width == 0 || pixel_height == 0) continue;

        const auto now = Clock::now();
        double elapsed = std::chrono::duration<double>(now - last_tick_time).count();
        last_tick_time = now;
        if (!keyboard_focus || elapsed > movement.max_frame_delta) {
            simulation_clock.reset();
            step_camera_smoother.reset();
            elapsed = 0.0;
            jump_queued = false;
        } else {
            step_camera_smoother.advance(static_cast<float>(elapsed), step_smoothing);
        }
        renderer.entities().advance(elapsed);
        if (player_mode) {
            // Event xrel is authoritative. Drain SDL's accumulated state, but never
            // apply it alongside events (which would double each mouse movement).
            if (relative_mouse) clear_mouse_deltas();
            if (frame_mouse_dx != 0.0F || frame_mouse_dy != 0.0F) {
                player_state.yaw_degrees -= frame_mouse_dx * 0.12F;
                player_pitch = std::clamp(player_pitch - frame_mouse_dy * 0.12F, -85.0F, 85.0F);
            }
        }

        const bool jump_this_frame = jump_queued;
        const bool* keys = keyboard_focus ? SDL_GetKeyboardState(nullptr) : nullptr;
        const auto pressed = [keys](SDL_Scancode scan) { return keys && keys[scan]; };
        const float move_forward = static_cast<float>(pressed(SDL_SCANCODE_W)) -
                                   static_cast<float>(pressed(SDL_SCANCODE_S));
        const float move_right = static_cast<float>(pressed(SDL_SCANCODE_D)) -
                                 static_cast<float>(pressed(SDL_SCANCODE_A));
        const float turn = static_cast<float>(pressed(SDL_SCANCODE_RIGHT)) -
                           static_cast<float>(pressed(SDL_SCANCODE_LEFT));
        const float look = static_cast<float>(pressed(SDL_SCANCODE_UP)) -
                           static_cast<float>(pressed(SDL_SCANCODE_DOWN));
        const float vertical_input = static_cast<float>(pressed(SDL_SCANCODE_SPACE)) -
            static_cast<float>(pressed(SDL_SCANCODE_LCTRL) || pressed(SDL_SCANCODE_RCTRL));
        const bool speed_boost = pressed(SDL_SCANCODE_LSHIFT) || pressed(SDL_SCANCODE_RSHIFT);
        bool consumed_jump = false;
        const bool can_simulate_player = player_mode && (noclip || collision_map != nullptr);
        const auto ticks_run = simulation_clock.advance(elapsed, [&](float dt) {
            if (!can_simulate_player) return;
            player_state.yaw_degrees -= turn * 100.0F * dt;
            player_pitch = std::clamp(player_pitch + look * 80.0F * dt, -85.0F, 85.0F);
            previous_player_state = player_state;
            if (noclip) {
                const float yaw = player_state.yaw_degrees * 0.017453292519943295F;
                const float pitch = player_pitch * 0.017453292519943295F;
                const std::array<float, 3> forward{std::cos(pitch) * std::cos(yaw),
                    std::cos(pitch) * std::sin(yaw), std::sin(pitch)};
                const std::array<float, 3> right{std::sin(yaw), -std::cos(yaw), 0.0F};
                std::array<float, 3> direction{
                    forward[0] * move_forward + right[0] * move_right,
                    forward[1] * move_forward + right[1] * move_right,
                    forward[2] * move_forward + right[2] * move_right + vertical_input};
                const float length = std::sqrt(direction[0] * direction[0] + direction[1] * direction[1] + direction[2] * direction[2]);
                if (length > 1.0F) for (auto& component : direction) component /= length;
                const float speed = speed_boost ? 1200.0F : 400.0F;
                player_state.wish_direction = direction;
                for (std::size_t axis = 0; axis < 3; ++axis) {
                    player_state.wish_velocity[axis] = direction[axis] * speed;
                    player_state.velocity[axis] = direction[axis] * speed;
                    player_state.origin[axis] += player_state.velocity[axis] * dt;
                }
                player_state.grounded = false;
                player_state.surface = player::SurfaceState::airborne;
            } else {
                const auto position_before = player_state.origin;
                const bool grounded_before = player_state.grounded;
                const player::Input input{move_forward, move_right, jump_this_frame && !consumed_jump};
                player_controller.update(*collision_map, player_state, input, dt);
                consumed_jump = consumed_jump || input.jump;
                if (grounded_before && player_state.grounded &&
                    player_state.last_step == player::StepResult::stepped) {
                    const float height_change = player_state.origin[2] - position_before[2];
                    if (std::abs(height_change) > 0.05F &&
                        std::abs(height_change) <= movement.step_height + movement.collision_epsilon)
                        step_camera_smoother.register_step(height_change, step_smoothing);
                }
                if ((!player_state.blocking_collision.hit ||
                     player_state.last_step == player::StepResult::stepped) &&
                    player_state.surface != player::SurfaceState::started_solid)
                    last_safe_state = player_state;
            }
        });
        if (consumed_jump) jump_queued = false;
        if (pacing_debug) pacing_simulation_ticks += ticks_run;
        frame_mouse_dx = frame_mouse_dy = 0.0F;

        const auto alpha = simulation_clock.interpolation_alpha();
        update_render_camera(alpha);
        const std::string diagnostic = (show_player_debug || print_debug_snapshot)
            ? format_player_diagnostic(player_state, noclip, move_forward, move_right) : std::string{};
        if (show_player_debug && now - last_debug_log >= std::chrono::milliseconds(200)) {
            const bool changed = diagnostic != last_player_diagnostic;
            const bool heartbeat = now - last_debug_log >= std::chrono::seconds(2);
            if (changed || heartbeat) {
                std::cerr << diagnostic;
                last_player_diagnostic = diagnostic;
                last_debug_log = now;
            }
        }
        if (print_debug_snapshot) {
            std::cerr << diagnostic;
            if (collision_map) {
                const auto trace = collision_map->trace_hull(player_state.origin, player_state.origin,
                    movement.hull_mins, movement.hull_maxs, bsp::kPlayerCollisionMask, movement.collision_epsilon);
                std::cerr << "[Collision] position probe hit=" << trace.hit
                          << " start_solid=" << trace.start_solid << " brush=";
                if (trace.brush_index == UINT32_MAX) std::cerr << "none";
                else std::cerr << trace.brush_index;
                std::cerr << " contents=0x" << std::hex << trace.contents << std::dec << '\n';
            }
            print_debug_snapshot = false;
        }

        const bool rendered = renderer.draw(camera, pixel_width, pixel_height);
        if (rendered) ++presented_frames;
        const auto fps_now = Clock::now();
        if (pacing_debug) {
            if (have_previous_frame_start)
                pacing_intervals.record(std::chrono::duration<double>(frame_loop_start - previous_frame_start).count());
            previous_frame_start = frame_loop_start;
            have_previous_frame_start = true;
            if (rendered) ++pacing_rendered_frames;
        }
        const double fps_elapsed = std::chrono::duration<double>(fps_now - fps_window_start).count();
        if (fps_title && fps_elapsed >= 0.5) {
            const double fps = static_cast<double>(presented_frames) / fps_elapsed;
            const double frame_ms = presented_frames == 0 ? 0.0 : 1000.0 / fps;
            const auto text = title + " | " + std::to_string(static_cast<unsigned>(std::lround(fps))) +
                              " FPS | " + std::to_string(frame_ms).substr(0, 5) + " ms";
            SDL_SetWindowTitle(window.handle, text.c_str());
            presented_frames = 0;
            fps_window_start = fps_now;
        } else if (!fps_title && fps_elapsed >= 0.5) {
            presented_frames = 0;
            fps_window_start = fps_now;
        }

        if (pacing_debug && fps_now - pacing_window_start >= std::chrono::seconds(3)) {
            const double window_seconds = std::chrono::duration<double>(fps_now - pacing_window_start).count();
            const auto intervals = pacing_intervals.summary();
            const double sleep_avg_ms = pacing_wait_samples == 0 ? 0.0 :
                pacing_sleep_overshoot_sum * 1000.0 / static_cast<double>(pacing_wait_samples);
            const double dropped = simulation_clock.dropped_seconds() - pacing_dropped_seconds_start;
            const auto original_flags = std::cerr.flags();
            const auto original_precision = std::cerr.precision();
            std::cerr << std::fixed << std::setprecision(2)
                      << "[Pacing] limit=" << fps_limit << " frames_ok=" << pacing_rendered_frames
                      << " avg_fps=" << static_cast<double>(pacing_rendered_frames) / window_seconds
                      << " loop_ms(mean/median/p95/p99/max)=" << intervals.mean << '/' << intervals.median
                      << '/' << intervals.p95 << '/' << intervals.p99 << '/' << intervals.maximum
                      << " samples=" << intervals.samples
                      << " sleep_overshoot_ms(avg/max)=" << sleep_avg_ms << '/'
                      << pacing_sleep_overshoot_max * 1000.0
                      << " missed_deadlines=" << pacing_missed_deadlines
                      << " sim_ticks=" << pacing_simulation_ticks
                      << " dropped_sim_s=" << dropped << '\n';
            std::cerr.flags(original_flags);
            std::cerr.precision(original_precision);
            reset_pacing_window();
        }
        const auto pace_result = frame_pacer.wait();
        if (pacing_debug) {
            if (fps_limit > 0) {
                pacing_sleep_overshoot_sum += pace_result.sleep_overshoot_seconds;
                pacing_sleep_overshoot_max = std::max(pacing_sleep_overshoot_max,
                                                      pace_result.sleep_overshoot_seconds);
                ++pacing_wait_samples;
            }
            pacing_missed_deadlines += pace_result.missed_deadlines;
        }
    }
    if (relative_mouse) (void)request_relative_mouse(window.handle, false, window_debug);
    return 0;
}

} // namespace libresource::app
