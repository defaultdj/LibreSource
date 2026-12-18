#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace libresource::material {

struct KeyValue {
    std::string key;
    std::string value;
    std::vector<KeyValue> children;
    bool object{};
    [[nodiscard]] bool is_object() const noexcept { return object; }
};

class KeyValues {
public:
    static KeyValues parse(std::string_view source);
    [[nodiscard]] const std::vector<KeyValue>& entries() const noexcept { return entries_; }
    [[nodiscard]] const KeyValue* find(std::string_view key) const noexcept;
    [[nodiscard]] std::string shader_name() const;
    [[nodiscard]] std::string base_texture() const;

private:
    std::vector<KeyValue> entries_;
};

} // namespace libresource::material
