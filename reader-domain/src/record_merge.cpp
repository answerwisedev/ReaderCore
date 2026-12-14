#include "reader/domain/record_merge.h"

#include "reader/domain/json.h"

#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <stdexcept>

namespace reader::domain {
namespace {

Json object(std::string_view text) {
    Json value = Json::parse(text);
    if (!value.is_object()) throw std::invalid_argument("sync record payload must be a JSON object");
    return value;
}

// Gson getAsBoolean: booleans as-is, other primitives via Boolean.parseBoolean.
bool truthy(const Json* value) {
    if (value == nullptr) return false;
    if (value->type() == Json::Type::Bool) return value->bool_value();
    if (value->type() == Json::Type::String) {
        const std::string& s = value->text();
        return s.size() == 4 && (s[0] | 0x20) == 't' && (s[1] | 0x20) == 'r' && (s[2] | 0x20) == 'u' && (s[3] | 0x20) == 'e';
    }
    return false;
}

const Json* operate(const Json& record) {
    const Json* value = record.find("operate");
    return value != nullptr && value->is_object() ? value : nullptr;
}

bool deleted(const Json& record) {
    if (truthy(record.find("deleted"))) return true;
    const Json* op = operate(record);
    const Json* type = op != nullptr ? op->find("type") : nullptr;
    return type != nullptr && (type->type() == Json::Type::String || type->type() == Json::Type::Number) && type->text() == "DELETE";
}

std::int64_t operate_time(const Json& record) {
    const Json* op = operate(record);
    const Json* time = op != nullptr ? op->find("time") : nullptr;
    if (time == nullptr) return 0;
    if (time->type() == Json::Type::Number) {
        const double value = std::trunc(time->number_value());
        return std::isfinite(value) ? static_cast<std::int64_t>(value) : 0;
    }
    if (time->type() == Json::Type::String) {
        errno = 0;
        char* end = nullptr;
        const long long value = std::strtoll(time->text().c_str(), &end, 10);
        return errno == 0 && end != nullptr && *end == '\0' && !time->text().empty() ? value : 0;
    }
    return 0;
}

std::string merge_fields(std::optional<std::string_view> base, std::optional<std::string_view> local, std::string_view remote) {
    if (!local) return std::string(remote);
    const Json here = object(*local);
    const Json there = object(remote);
    const std::optional<Json> before = base ? std::optional<Json>(object(*base)) : std::nullopt;
    if (before && here == *before) return std::string(remote);
    if (deleted(there) && (!before || !deleted(*before))) return std::string(remote);
    if (deleted(here)) return std::string(*local);
    if (!before) return operate_time(here) >= operate_time(there) ? std::string(*local) : std::string(remote);
    Json merged = there;
    for (const auto& [key, value] : here.members()) {
        const Json* previous = before->find(key);
        if (previous == nullptr || !(value == *previous)) merged.set(key, value);
    }
    return merged.canonical();
}

char* duplicate(const std::string& text) {
    char* copy = static_cast<char*>(std::malloc(text.size() + 1));
    if (copy != nullptr) std::memcpy(copy, text.c_str(), text.size() + 1);
    return copy;
}

}  // namespace

std::string merge_record(std::optional<std::string_view> base, std::optional<std::string_view> local, std::string_view remote) {
    std::string result = merge_fields(base, local, remote);
    const Json there = object(remote);
    if (!truthy(there.find("cloudDeleted"))) return result;
    Json merged = object(result);
    merged.set("cloudDeleted", Json::boolean(true));
    if (const Json* detail = there.find("cloudDeletion")) merged.set("cloudDeletion", *detail);
    return merged.canonical();
}

}  // namespace reader::domain

extern "C" int reader_domain_merge_record(const char* base, const char* local, const char* remote, char** result, char** error) {
    if (result != nullptr) *result = nullptr;
    if (error != nullptr) *error = nullptr;
    try {
        if (remote == nullptr || result == nullptr) throw std::invalid_argument("remote payload and result are required");
        auto optional = [](const char* text) { return text != nullptr ? std::optional<std::string_view>(text) : std::nullopt; };
        *result = reader::domain::duplicate(reader::domain::merge_record(optional(base), optional(local), remote));
        if (*result == nullptr) throw std::bad_alloc();
        return 0;
    } catch (const std::exception& failure) {
        if (error != nullptr) *error = reader::domain::duplicate(failure.what());
        return 1;
    } catch (...) {
        if (error != nullptr) *error = reader::domain::duplicate("unknown failure");
        return 1;
    }
}

extern "C" void reader_domain_free(char* text) { std::free(text); }
