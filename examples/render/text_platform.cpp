#include "text_platform.h"
#include "resources.h"

#include "book/core/bounded_lru.h"
#include "book/core/font_names.h"
#include "book/core/font_woff.h"
#include "book/core/text_itemizer.h"

#include FT_TRUETYPE_TABLES_H
#include <plutovg.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <tuple>

namespace reader_render {
namespace html = bookcore::html;
namespace text = bookcore::text;
namespace {

using Bytes = std::vector<std::uint8_t>;
constexpr std::size_t max_font_bytes = 32 * 1024 * 1024;
constexpr std::size_t max_total_bytes = 128 * 1024 * 1024;

Bytes read_font(const std::filesystem::path& path) {
    std::ifstream stream(path, std::ios::binary | std::ios::ate);
    const auto size = stream.tellg();
    if (size <= 0 || size > static_cast<std::streamoff>(max_font_bytes))
        throw std::runtime_error("Cannot open font or font exceeds 32 MiB: " + path.string());
    Bytes bytes(static_cast<std::size_t>(size));
    if (!stream.seekg(0).read(reinterpret_cast<char*>(bytes.data()), size))
        throw std::runtime_error("Cannot read font: " + path.string());
    return bytes;
}

std::string folded(std::string name) {
    for (auto& c : name) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
    }
    return name;
}

struct Face {
    // The shaper and painter share immutable bytes but have independent FT
    // state. Destroy the painting face before releasing its backing memory.
    std::shared_ptr<const Bytes> bytes;
    text::FontFace shaper;
    std::unique_ptr<FT_FaceRec_, decltype(&FT_Done_Face)> paint{nullptr, FT_Done_Face};
    html::GlyphFont descriptor;
    std::string family;
    std::vector<std::string> local_names;
    mutable std::optional<bool> svg_compatible;

    bool usable_in_svg() const {
        if (svg_compatible) return *svg_compatible;
        // The SVG rasterizer accepts fewer outline formats than FreeType.
        // Probe once before handing LunaSVG an owned copy, so an unsupported
        // face can fall through to the next family instead of hiding text.
        constexpr std::size_t svg_limit = 16 * 1024 * 1024;
        if (bytes->size() > svg_limit || !FT_IS_SFNT(paint.get())) return false;
        auto* probe = plutovg_font_face_load_from_data(bytes->data(),
            static_cast<unsigned>(bytes->size()), 0, nullptr, nullptr);
        svg_compatible = probe != nullptr;
        plutovg_font_face_destroy(probe);
        return *svg_compatible;
    }
};

auto rank(const auto& font, int weight, bool italic) {
    return std::pair{font.italic != italic, std::abs(int(font.weight) - weight)};
}

struct Style {
    float size = 0;
    float spacing = 0;
    std::vector<text::Feature> features;
    std::vector<text::FontFace> cascade;
    std::vector<const Face*> faces;
    std::vector<text::FontMetrics> metrics;

    void add(const Face& face, const html::FontFace* rule = nullptr) {
        if (faces.size() >= 64) throw std::length_error("Too many faces in font cascade");
        faces.push_back(&face);
        cascade.push_back(rule ? face.shaper.with_unicode_ranges(rule->unicode_ranges) : face.shaper);
        metrics.push_back(face.shaper.metrics(size));
    }
};

} // namespace

struct TextPlatform::Impl {
    explicit Impl(Resources& resources) : resources(resources) {
        FT_Library library = nullptr;
        if (FT_Init_FreeType(&library)) throw std::runtime_error("Cannot initialize FreeType");
        painter.reset(library);
    }

    Resources& resources;
    std::string language;
    text::TextEngine engine;
    std::unique_ptr<FT_LibraryRec_, decltype(&FT_Done_FreeType)> painter{nullptr, FT_Done_FreeType};
    std::size_t bytes_loaded = 0;
    std::map<std::string, Face> faces;
    std::vector<const Face*> supplied;
    std::vector<html::FontFace> rules;
    std::set<std::string> failed;
    std::vector<Style> styles;
    bookcore::BoundedLru<std::shared_ptr<text::TextItemizer>> analyses{8 << 20, 256};
    bookcore::BoundedLru<Shape> shapes{8 << 20, 2048};

