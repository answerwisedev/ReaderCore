#include "reader/domain/json.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <stdexcept>

namespace reader::domain {
namespace {

constexpr std::size_t kMaxDepth = 256;

[[noreturn]] void fail(const char* message) { throw std::invalid_argument(message); }

void append_utf8(std::string& out, std::uint32_t code) {
    if (code < 0x80) {
        out += static_cast<char>(code);
    } else if (code < 0x800) {
        out += static_cast<char>(0xC0 | (code >> 6));
        out += static_cast<char>(0x80 | (code & 0x3F));
    } else if (code < 0x10000) {
        out += static_cast<char>(0xE0 | (code >> 12));
        out += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (code & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (code >> 18));
        out += static_cast<char>(0x80 | ((code >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (code & 0x3F));
    }
}

class Parser {
public:
    explicit Parser(std::string_view text) : text_(text) {}

    Json document() {
        Json value = parse_value(0);
        skip_space();
        if (pos_ != text_.size()) fail("trailing content after JSON value");
        return value;
    }

private:
    void skip_space() {
        while (pos_ < text_.size() && (text_[pos_] == ' ' || text_[pos_] == '\t' || text_[pos_] == '\n' || text_[pos_] == '\r')) ++pos_;
    }
    bool consume(char c) {
        skip_space();
        if (pos_ < text_.size() && text_[pos_] == c) { ++pos_; return true; }
        return false;
    }
    void expect(char c) { if (!consume(c)) fail("unexpected character in JSON"); }
    bool literal(std::string_view word) {
        if (text_.substr(pos_, word.size()) != word) return false;
        pos_ += word.size();
        return true;
    }

    Json parse_value(std::size_t depth) {
        if (depth > kMaxDepth) fail("JSON nesting too deep");
        skip_space();
        if (pos_ >= text_.size()) fail("unexpected end of JSON");
        const char c = text_[pos_];
        if (c == '{') return parse_object(depth);
        if (c == '[') return parse_array(depth);
        if (c == '"') return Json::string(parse_string());
        if (literal("true")) return Json::boolean(true);
        if (literal("false")) return Json::boolean(false);
        if (literal("null")) return {};
        return parse_number();
    }

    Json parse_object(std::size_t depth) {
        ++pos_;
        Json object = Json::object();
        if (consume('}')) return object;
        do {
            skip_space();
            if (pos_ >= text_.size() || text_[pos_] != '"') fail("expected object key");
            std::string key = parse_string();
            expect(':');
            object.set(std::move(key), parse_value(depth + 1));
        } while (consume(','));
        expect('}');
        return object;
    }

    Json parse_array(std::size_t depth) {
        ++pos_;
        Json array = Json::array();
        if (consume(']')) return array;
        do { array.push(parse_value(depth + 1)); } while (consume(','));
        expect(']');
        return array;
    }

    std::uint32_t hex4() {
        if (pos_ + 4 > text_.size()) fail("truncated unicode escape");
        std::uint32_t value = 0;
        for (int i = 0; i < 4; ++i) {
            const char h = text_[pos_++];
            value <<= 4;
            if (h >= '0' && h <= '9') value |= static_cast<std::uint32_t>(h - '0');
            else if (h >= 'a' && h <= 'f') value |= static_cast<std::uint32_t>(h - 'a' + 10);
            else if (h >= 'A' && h <= 'F') value |= static_cast<std::uint32_t>(h - 'A' + 10);
            else fail("invalid unicode escape");
        }
        return value;
    }

    std::string parse_string() {
        ++pos_;  // opening quote
        std::string out;
        while (true) {
            if (pos_ >= text_.size()) fail("unterminated string");
            const char c = text_[pos_++];
            if (c == '"') return out;
            if (static_cast<unsigned char>(c) < 0x20) fail("control character in string");
            if (c != '\\') { out += c; continue; }
            if (pos_ >= text_.size()) fail("unterminated escape");
            const char e = text_[pos_++];
            switch (e) {
                case '"': out += '"'; break;
                case '\\': out += '\\'; break;
                case '/': out += '/'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'n': out += '\n'; break;
                case 'r': out += '\r'; break;
                case 't': out += '\t'; break;
                case 'u': {
                    std::uint32_t code = hex4();
                    if (code >= 0xD800 && code <= 0xDBFF && text_.substr(pos_, 2) == "\\u") {
                        const std::size_t mark = pos_;
                        pos_ += 2;
                        const std::uint32_t low = hex4();
                        if (low >= 0xDC00 && low <= 0xDFFF) code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
                        else pos_ = mark;
                    }
                    append_utf8(out, code);
                    break;
                }
                default: fail("invalid escape");
            }
        }
    }

    Json parse_number() {
        const std::size_t start = pos_;
        auto digits = [&] { const std::size_t from = pos_; while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') ++pos_; return pos_ > from; };
        if (pos_ < text_.size() && text_[pos_] == '-') ++pos_;
        if (pos_ < text_.size() && text_[pos_] == '0') ++pos_;
        else if (!digits()) fail("invalid JSON value");
        if (pos_ < text_.size() && text_[pos_] == '.') { ++pos_; if (!digits()) fail("invalid number"); }
        if (pos_ < text_.size() && (text_[pos_] == 'e' || text_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < text_.size() && (text_[pos_] == '+' || text_[pos_] == '-')) ++pos_;
            if (!digits()) fail("invalid number");
        }
        return Json::number(std::string(text_.substr(start, pos_ - start)));
    }

    std::string_view text_;
    std::size_t pos_ = 0;
};

void write_string(std::string& out, const std::string& value) {
    static const char* hex = "0123456789abcdef";
    out += '"';
    for (std::size_t i = 0; i < value.size(); ++i) {
        const auto c = static_cast<unsigned char>(value[i]);
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    out += "\\u00"; out += hex[c >> 4]; out += hex[c & 0xF];
                } else if (c == 0xE2 && i + 2 < value.size() && static_cast<unsigned char>(value[i + 1]) == 0x80 &&
                           (static_cast<unsigned char>(value[i + 2]) == 0xA8 || static_cast<unsigned char>(value[i + 2]) == 0xA9)) {
                    // U+2028/U+2029 are escaped, as Gson does on Android.
                    out += static_cast<unsigned char>(value[i + 2]) == 0xA8 ? "\\u2028" : "\\u2029";
                    i += 2;
                } else {
                    out += static_cast<char>(c);
                }
        }
    }
    out += '"';
}

void write_canonical(std::string& out, const Json& value) {
    switch (value.type()) {
        case Json::Type::Null: out += "null"; break;
        case Json::Type::Bool: out += value.bool_value() ? "true" : "false"; break;
        case Json::Type::Number: out += value.text(); break;
        case Json::Type::String: write_string(out, value.text()); break;
        case Json::Type::Array: {
            out += '[';
            bool first = true;
            for (const Json& item : value.items()) { if (!first) out += ','; first = false; write_canonical(out, item); }
            out += ']';
            break;
        }
        case Json::Type::Object: {
            std::vector<const Json::Member*> sorted;
            sorted.reserve(value.members().size());
            for (const auto& member : value.members()) sorted.push_back(&member);
            std::sort(sorted.begin(), sorted.end(), [](const auto* a, const auto* b) { return a->first < b->first; });
            out += '{';
            bool first = true;
            for (const auto* member : sorted) {
                if (!first) out += ',';
                first = false;
                write_string(out, member->first);
                out += ':';
                write_canonical(out, member->second);
            }
            out += '}';
            break;
        }
    }
}

}  // namespace

Json Json::boolean(bool value) { Json j; j.type_ = Type::Bool; j.bool_ = value; return j; }
Json Json::number(std::string text) { Json j; j.type_ = Type::Number; j.text_ = std::move(text); return j; }
Json Json::string(std::string value) { Json j; j.type_ = Type::String; j.text_ = std::move(value); return j; }
Json Json::array() { Json j; j.type_ = Type::Array; return j; }
Json Json::object() { Json j; j.type_ = Type::Object; return j; }

double Json::number_value() const { return std::strtod(text_.c_str(), nullptr); }

const Json* Json::find(std::string_view key) const {
    for (const auto& member : members_) if (member.first == key) return &member.second;
    return nullptr;
}

void Json::set(std::string key, Json value) {
    for (auto& member : members_) {
        if (member.first == key) { member.second = std::move(value); return; }
    }
    members_.emplace_back(std::move(key), std::move(value));
}

bool operator==(const Json& a, const Json& b) {
    if (a.type_ != b.type_) return false;
    switch (a.type_) {
        case Json::Type::Null: return true;
        case Json::Type::Bool: return a.bool_ == b.bool_;
        case Json::Type::Number: return a.text_ == b.text_ || a.number_value() == b.number_value();
        case Json::Type::String: return a.text_ == b.text_;
        case Json::Type::Array: return a.items_ == b.items_;
        case Json::Type::Object:
            if (a.members_.size() != b.members_.size()) return false;
            for (const auto& member : a.members_) {
                const Json* other = b.find(member.first);
                if (other == nullptr || !(member.second == *other)) return false;
            }
            return true;
    }
    return false;
}

std::string Json::canonical() const {
    std::string out;
    write_canonical(out, *this);
    return out;
}

Json Json::parse(std::string_view text) { return Parser(text).document(); }

}  // namespace reader::domain
