#pragma once

#include "libresource/bsp/map.hpp"
#include "libresource/runtime/entities.hpp"

namespace libresource::bsp {

struct BrushBinding {
    std::uint32_t model{};
    runtime::EntityId entity{};
};

// Translate Source-specific keys into scene state without interpreting arbitrary commands.
std::vector<BrushBinding> load_entities(const Map& map, runtime::EntityWorld& world,
                                       std::vector<StaticPropInstance>& models,
                                       std::stop_token cancellation);

} // namespace libresource::bsp
