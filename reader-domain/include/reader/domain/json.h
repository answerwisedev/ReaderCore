#pragma once

#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace reader::domain {

// Minimal JSON value for sync payloads. Numbers keep their original text so a
// payload that is passed through unchanged is never re-formatted; objects keep
// member order (canonical() sorts on output).
class Json {
public:
    enum class Type { Null, Bool, Number, String, Array, Object };
    using Member = std::pair<std::string, Json>;

    Json() = default;
    static Json boolean(bool value);
    static Json number(std::string text);
    static Json string(std::string value);
    static Json array();
    static Json object();

    [[nodiscard]] Type type() const { return type_; }
    [[nodiscard]] bool is_null() const { return type_ == Type::Null; }
    [[nodiscard]] bool is_object() const { return type_ == Type::Object; }
    [[nodiscard]] bool bool_value() const { return bool_; }
    [[nodiscard]] const std::string& text() const { return text_; }  // number text or string value
    [[nodiscard]] double number_value() const;
    [[nodiscard]] const std::vector<Json>& items() const { return items_; }
    [[nodiscard]] const std::vector<Member>& members() const { return members_; }

    // Object access. find() returns nullptr when the member is absent.
    [[nodiscard]] const Json* find(std::string_view key) const;
    void set(std::string key, Json value);
    void push(Json value) { items_.push_back(std::move(value)); }

    // Structural equality: member order is ignored and numbers compare by value
    // (1 == 1.0), matching Gson JsonElement equality.
    friend bool operator==(const Json& a, const Json& b);

    // Sorted-key serialization without insignificant whitespace.
    [[nodiscard]] std::string canonical() const;

    // Throws std::invalid_argument on malformed input or trailing content.
    static Json parse(std::string_view text);

private:
    Type type_ = Type::Null;
    bool bool_ = false;
    std::string text_;
    std::vector<Json> items_;
    std::vector<Member> members_;
};

}  // namespace reader::domain