    std::vector<const html::FontFace*> matching_rules(const std::string& name, int weight, bool italic) const {
        std::vector<const html::FontFace*> matches;
        for (auto it = rules.rbegin(); it != rules.rend(); ++it)
            if (folded(it->family) == name) matches.push_back(&*it);
        std::stable_sort(matches.begin(), matches.end(), [&](auto a, auto b) {
            return rank(*a, weight, italic) < rank(*b, weight, italic);
        });
        return matches;
    }

    std::vector<const Face*> fallback_faces(int weight, bool italic) const {
        auto sorted = supplied;
        std::stable_sort(sorted.begin(), sorted.end(), [&](auto a, auto b) {
            return rank(a->descriptor, weight, italic) < rank(b->descriptor, weight, italic);
        });
        return sorted;
    }

    const Face& load(const std::string& key, Bytes bytes) {
        if (faces.size() >= 32 || bytes.size() > max_font_bytes)
            throw std::length_error("Font budget exceeded");
        const auto limit = std::min(max_font_bytes, max_total_bytes - bytes_loaded);
        if (bytes.size() >= 4) {
            const std::string_view magic(reinterpret_cast<const char*>(bytes.data()), 4);
            if (magic == "wOFF") {
                Bytes decoded(bookcore::fonts::woff_decoded_size(bytes, limit));
                bookcore::fonts::decode_woff(bytes, decoded);
                bytes = std::move(decoded);
            } else if (magic == "wOF2") {
                bytes = bookcore::fonts::decode_woff2(bytes, limit);
            }
        }
        if (bytes.size() > limit) throw std::length_error("Font budget exceeded");

        Face face;
        face.bytes = std::make_shared<const Bytes>(std::move(bytes));
        face.shaper = engine.load_font(face.bytes);
        FT_Face ft = nullptr;
        if (FT_New_Memory_Face(painter.get(), face.bytes->data(),
                               static_cast<FT_Long>(face.bytes->size()), 0, &ft))
            throw std::runtime_error("Cannot open painting face: " + key);
        face.paint.reset(ft);
        if (!FT_IS_SCALABLE(ft)) throw std::invalid_argument("Outline font required: " + key);
        face.family = folded(ft->family_name ? ft->family_name : "");
        face.descriptor.source = key;
        face.descriptor.italic = (ft->style_flags & FT_STYLE_FLAG_ITALIC) != 0;
        face.descriptor.weight = (ft->style_flags & FT_STYLE_FLAG_BOLD) ? 700 : 400;
        const auto* os2 = static_cast<const TT_OS2*>(FT_Get_Sfnt_Table(ft, ft_sfnt_os2));
        if (os2 && os2->usWeightClass > 0 && os2->usWeightClass <= 1000)
            face.descriptor.weight = os2->usWeightClass;
        face.local_names = bookcore::fonts::local_names(face.bytes->data(), face.bytes->size());
        for (auto& name : face.local_names) name = folded(name);
        bytes_loaded += face.bytes->size();
        return faces.emplace(key, std::move(face)).first->second;
    }

    const Face* author_face(const html::FontFace& rule) {
        for (const auto& source : rule.sources) {
            if (source.local) {
                const auto name = folded(source.value);
                for (const auto* face : supplied) {
                    const auto& names = face->local_names;
                    if (std::find(names.begin(), names.end(), name) != names.end()) return face;
                }
                continue;
            }
            const auto key = "book:" + source.value;
            if (const auto found = faces.find(key); found != faces.end()) return &found->second;
            if (failed.contains(key)) continue;
            if (failed.size() >= 64) throw std::length_error("Too many invalid document fonts");
            try {
                auto file = resources.read_font(source.value);
                if (file.size() > max_font_bytes) throw std::length_error("Font exceeds 32 MiB");
                return &load(key, std::move(file));
            } catch (const std::exception& e) {
                // CSS src lists commonly include a missing first choice.
                failed.insert(key);
                std::cerr << "Skipping font " << source.value << ": " << e.what() << '\n';
            }
        }
        return nullptr;
    }
};

