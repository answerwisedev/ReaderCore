#include "book/core/text_itemizer.h"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <optional>
#include <graphemebreak.h>

namespace bookcore::text {
namespace {

struct LogicalItem {
    std::uint32_t source_begin = 0;
    std::uint32_t source_end = 0;
    std::uint32_t script_tag = 0;
};

struct SelectedItem {
    std::uint32_t source_begin = 0;
    std::uint32_t source_end = 0;
    std::uint32_t script_tag = 0;
    std::uint32_t font_index = 0;
};

std::vector<Feature> local_features(const LineShapeRequest& request,
                                    std::uint32_t begin,
                                    std::uint32_t end) {
    std::vector<Feature> output;
    for (const auto& feature : request.features) {
        const auto feature_end = feature.source_end == UINT32_MAX
            ? request.source_end : feature.source_end;
        const auto left = std::max(begin, feature.source_begin);
        const auto right = std::min(end, feature_end);
        if (left >= right) continue;
        auto adjusted = feature;
        adjusted.source_begin = left - begin;
        adjusted.source_end = right - begin;
        output.push_back(adjusted);
    }
    return output;
}

std::vector<LogicalItem> script_items(std::span<const ScriptRun> scripts,
                                      std::uint32_t begin,
                                      std::uint32_t end) {
    std::vector<LogicalItem> output;
    auto cursor = begin;
    for (const auto& script : scripts) {
        if (script.source_end <= begin) continue;
        if (script.source_begin >= end) break;
        const auto left = std::max(begin, script.source_begin);
        const auto right = std::min(end, script.source_end);
        if (cursor < left)
            output.push_back({cursor, left, 0});
        if (left < right) {
            output.push_back({left, right, script.script_tag});
            cursor = right;
        }
    }
    if (cursor < end) output.push_back({cursor, end, 0});
    return output;
}

std::vector<SelectedItem> selected_items(
    std::span<const LogicalItem> scripts,
    std::span<const FontSelectionRun> selections,
    std::uint32_t line_begin,
    std::uint32_t line_end,
    std::size_t font_count) {
    std::vector<SelectedItem> output;
    auto cursor = line_begin;
    for (const auto& script : scripts) {
        auto script_cursor = script.source_begin;
        for (const auto& selection : selections) {
            if (selection.source_end <= script.source_begin) continue;
            if (selection.source_begin >= script.source_end) break;
            if (selection.source_begin > script_cursor)
                throw std::invalid_argument("Font selections do not cover the shaped line");
            if (selection.font_index >= font_count)
                throw std::out_of_range("Font selection index is outside the registry");
            const auto begin = std::max(script.source_begin, selection.source_begin);
            const auto end = std::min(script.source_end, selection.source_end);
            if (begin < end) {
                output.push_back({begin, end, script.script_tag, selection.font_index});
                script_cursor = end;
                cursor = end;
            }
        }
        if (script_cursor != script.source_end)
            throw std::invalid_argument("Font selections do not cover the shaped line");
    }
    if (cursor != line_end)
        throw std::invalid_argument("Font selections do not cover the shaped line");
    return output;
}

} // namespace

std::optional<std::string> encoded_text(std::string_view source, std::span<const FontFace> fonts,
    std::span<const FontSelectionRun> selections, const std::string& language) {
    if (std::none_of(fonts.begin(),fonts.end(),[](const auto& f) { return f.has_substituted_cjk(); })) return std::nullopt;
    std::string analysis(source);
    bool changed = false;
    const auto apply = [&](std::uint32_t begin, std::uint32_t end, const FontFace& font) {
        if (!font.has_substituted_cjk()) return;
        for (std::uint32_t at=begin; at<end;) {
            const auto lead=static_cast<unsigned char>(source[at]);
            const unsigned count=lead<0x80?1:lead<0xE0?2:lead<0xF0?3:4;
            if (at+count>end) throw std::invalid_argument("Font range splits a UTF-8 scalar");
            char32_t cp=lead & (count==1?0x7f:count==2?0x1f:count==3?0x0f:0x07);
            for(unsigned i=1;i<count;++i) cp=(cp<<6)|(static_cast<unsigned char>(source[at+i])&0x3f);
            const auto mapped=font.layout_codepoint(cp);
            if (mapped!=cp) {
                // Analysis-only semantic scalars with IDENTICAL UTF-8 length.
                // Exact names are used when possible, including bracket pairs.
                // Length-changing Han/neutral mappings use same-class proxies.
                const unsigned mapped_size=mapped<0x80?1:mapped<0x800?2:mapped<0x10000?3:4;
                const bool han=(mapped>=0x3400 && mapped<=0x9fff) || (mapped>=0x20000 && mapped<=0x323af);
                auto proxy=mapped_size==count?mapped:count==2?(han?0x0100:0x00b7):count==3?(han?0x4e00:0x3001):(han?0x20000:0x10100);
                if(count==2) { analysis[at]=static_cast<char>(0xc0|(proxy>>6));analysis[at+1]=static_cast<char>(0x80|(proxy&0x3f)); }
                else if(count==3) { analysis[at]=static_cast<char>(0xe0|(proxy>>12));analysis[at+1]=static_cast<char>(0x80|((proxy>>6)&0x3f));analysis[at+2]=static_cast<char>(0x80|(proxy&0x3f)); }
                else if(count==4) { analysis[at]=static_cast<char>(0xf0|(proxy>>18));analysis[at+1]=static_cast<char>(0x80|((proxy>>12)&0x3f));analysis[at+2]=static_cast<char>(0x80|((proxy>>6)&0x3f));analysis[at+3]=static_cast<char>(0x80|(proxy&0x3f)); }
                changed=true;
            }
            at+=count;
        }
    };
    if (!selections.empty()) {
        for(const auto& selection:selections) {
            if(selection.font_index>=fonts.size() || selection.source_begin>selection.source_end || selection.source_end>source.size())
                throw std::invalid_argument("Invalid font selection range");
            apply(selection.source_begin,selection.source_end,fonts[selection.font_index]);
        }
    } else {
        std::vector<char> breaks(source.size());
        set_graphemebreaks_utf8(reinterpret_cast<const utf8_t*>(source.data()),source.size(),
            language.empty()?nullptr:language.c_str(),breaks.data());
        std::uint32_t begin=0;
        for(std::uint32_t at=0;at<source.size();++at) if(breaks[at]==GRAPHEMEBREAK_BREAK || at+1==source.size()) {
            auto cluster=source.substr(begin,at+1-begin);
            for(const auto& font:fonts) if(font.supports_cluster(cluster)) { apply(begin,at+1,font);break; }
            begin=at+1;
        }
    }
    if (!changed) return std::nullopt;
    return analysis;
}

namespace {

std::optional<BidiAnalysis> font_bidi(std::string_view source, BaseDirection base,
    std::span<const FontFace> fonts, std::span<const FontSelectionRun> selections,
    const std::string& language) {
    const auto meant = encoded_text(source, fonts, selections, language);
    if (!meant) return std::nullopt;
    return BidiAnalysis::analyze(*meant, base);
}

void make_absolute(GlyphRun& run, std::uint32_t offset,
                   std::uint32_t source_size) {
    for (auto& glyph : run.glyphs) {
        if (glyph.source_begin > UINT32_MAX - offset ||
            glyph.source_end > UINT32_MAX - offset) {
            throw std::overflow_error("Glyph source anchor overflow");
        }
        glyph.source_begin += offset;
        glyph.source_end += offset;
    }
    run.source_size = source_size;
}

} // namespace

struct TextItemizer::Impl {
    std::string text;
    BidiAnalysis bidi;
    BaseDirection base;

