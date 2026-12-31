#include "embedded_images.h"

#include "book/core/embedded_image.h"
#include "book/core/svg.h"
#include "html_checkpoint.h"
#include "utf8_validation.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>

namespace bookcore::html {
namespace {

using namespace std::string_view_literals;

constexpr std::string_view spaces = " \t\r\n\f";
constexpr std::string_view base64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

bool starts(std::string_view text, std::string_view lower) {
    return text.size() >= lower.size() && std::equal(lower.begin(), lower.end(), text.begin(), [](char a, char b) {
        return a == (b >= 'A' && b <= 'Z' ? static_cast<char>(b + 32) : b);
    });
}

std::string_view trimmed(std::string_view text) {
    const auto first = text.find_first_not_of(spaces);
    return first == text.npos ? std::string_view{} : text.substr(first, text.find_last_not_of(spaces) - first + 1);
}

int hex(char c) {
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

std::string percent_decoded(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        const int high = text[i] == '%' && i + 2 < text.size() ? hex(text[i + 1]) : -1;
        const int low = high < 0 ? -1 : hex(text[i + 2]);
        if (low < 0) out += text[i];
        else out += static_cast<char>(high * 16 + low), i += 2;
    }
    return out;
}

std::optional<std::string> decoded(std::string_view text) {
    std::array<std::int8_t, 256> values;
    values.fill(-1);
    for (std::size_t i = 0; i < base64.size(); ++i) values[static_cast<unsigned char>(base64[i])] = static_cast<std::int8_t>(i);
    std::string out;
    out.reserve(text.size() / 4 * 3 + 3);
    std::uint32_t bits = 0;
    std::size_t digits = 0;
    bool ended = false;
    for (const char c : text) {
        if (spaces.find(c) != spaces.npos) continue;
        if (c == '=') {
            ended = true;
            continue;
        }
        const int value = values[static_cast<unsigned char>(c)];
        if (value < 0 || ended) return std::nullopt;
        bits = bits << 6 | static_cast<std::uint32_t>(value);
        if (++digits % 4 == 0)
            for (int shift = 16; shift >= 0; shift -= 8) out += static_cast<char>(bits >> shift & 255);
    }
    switch (digits % 4) {
    case 1: return std::nullopt;
    case 2: out += static_cast<char>(bits >> 4 & 255); break;
    case 3:
        out += static_cast<char>(bits >> 10 & 255);
        out += static_cast<char>(bits >> 2 & 255);
        break;
    default: break;
    }
    return out;
}

std::string encoded(std::string_view bytes) {
    std::string out;
    out.reserve((bytes.size() + 2) / 3 * 4);
    for (std::size_t i = 0; i < bytes.size(); i += 3) {
        std::uint32_t bits = 0;
        for (std::size_t j = 0; j < 3; ++j)
            bits = bits << 8 | (i + j < bytes.size() ? static_cast<unsigned char>(bytes[i + j]) : 0u);
        for (std::size_t j = 0; j < 4; ++j)
            out += i + j <= bytes.size() ? base64[bits >> (18 - 6 * j) & 63] : '=';
    }
    return out;
}

struct Picture {
    std::string_view type;
    std::uint32_t width = 0, height = 0;
};

std::uint32_t big(std::string_view bytes, std::size_t at, std::size_t count) {
    std::uint32_t value = 0;
    for (std::size_t i = 0; i < count; ++i) value = value << 8 | static_cast<unsigned char>(bytes[at + i]);
    return value;
}
std::uint32_t little(std::string_view bytes, std::size_t at, std::size_t count) {
    std::uint32_t value = 0;
    for (std::size_t i = count; i-- > 0;) value = value << 8 | static_cast<unsigned char>(bytes[at + i]);
    return value;
}

// What the first bytes say, whatever type the URL claims.
Picture header(std::string_view bytes) {
    if (bytes.size() >= 24 && bytes.starts_with("\x89PNG\r\n\x1a\n"sv) && bytes.substr(12, 4) == "IHDR")
        return {"image/png", big(bytes, 16, 4), big(bytes, 20, 4)};
    if (bytes.size() >= 10 && (bytes.starts_with("GIF87a") || bytes.starts_with("GIF89a")))
        return {"image/gif", little(bytes, 6, 2), little(bytes, 8, 2)};
    if (bytes.size() >= 26 && bytes.starts_with("BM") && little(bytes, 14, 4) >= 40) {
        const auto height = static_cast<std::int32_t>(little(bytes, 22, 4)); // negative: top row first
        return {"image/bmp", little(bytes, 18, 4), height < 0 ? 0u - static_cast<std::uint32_t>(height)
                                                              : static_cast<std::uint32_t>(height)};
    }
    if (bytes.size() >= 30 && bytes.starts_with("RIFF") && bytes.substr(8, 4) == "WEBP") {
        const auto chunk = bytes.substr(12, 4);
        if (chunk == "VP8X") return {"image/webp", little(bytes, 24, 3) + 1, little(bytes, 27, 3) + 1};
        if (chunk == "VP8L") {
            const auto bits = little(bytes, 21, 4);
            return {"image/webp", (bits & 0x3fff) + 1, (bits >> 14 & 0x3fff) + 1};
        }
        if (chunk == "VP8 ") return {"image/webp", little(bytes, 26, 2) & 0x3fff, little(bytes, 28, 2) & 0x3fff};
        return {};
    }
    if (!bytes.starts_with("\xff\xd8"sv)) return {};
    for (std::size_t at = 2; at + 9 < bytes.size() && bytes[at] == '\xff';) {
        const auto marker = static_cast<unsigned char>(bytes[at + 1]);
        if (marker == 0xff) {
            ++at;
            continue;
        }
        // Start of frame, but for the tables that share its range.
        if (marker >= 0xc0 && marker <= 0xcf && marker != 0xc4 && marker != 0xc8 && marker != 0xcc)
            return {"image/jpeg", big(bytes, at + 7, 2), big(bytes, at + 5, 2)};
        if (marker == 0xd9 || marker == 0xda) return {};
        const auto length = big(bytes, at + 2, 2);
        if (length < 2) return {};
        at += 2 + length;
    }
    return {};
}

} // namespace

std::optional<std::string> data_url_bytes(std::string_view url) {
    url = trimmed(url);
    const auto comma = url.find(',');
    if (!starts(url, "data:") || comma == url.npos) return std::nullopt;
    const auto type = trimmed(url.substr(0, comma));
    const auto data = url.substr(comma + 1);
    const auto last = type.rfind(';');
    if (last == type.npos || trimmed(type.substr(last + 1)).size() != 6 || !starts(trimmed(type.substr(last + 1)), "base64"))
        return percent_decoded(data);
    return data.find('%') == data.npos ? decoded(data) : decoded(percent_decoded(data));
}

std::optional<Box> detail::embedded_picture_size(const std::string& source) {
    if (!source.starts_with("data:")) return std::nullopt;
    const auto bytes = data_url_bytes(source);
    const auto picture = bytes ? header(*bytes) : Picture{};
    return Box{0, 0, static_cast<float>(picture.width), static_cast<float>(picture.height)};
}

std::string detail::EmbeddedImages::resolve(const std::string& reference, const std::string& base) {
    const auto address = trimmed(reference);
    if (!starts(address, "data:image/")) return host.resolve(reference, base);
    const auto [entry, added] = keys.try_emplace(std::string(address));
    if (!added) return entry->second;
    constexpr std::size_t most = 4096;
    auto bytes = found.size() < most ? data_url_bytes(address) : std::nullopt;
    if (!bytes) return {};
    std::string source;
    Box size;
    if (const auto picture = header(*bytes); picture.width && picture.height) {
        size.width = static_cast<float>(picture.width);
        size.height = static_cast<float>(picture.height);
        source = "data:" + std::string(picture.type) + ";base64," + encoded(*bytes);
    } else if (bytes->find("<svg") != bytes->npos && encoding::valid_utf8(*bytes)) {
        try {
            const auto drawing = bookcore::svg::size(*bytes);
            size.width = drawing.width;
            size.height = drawing.height;
        } catch (const std::invalid_argument&) {}
        source = std::move(*bytes);
    }
    if (!(size.width > 0 && size.height > 0 && std::isfinite(size.width) && std::isfinite(size.height))) return {};
    // The same picture has one key throughout a book: hosts share what they decode.
    char key[40];
    std::snprintf(key, sizeof key, "embedded-image:%016llx", static_cast<unsigned long long>(checksum(
        {reinterpret_cast<const std::uint8_t*>(address.data()), address.size()})));
    entry->second = key;
    sizes.emplace(entry->second, size);
    found.push_back({entry->second, std::move(source), base});
    return entry->second;
}

Box detail::EmbeddedImages::image_size(const std::string& path) {
    const auto size = sizes.find(path);
    return size == sizes.end() ? host.image_size(path) : size->second;
}

} // namespace bookcore::html