TextPlatform::TextPlatform(Resources& resources, const std::vector<std::filesystem::path>& fonts,
                           bool reading_order)
    : impl_(std::make_unique<Impl>(resources)), reading_order_(reading_order) {
    if (fonts.empty() || fonts.size() > 32) throw std::invalid_argument("Supply 1 to 32 fonts");
    for (std::size_t i = 0; i < fonts.size(); ++i) {
        const auto& face = impl_->load("font:" + std::to_string(i), read_font(fonts[i]));
        impl_->supplied.push_back(&face);
    }
}

TextPlatform::~TextPlatform() = default;

FT_Face TextPlatform::face(const html::GlyphFont& font) const {
    if (font.collection_index != 0 || !font.axes.empty())
        throw std::invalid_argument("Unsupported collection index or variation coordinates");
    return impl_->faces.at(font.source).paint.get();
}

bookcore::svg::Font TextPlatform::svg_font(const std::string& family, bool bold, bool italic) {
    const int weight = bold ? 700 : 400;
    const auto name = folded(family);
    if (!name.empty()) {
        for (const auto* rule : impl_->matching_rules(name, weight, italic)) {
            if (const auto* face = impl_->author_face(*rule); face && face->usable_in_svg())
                return {"", 0, *face->bytes};
        }
    }
    for (const auto* face : impl_->fallback_faces(weight, italic)) {
        if (!name.empty() && name != face->family &&
            std::find(face->local_names.begin(), face->local_names.end(), name) == face->local_names.end())
            continue;
        if (face->usable_in_svg()) return {"", 0, *face->bytes};
    }
    // LunaSVG asks for each named family before requesting the empty default.
    if (!name.empty()) return {};
    throw std::runtime_error("SVG text requires a supported OpenType or TrueType font up to 16 MiB");
}

void TextPlatform::set_language(const std::string& language) { impl_->language = language; }

html::FlowFonts TextPlatform::flow_fonts(std::uint32_t id) const {
    const auto& style = impl_->styles.at(id - 1);
    html::FlowFonts fonts;
    fonts.faces = style.cascade;
    for (const auto* face : style.faces) fonts.descriptors.push_back(face->descriptor);
    return fonts;
}

void TextPlatform::font_face(const html::FontFace& face) {
    if (impl_->rules.size() >= 256) throw std::length_error("Too many @font-face rules");
    impl_->rules.push_back(face);
}

html::Font TextPlatform::font(const std::vector<std::string>& families, float size,
    int weight, bool italic, int, float spacing, const std::vector<html::FontFeature>& features) {
    if (impl_->styles.size() >= 4096) throw std::length_error("Too many font styles");
    Style style;
    style.size = size;
    style.spacing = spacing;
    for (const auto feature : features) style.features.push_back({feature.tag, feature.value});

    // Family order takes priority. Prefer a real matching style, then the
    // closest weight. Ties in the fallback list preserve command-line order.
    auto fallback = impl_->fallback_faces(weight, italic);
    for (const auto& family : families) {
        const auto name = folded(family);
        for (const auto* rule : impl_->matching_rules(name, weight, italic)) {
            if (const auto* face = impl_->author_face(*rule)) style.add(*face, rule);
        }
        for (auto& face : fallback) {
            if (face && face->family == name) {
                style.add(*face);
                face = nullptr;
            }
        }
    }
    for (const auto* face : fallback) if (face) style.add(*face);

    const auto& metrics = style.metrics.front();
    text::ShapeRequest zero;
    zero.utf8 = "0";
    zero.font_size = size;
    zero.features = style.features;
    const auto index = text::font_for_cluster(style.cascade, "0");
    const auto width = style.cascade[index].shape(zero).x_advance;
    const auto id = static_cast<std::uint32_t>(impl_->styles.size() + 1);
    const html::Font font{id, metrics.ascent, metrics.descent, metrics.x_height, width};
    impl_->styles.push_back(std::move(style));
    return font;
}

