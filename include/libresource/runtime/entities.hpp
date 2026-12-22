#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace libresource::runtime {

// IDs are stable for the lifetime of a loaded scene. Zero denotes unowned geometry.
using EntityId = std::uint32_t;
using Position = std::array<float, 3>;

struct Entity {
    std::string type;
    std::string name;
    Position origin{}, angles{};
    Position center{};
    float visible_distance{};
    bool enabled{true};
    bool alive{true};
    // Deactivating a moving object can stop it without hiding its geometry.
    bool hide_when_disabled{true};
};

enum class Input { enable, disable, toggle, kill };

struct Event {
    double time{};
    std::string target;
    Input input{};
};

class EntityWorld {
public:
    EntityId add(Entity entity);
    [[nodiscard]] std::size_t size() const { return entities_.size(); }
    [[nodiscard]] const Entity& get(EntityId id) const;
    void set_center(EntityId id, Position center);
    [[nodiscard]] bool visible(EntityId id, const Position* eye) const;
    // Names can identify a group. Killing an entity never recycles its ID.
    std::size_t send(const std::string& name, Input input);
    void start(std::vector<Event> events);
    void advance(double seconds);
    [[nodiscard]] std::size_t pending() const { return events_.size() - next_; }

private:
    std::vector<Entity> entities_;
    std::unordered_map<std::string, std::vector<EntityId>> names_;
    std::vector<Event> events_;
    std::size_t next_{};
    double time_{};
};

} // namespace libresource::runtime
