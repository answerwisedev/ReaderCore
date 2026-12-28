#pragma once
// Text to glyphs. The fonts of a chapter, what they can draw and how wide
// it is, whether the engine shapes the text or the host measures it. Knows
// nothing of lines, paragraphs or pages.

#include "book/core/bounded_lru.h"
#include "html_page_model.h"
#include "html_page_vertical.h"

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>

namespace bookcore::html::typeset {

inline constexpr std::uint32_t vhal = 0x7668616c;
inline constexpr std::uint32_t halt = 0x68616c74;
inline constexpr std::uint32_t pwid = 0x70776964;

class TextShaper {
public:
    using Nodes = std::unordered_map<std::uint32_t, const TextNode*>;

    struct Token {
        std::shared_ptr<const ShapedText> text;
        std::uint32_t origin = 0;
        bool upright = false;
        bool host = false;   // measured by the host, letter spacing included
        float offset_x = 0;  // of the ink, for trimmed opening punctuation

        std::shared_ptr<const ShapedText> at(std::uint32_t start) const;
        std::size_t cost() const;
    };

    // The axes and nodes are the page cursor's, filled in once the chapter is read.
    TextShaper(const Axes& axes, const Nodes& nodes, Platform& platform, FontResolver resolve, std::size_t cache_bytes)
        : axes(axes), nodes(nodes), platform(platform), resolve(std::move(resolve)), tokens(cache_bytes, 4096),
          reuses(cache_bytes != 0) {}
    TextShaper(const TextShaper&) = delete;  // refers to its owner

    void define(const FontDefinition& font) { definitions.emplace(font.id, &font); }
    // Another cursor may have changed the language the host measures in.
    void speak(const std::string& language) { platform.set_language(host_language = language); }
    const FontDefinition& definition(std::uint32_t font) const { return *definitions.at(font); }

    std::string_view content(const Span& s) const;
    bool starts_word(const Span& span, std::uint32_t at) const;

    const FontCascade& cascade_for(const Style& style);
    const FontCascade& faces_for(const Style& style);
    bool host_text(const Style& style);
    bool small_capital(const Span& span, std::uint32_t offset);
    std::optional<std::string> encoded_text(const Style& style, std::string_view source);

    Token shape_token(const Style& style, std::string_view utf8, std::uint32_t start,
                      Orientation vo, bool rtl, std::uint32_t script, std::string_view context,
                      std::uint32_t context_begin, std::uint32_t width_feature, float size);

private:
    Token host_token(const Style& style, std::string_view utf8, std::uint32_t start, bool rtl,
                     std::string_view context, std::uint32_t context_begin, std::uint32_t width_feature,
                     float size);

    const Axes& axes;
    const Nodes& nodes;
    Platform& platform;
    FontResolver resolve;
    std::unordered_map<std::uint32_t, const FontDefinition*> definitions;
    std::unordered_map<std::uint32_t, FontCascade> fonts;
    std::map<std::tuple<std::uint32_t, std::uint32_t, bool>, bool> own_small_capitals;
    BoundedLru<Token> tokens;
    bool reuses;
    std::string host_language;  // the one the host measures in
};

} // namespace bookcore::html::typeset