TextPlatform::Shape TextPlatform::shape_contextual_range_directional(
    const std::string& context, std::uint32_t begin, std::uint32_t end,
    std::uint32_t id, const std::string& language, bool rtl) {
    if (begin > end || end > context.size()) throw std::invalid_argument("Invalid shape range");
    const auto& style = impl_->styles.at(id - 1);
    // Never key by a caller's string address. The same buffer can serve many
    // different DOM fragments during measurement and final display-list paint.
    auto key = std::to_string(id) + ":" + std::to_string(begin) + ":" + std::to_string(end) +
        ":" + std::to_string(language.size()) + ":" + language + (rtl ? "R" : "L") + context;
    if (auto hit = impl_->shapes.find(key)) return hit;
    auto analysis_key = (rtl ? "R" : "L") + context;
    auto analysis = impl_->analyses.find(analysis_key);
    if (!analysis) {
        analysis = std::make_shared<text::TextItemizer>(text::TextItemizer::analyze(context,
            rtl ? text::BaseDirection::RightToLeft : text::BaseDirection::AutoLeftToRight));
        impl_->analyses.insert(std::move(analysis_key), analysis, 1024 + 128 * context.size());
    }

    auto result = std::make_shared<html::ShapedText>();
    result->font_size = style.size;
    text::LineShapeRequest request;
    request.font_size = style.size;
    request.language = language;
    request.features = style.features;
    std::size_t cost = 2 * key.size() + sizeof(html::ShapedText);
    const auto& paragraphs = analysis->paragraphs();
    for (std::size_t i = 0; i < paragraphs.size(); ++i) {
        request.paragraph_index = i;
        request.source_begin = std::max(begin, paragraphs[i].source_begin);
        request.source_end = std::min(end, paragraphs[i].content_end);
        if (request.source_begin >= request.source_end) continue;
        const auto line = analysis->shape_line(style.cascade, request);
        for (const auto& item : line.visual_runs) {
            const auto& metrics = style.metrics.at(item.font_index);
            if (result->runs.empty()) {
                result->underline_position = metrics.underline_position;
                result->underline_thickness = metrics.underline_thickness;
            }
            result->ascent = std::max(result->ascent, metrics.ascent);
            result->descent = std::max(result->descent, metrics.descent);
            result->em_ascent = std::max(result->em_ascent, metrics.em_ascent);
            result->em_descent = std::max(result->em_descent, metrics.em_descent);
            result->x_height = std::max(result->x_height, metrics.x_height);

            // TextItemizer returns absolute UTF-8 ranges in paint order.
            // HTML adds its DOM node offset later, so rebase this slice once.
            html::PositionedGlyphRun run;
            run.font = style.faces.at(item.font_index)->descriptor;
            run.script_tag = item.script_tag;
            run.right_to_left = item.right_to_left();
            run.source_begin = item.source_begin - begin;
            run.source_end = item.source_end - begin;
            run.glyphs.reserve(item.glyphs.glyphs.size());
            for (const auto& glyph : item.glyphs.glyphs) {
                // Track only between clusters. The line breaker accounts for
                // the spacing between separate text fragments.
                if (style.spacing != 0 &&
                    (run.glyphs.empty() || run.glyphs.back().source_begin != glyph.source_begin - begin)) {
                    if (!run.glyphs.empty()) {
                        run.glyphs.back().x_advance += style.spacing;
                        result->x_advance += style.spacing;
                    } else if (!result->runs.empty()) {
                        result->runs.back().glyphs.back().x_advance += style.spacing;
                        result->x_advance += style.spacing;
                    }
                }
                run.glyphs.push_back({glyph.id, glyph.source_begin - begin, glyph.source_end - begin,
                    result->x_advance + glyph.x_offset, result->y_advance + glyph.y_offset,
                    glyph.x_advance, glyph.y_advance});
                result->x_advance += glyph.x_advance;
                result->y_advance += glyph.y_advance;
            }
            if (run.glyphs.empty()) continue;
            cost += 2 * sizeof(run) + run.font.source.size() + run.glyphs.size() * sizeof(html::PositionedGlyph);
            result->runs.push_back(std::move(run));
        }
    }
    impl_->shapes.insert(std::move(key), result, cost);
    return result;
}

TextPlatform::Shape TextPlatform::shape_contextual_directional(const std::string& text,
    std::uint32_t id, const std::string& language, const std::string& before,
    const std::string& after, bool rtl) {
    if (before.empty() && after.empty()) return shape_directional(text, id, language, rtl);
    return shape_contextual_range_directional(before + text + after, before.size(),
        before.size() + text.size(), id, language, rtl);
}

