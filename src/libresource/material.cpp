#include "libresource/material/keyvalues.hpp"

#include <cctype>
#include <stdexcept>
#include <string>
#include <utility>

namespace libresource::material {
namespace {
enum class TokenKind { text, open, close, end };
struct Token { TokenKind kind; std::string text; };

class Lexer {
public:
    explicit Lexer(std::string_view input) : input_(input) {
        if (input_.starts_with("\xef\xbb\xbf")) position_ = 3;
    }
    Token next() {
        skip_space_and_comments();
        if (position_ == input_.size()) return {TokenKind::end, {}};
        if (input_[position_] == '{') { ++position_; return {TokenKind::open, "{"}; }
        if (input_[position_] == '}') { ++position_; return {TokenKind::close, "}"}; }
        if (input_[position_] == '"') return quoted();
        const auto start = position_;
        while (position_ < input_.size() && !std::isspace(static_cast<unsigned char>(input_[position_])) &&
               input_[position_] != '{' && input_[position_] != '}') ++position_;
        if (start == position_) throw std::runtime_error("invalid KeyValues token");
        return {TokenKind::text, std::string(input_.substr(start, position_ - start))};
    }
private:
    void skip_space_and_comments() {
        for (;;) {
            while (position_ < input_.size() && std::isspace(static_cast<unsigned char>(input_[position_]))) ++position_;
            if (position_ + 1 >= input_.size() || input_[position_] != '/') return;
            if (input_[position_ + 1] == '/') {
                position_ += 2;
                while (position_ < input_.size() && input_[position_] != '\n') ++position_;
                continue;
            }
            if (input_[position_ + 1] == '*') {
                position_ += 2;
                const auto end = input_.find("*/", position_);
                if (end == std::string_view::npos) throw std::runtime_error("unterminated KeyValues block comment");
                position_ = end + 2;
                continue;
            }
            return;
        }
    }
    Token quoted() {
        ++position_;
        std::string result;
        while (position_ < input_.size()) {
            const char ch = input_[position_++];
            if (ch == '"') return {TokenKind::text, std::move(result)};
            if (ch != '\\') { result.push_back(ch); continue; }
            if (position_ == input_.size()) throw std::runtime_error("trailing escape in KeyValues string");
            const char escaped = input_[position_++];
            switch (escaped) {
            case 'n': result.push_back('\n'); break;
            case 't': result.push_back('\t'); break;
            case '"': result.push_back('"'); break;
            case '\\': result.push_back('\\'); break;
            default: result.push_back('\\'); result.push_back(escaped); break;
            }
        }
        throw std::runtime_error("unterminated quoted KeyValues string");
    }
    std::string_view input_;
    std::size_t position_{};
};

bool equal_case_insensitive(std::string_view lhs, std::string_view rhs) {
    if (lhs.size() != rhs.size()) return false;
    for (std::size_t i = 0; i < lhs.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(lhs[i])) != std::tolower(static_cast<unsigned char>(rhs[i]))) return false;
    return true;
}

std::vector<KeyValue> parse_entries(Lexer& lexer, bool nested, unsigned depth) {
    if (depth > 256) throw std::runtime_error("KeyValues nesting exceeds 256 levels");
    std::vector<KeyValue> entries;
    for (;;) {
        auto key = lexer.next();
        if (key.kind == TokenKind::end) {
            if (nested) throw std::runtime_error("unterminated KeyValues object");
            return entries;
        }
        if (key.kind == TokenKind::close) {
            if (!nested) throw std::runtime_error("unexpected closing brace in KeyValues");
            return entries;
        }
        if (key.kind != TokenKind::text) throw std::runtime_error("expected KeyValues key");
        auto value = lexer.next();
        if (value.kind == TokenKind::open) {
            KeyValue node;
            node.key = std::move(key.text);
            node.object = true;
            node.children = parse_entries(lexer, true, depth + 1);
            entries.push_back(std::move(node));
        } else if (value.kind == TokenKind::text) {
            entries.push_back({std::move(key.text), std::move(value.text), {}, false});
        } else {
            throw std::runtime_error("expected value or object after KeyValues key '" + key.text + "'");
        }
    }
}

const KeyValue* find_recursive(const std::vector<KeyValue>& entries, std::string_view key) noexcept {
    for (const auto& entry : entries) {
        if (equal_case_insensitive(entry.key, key)) return &entry;
        if (const auto* found = find_recursive(entry.children, key)) return found;
    }
    return nullptr;
}
} // namespace

KeyValues KeyValues::parse(std::string_view source) {
    Lexer lexer(source);
    KeyValues result;
    result.entries_ = parse_entries(lexer, false, 0);
    return result;
}

const KeyValue* KeyValues::find(std::string_view key) const noexcept {
    return find_recursive(entries_, key);
}

std::string KeyValues::shader_name() const {
    for (const auto& entry : entries_) if (entry.is_object()) return entry.key;
    return {};
}

std::string KeyValues::base_texture() const {
    const auto* texture = find("$basetexture");
    return texture && !texture->is_object() ? texture->value : std::string{};
}

} // namespace libresource::material
