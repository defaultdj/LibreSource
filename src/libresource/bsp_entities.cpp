#include "bsp_entities.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <unordered_set>

namespace libresource::bsp {
namespace {
using namespace std::string_view_literals;

std::string lower(std::string_view text) {
    std::string result(text);
    for (auto& c : result)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return result;
}

std::string_view trim(std::string_view text) {
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == text.npos) return {};
    return text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
}

template<class T>
bool number(std::string_view text, T& value) {
    text = trim(text);
    if (text.empty()) return false;
    T result{};
    const auto end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, result);
    if (parsed.ec != std::errc{} || parsed.ptr != end || !std::isfinite(result)) return false;
    value = result;
    return true;
}

bool vector3(std::string_view text, runtime::Position& out) {
    if (text.empty()) return true;
    for (auto& value : out) {
        text = trim(text);
        const auto token = text.substr(0, text.find_first_of(" \t\r\n"));
        if (!number(token, value)) return false;
        text.remove_prefix(token.size());
    }
    return trim(text).empty();
}

bool drawable(std::string_view type) {
    constexpr std::array classes{
        "func_brush"sv, "func_lod"sv, "func_wall"sv, "func_wall_toggle"sv, "func_illusionary"sv,
        "func_breakable"sv, "func_breakable_surf"sv, "func_physbox"sv, "func_door"sv,
        "func_door_rotating"sv, "func_button"sv, "func_rot_button"sv, "func_rotating"sv,
        "func_tracktrain"sv, "func_train"sv, "func_movelinear"sv, "func_conveyor"sv,
        "func_plat"sv, "func_platrot"sv, "func_tank"sv, "func_water_analog"sv
    };
    return std::find(classes.begin(), classes.end(), type) != classes.end();
}

void map_spawn_event(std::string_view text, std::vector<runtime::Event>& events) {
    const char separator = text.find('\x1b') == text.npos ? ',' : '\x1b';
    std::array<std::string_view, 5> fields{};
    for (std::size_t i = 0; i < 4; ++i) {
        const auto end = text.find(separator);
        if (end == text.npos) return;
        fields[i] = trim(text.substr(0, end));
        text.remove_prefix(end + 1);
    }
    fields[4] = trim(text);
    runtime::Event event;
    int count{};
    if (fields[0].empty() || !number(fields[3], event.time) || event.time < 0 ||
        !number(fields[4], count) || count == 0 || count < -1) return;
    const auto input = lower(fields[1]);
    if (input == "enable") event.input = runtime::Input::enable;
    else if (input == "disable") event.input = runtime::Input::disable;
    else if (input == "toggle") event.input = runtime::Input::toggle;
    else if (input == "kill") event.input = runtime::Input::kill;
    else return;
    event.target = lower(fields[0]);
    events.push_back(std::move(event));
}
} // namespace

std::vector<BrushBinding> load_entities(const Map& map, runtime::EntityWorld& world,
                                       std::vector<StaticPropInstance>& models,
                                       std::stop_token cancellation) {
    std::vector<BrushBinding> bindings;
    std::vector<runtime::Event> events;
    // Area-portal window targets are visibility proxies. Drawing them as ordinary
    // brushes permanently seals openings even when the camera is right beside them.
    std::unordered_set<std::string> proxies;
    for (const auto& source : map.entities()) {
        if (cancellation.stop_requested()) throw std::runtime_error("BSP entity loading cancelled");
        if (lower(source.value("classname")) == "func_areaportalwindow") {
            auto target = lower(source.value("target"));
            if (!target.empty()) proxies.insert(std::move(target));
        }
    }
    for (const auto& source : map.entities()) {
        if (cancellation.stop_requested()) throw std::runtime_error("BSP entity loading cancelled");
        runtime::Entity entity;
        std::string_view model, origin, angles, angle, global_state;
        int flags{}, disabled{}, mode{}, alpha{255}, skin{};
        bool rigid = true;
        for (const auto& [key, value] : source.properties) {
            const auto k = lower(key);
            if (k == "classname") entity.type = lower(value);
            else if (k == "targetname") entity.name = lower(value);
            else if (k == "origin") origin = value;
            else if (k == "angles") angles = value;
            else if (k == "angle") angle = value;
            else if (k == "skin") number(value, skin);
            else if (k == "parentname" || k == "defaultanim") rigid &= value.empty();
            else if (k == "modelscale") {
                float scale{};
                rigid &= number(value, scale) && scale == 1.0F;
            } else if (k == "globalstate") global_state = trim(value);
            else if (k == "model") model = trim(value);
            else if (k == "startdisabled") number(value, disabled);
            else if (k == "spawnflags") number(value, flags);
            else if (k == "rendermode") number(value, mode);
            else if (k == "renderamt") number(value, alpha);
            else if (k == "disappeardist") number(value, entity.visible_distance);
        }
        const bool valid = vector3(origin, entity.origin) && vector3(angles, entity.angles) &&
            (!angles.empty() || angle.empty() || number(angle, entity.angles[1]));
        if (!valid) {
            entity.origin = {};
            entity.angles = {};
        }
        if (entity.type != "func_lod") entity.visible_distance = 0;
        entity.enabled = !disabled && !(entity.type == "func_wall_toggle" && (flags & 1));
        // Buttons, doors and platforms stay in their authored poses until motion is simulated.
        if (drawable(entity.type))
            entity.hide_when_disabled = entity.type == "func_brush" || entity.type == "func_wall_toggle" ||
                                        entity.type == "func_lod" || entity.type == "func_illusionary";
        if (entity.type == "logic_auto" && entity.enabled && global_state.empty()) {
            for (const auto& [key, value] : source.outputs)
                if (lower(key) == "onmapspawn") map_spawn_event(value, events);
        }
        std::uint32_t index{};
        const bool renderable = valid && mode != 10 && (mode == 0 || alpha > 0);
        const bool place = renderable && rigid && entity.type == "prop_dynamic" &&
            model.starts_with("models/") && model.ends_with(".mdl") && model.find("..") == model.npos;
        const bool attach = renderable && model.starts_with('*') && number(model.substr(1), index) &&
            index && drawable(entity.type) && !(entity.type == "func_brush" && proxies.contains(entity.name));
        const auto id = world.add(std::move(entity));
        if (place) {
            const auto& placed = world.get(id);
            models.push_back({std::string(model), placed.origin, placed.angles, skin, {}, id});
        }
        if (attach) bindings.push_back({index, id});
    }
    world.start(std::move(events));
    return bindings;
}
} // namespace libresource::bsp