TextPlatform::Shape TextPlatform::shape_directional(const std::string& text,
    std::uint32_t id, const std::string& language, bool rtl) {
    return shape_contextual_range_directional(text, 0, text.size(), id, language, rtl);
}

TextPlatform::Shape TextPlatform::shape(const std::string& text, std::uint32_t id,
                                        const std::string& language) {
    return shape_directional(text, id, language, false);
}

float TextPlatform::measure(const std::string& text, std::uint32_t id) {
    return shape(text, id, impl_->language)->x_advance;
}

float TextPlatform::measure_directional(const std::string& text, std::uint32_t id, bool rtl) {
    return shape_directional(text, id, impl_->language, rtl)->x_advance;
}

float TextPlatform::measure_contextual_directional(const std::string& text, std::uint32_t id,
    const std::string& before, const std::string& after, bool rtl) {
    return shape_contextual_directional(text, id, impl_->language, before, after, rtl)->x_advance;
}

float TextPlatform::measure_contextual_range_directional(const std::string& context,
    std::uint32_t begin, std::uint32_t end, std::uint32_t id, bool rtl) {
    return shape_contextual_range_directional(context, begin, end, id, impl_->language, rtl)->x_advance;
}

std::vector<float> TextPlatform::measure_advances(const std::string& text,
    const std::vector<std::string>& clusters, std::uint32_t id) {
    return measure_advances_directional(text, clusters, id, false);
}

std::vector<float> TextPlatform::measure_advances_directional(const std::string& text,
    const std::vector<std::string>& clusters, std::uint32_t id, bool rtl) {
    std::vector<std::size_t> ends;
    ends.reserve(clusters.size());
    std::size_t offset = 0;
    for (const auto& cluster : clusters) {
        offset += cluster.size();
        ends.push_back(offset);
    }
    if (offset != text.size()) throw std::invalid_argument("Invalid cluster boundaries");
    const auto shaped = shape_directional(text, id, impl_->language, rtl);
    std::vector<float> advances(clusters.size());
    for (const auto& run : shaped->runs) {
        for (const auto& glyph : run.glyphs) {
            const auto found = std::upper_bound(ends.begin(), ends.end(), glyph.source_begin);
            advances.at(found - ends.begin()) += glyph.x_advance;
        }
    }
    return advances;
}

std::array<float, 2> TextPlatform::text_em(const std::string& text, std::uint32_t id) {
    const auto shaped = shape(text, id, impl_->language);
    return {shaped->em_ascent, shaped->em_descent};
}

std::array<float, 2> TextPlatform::text_line_metrics(const std::string& text, std::uint32_t id) {
    const auto shaped = shape(text, id, impl_->language);
    return {shaped->ascent, shaped->descent};
}

std::array<float, 2> TextPlatform::text_decoration_metrics(const std::string& text,
                                                            std::uint32_t id, bool rtl) {
    const auto shaped = shape_directional(text, id, impl_->language, rtl);
    return {shaped->underline_position, shaped->underline_thickness};
}

std::vector<html::DecorationInkInterval> TextPlatform::text_decoration_ink(
    const std::string& text, std::uint32_t id, const std::string& language,
    const std::string& before, const std::string& after, bool rtl, float top, float bottom) {
    const auto shaped = shape_contextual_directional(text, id, language, before, after, rtl);
    std::vector<html::DecorationInkInterval> intervals;
    for (const auto& run : shaped->runs) {
        const auto& face = impl_->faces.at(run.font.source).shaper;
        for (const auto& g : run.glyphs) {
            for (const auto& span : face.ink_intervals(g.id, shaped->font_size, top - g.y, bottom - g.y)) {
                if (intervals.size() >= 65536) throw std::length_error("Too many text ink intervals");
                intervals.push_back({g.x + span.left, g.x + span.right, run.script_tag});
            }
        }
    }
    return intervals;
}

std::string TextPlatform::resolve(const std::string& reference, const std::string& base) {
    return impl_->resources.resolve(reference, base);
}

std::string TextPlatform::read_css(const std::string& key) { return impl_->resources.read(key); }

html::Box TextPlatform::image_size(const std::string& key) { return impl_->resources.image_size(key); }

} // namespace reader_render
