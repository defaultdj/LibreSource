#include "libresource/runtime/entities.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <utility>

namespace libresource::runtime {

EntityId EntityWorld::add(Entity entity) {
    if (entities_.size() >= std::numeric_limits<EntityId>::max())
        throw std::length_error("too many scene entities");
    entities_.push_back(std::move(entity));
    const auto id = static_cast<EntityId>(entities_.size());
    if (!entities_.back().name.empty()) names_[entities_.back().name].push_back(id);
    return id;
}

const Entity& EntityWorld::get(EntityId id) const {
    if (!id) throw std::out_of_range("invalid scene entity ID");
    return entities_.at(id - 1);
}

void EntityWorld::set_center(EntityId id, Position center) {
    entities_.at(id - 1).center = center;
}

bool EntityWorld::visible(EntityId id, const Position* eye) const {
    if (!id) return true;
    const auto& entity = get(id);
    if (!entity.alive || (!entity.enabled && entity.hide_when_disabled)) return false;
    if (!eye || entity.visible_distance <= 0) return true;
    double squared = 0;
    for (std::size_t i = 0; i < 3; ++i) {
        const double delta = static_cast<double>((*eye)[i]) - entity.center[i];
        squared += delta * delta;
    }
    return squared <= static_cast<double>(entity.visible_distance) * entity.visible_distance;
}

std::size_t EntityWorld::send(const std::string& name, Input input) {
    const auto found = names_.find(name);
    if (found == names_.end()) return 0;
    std::size_t delivered = 0;
    for (auto id : found->second) {
        auto& entity = entities_[id - 1];
        if (!entity.alive) continue;
        switch (input) {
        case Input::enable: entity.enabled = true; break;
        case Input::disable: entity.enabled = false; break;
        case Input::toggle: entity.enabled = !entity.enabled; break;
        case Input::kill: entity.alive = false; break;
        }
        ++delivered;
    }
    return delivered;
}

void EntityWorld::start(std::vector<Event> events) {
    for (const auto& event : events)
        if (!std::isfinite(event.time) || event.time < 0) throw std::invalid_argument("invalid entity event time");
    std::stable_sort(events.begin(), events.end(), [](const Event& a, const Event& b) { return a.time < b.time; });
    events_ = std::move(events);
    next_ = 0;
    time_ = 0;
    advance(0);
}

void EntityWorld::advance(double seconds) {
    if (seconds < 0 || !std::isfinite(seconds)) throw std::invalid_argument("invalid simulation step");
    time_ += seconds;
    while (next_ < events_.size() && events_[next_].time <= time_) {
        const auto& event = events_[next_++];
        send(event.target, event.input);
    }
}

} // namespace libresource::runtime