    Impl(std::string source, BaseDirection base)
        : text(std::move(source)), bidi(BidiAnalysis::analyze(text, base)), base(base) {}
};

TextItemizer::TextItemizer(std::shared_ptr<Impl> impl) : impl_(std::move(impl)) {}

TextItemizer TextItemizer::analyze(std::string_view utf8, BaseDirection base) {
    if (utf8.size() > std::numeric_limits<std::uint32_t>::max())
        throw std::length_error("Text source exceeds BookCore range");
    return TextItemizer(std::make_shared<Impl>(std::string(utf8), base));
}

std::uint32_t TextItemizer::source_size() const noexcept {
    return impl_ ? static_cast<std::uint32_t>(impl_->text.size()) : 0;
}

const std::vector<BidiParagraphInfo>& TextItemizer::paragraphs() const noexcept {
    static const std::vector<BidiParagraphInfo> empty;
    return impl_ ? impl_->bidi.paragraphs() : empty;
}

const std::vector<ScriptRun>& TextItemizer::scripts() const noexcept {
    static const std::vector<ScriptRun> empty;
    return impl_ ? impl_->bidi.scripts() : empty;
}

ShapedLine TextItemizer::shape_line(std::span<const FontFace> cascade,
                                    const LineShapeRequest& request) const {
    if (!impl_) throw std::logic_error("TextItemizer is empty");
    if (cascade.empty()) throw std::invalid_argument("Font cascade is empty");
    if (request.paragraph_index >= impl_->bidi.paragraphs().size())
        throw std::out_of_range("Text line paragraph is outside the source");

    const auto effective = font_bidi(impl_->text,impl_->base,cascade,{},request.language);
    const auto& bidi = effective ? *effective : impl_->bidi;
    const auto bidi_line = bidi.line(request.paragraph_index,
                                             request.source_begin,
                                             request.source_end);
    ShapedLine output;
    output.source_begin = bidi_line.source_begin;
    output.source_end = bidi_line.source_end;
    output.base_level = bidi_line.base_level;
    output.mirrors = bidi_line.mirrors;

    for (const auto& bidi_run : bidi_line.visual_runs) {
        auto items = script_items(bidi.scripts(), bidi_run.source_begin,
                                  bidi_run.source_end);
        if (bidi_run.right_to_left()) std::reverse(items.begin(), items.end());

        for (const auto& item : items) {
            ShapeRequest shape;
            shape.utf8 = std::string_view(impl_->text).substr(
                item.source_begin, item.source_end - item.source_begin);
            shape.context_utf8 = impl_->text;
            shape.context_begin = item.source_begin;
            shape.font_size = request.font_size;
            shape.direction = bidi_run.right_to_left()
                ? Direction::RightToLeft : Direction::LeftToRight;
            shape.script_tag = item.script_tag;
            shape.language = request.language;
            shape.features = local_features(request, item.source_begin,
                                            item.source_end);
            auto fallback = shape_with_fallback(cascade, shape);
            if (bidi_run.right_to_left())
                std::reverse(fallback.runs.begin(), fallback.runs.end());

            for (auto& fallback_run : fallback.runs) {
                ShapedItemRun run;
                run.font_index = fallback_run.font_index;
                run.source_begin = item.source_begin + fallback_run.source_begin;
                run.source_end = item.source_begin + fallback_run.source_end;
                run.script_tag = item.script_tag;
                run.embedding_level = bidi_run.embedding_level;
                run.glyphs = std::move(fallback_run.glyphs);
                make_absolute(run.glyphs, run.source_begin, source_size());
                output.x_advance += run.glyphs.x_advance;
                output.y_advance += run.glyphs.y_advance;
                output.visual_runs.push_back(std::move(run));
            }
        }
    }
    return output;
}

ShapedLine TextItemizer::shape_line(
    std::span<const FontFace> fonts,
    std::span<const FontSelectionRun> selections,
    const LineShapeRequest& request) const {
    if (!impl_) throw std::logic_error("TextItemizer is empty");
    if (fonts.empty()) throw std::invalid_argument("Font registry is empty");
    for (const auto& face : fonts)
        if (!face) throw std::invalid_argument("Font registry contains an empty face");
    if (request.paragraph_index >= impl_->bidi.paragraphs().size())
        throw std::out_of_range("Text line paragraph is outside the source");

    const auto effective = font_bidi(impl_->text,impl_->base,fonts,selections,request.language);
    const auto& bidi = effective ? *effective : impl_->bidi;
    const auto bidi_line = bidi.line(request.paragraph_index,
                                             request.source_begin,
                                             request.source_end);
    ShapedLine output;
    output.source_begin = bidi_line.source_begin;
    output.source_end = bidi_line.source_end;
    output.base_level = bidi_line.base_level;
    output.mirrors = bidi_line.mirrors;

    for (const auto& bidi_run : bidi_line.visual_runs) {
        const auto scripts = script_items(bidi.scripts(), bidi_run.source_begin,
                                          bidi_run.source_end);
        auto items = selected_items(scripts, selections, bidi_run.source_begin,
                                    bidi_run.source_end, fonts.size());
        if (bidi_run.right_to_left()) std::reverse(items.begin(), items.end());
        for (const auto& item : items) {
            ShapeRequest shape;
            shape.utf8 = std::string_view(impl_->text).substr(
                item.source_begin, item.source_end - item.source_begin);
            shape.context_utf8 = impl_->text;
            shape.context_begin = item.source_begin;
            shape.font_size = request.font_size;
            shape.direction = bidi_run.right_to_left()
                ? Direction::RightToLeft : Direction::LeftToRight;
            shape.script_tag = item.script_tag;
            shape.language = request.language;
            shape.features = local_features(request, item.source_begin, item.source_end);

            ShapedItemRun run;
            run.font_index = item.font_index;
            run.source_begin = item.source_begin;
            run.source_end = item.source_end;
            run.script_tag = item.script_tag;
            run.embedding_level = bidi_run.embedding_level;
            run.glyphs = fonts[item.font_index].shape(shape);
            make_absolute(run.glyphs, run.source_begin, source_size());
            output.x_advance += run.glyphs.x_advance;
            output.y_advance += run.glyphs.y_advance;
            output.visual_runs.push_back(std::move(run));
        }
    }
    return output;
}

} // namespace bookcore::text
