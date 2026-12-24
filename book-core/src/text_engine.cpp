#include "book/core/text_engine.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <cstring>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <utility>

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_OUTLINE_H
#include FT_TRUETYPE_TABLES_H
#include <graphemebreak.h>
#include <hb-ft.h>
#include <hb-ot.h>
#include <hb.h>

namespace bookcore::text {
namespace {

float pixels(FT_Pos value) { return static_cast<float>(value) / 64.0F; }

hb_direction_t hb_direction(Direction direction) {
    switch (direction) {
    case Direction::LeftToRight: return HB_DIRECTION_LTR;
    case Direction::RightToLeft: return HB_DIRECTION_RTL;
    case Direction::TopToBottom: return HB_DIRECTION_TTB;
    case Direction::Auto: return HB_DIRECTION_INVALID;
    }
    return HB_DIRECTION_INVALID;
}

Direction direction(hb_direction_t value) {
    switch (value) {
    case HB_DIRECTION_RTL: return Direction::RightToLeft;
    case HB_DIRECTION_TTB:
    case HB_DIRECTION_BTT: return Direction::TopToBottom;
    default: return Direction::LeftToRight;
    }
}

FT_F26Dot6 size_26_6(float size) {
    if (!std::isfinite(size) || size <= 0 || size > 65536)
        throw std::invalid_argument("Invalid font size");
    return static_cast<FT_F26Dot6>(std::llround(size * 64.0));
}

bool variation_selector(char32_t value) {
    return (value >= 0xFE00 && value <= 0xFE0F) ||
           (value >= 0xE0100 && value <= 0xE01EF);
}

bool default_ignorable_for_coverage(char32_t value) {
    return value <= 0x1F || (value >= 0x7F && value <= 0x9F) ||
           value == 0xAD || value == 0x34F || value == 0x61C ||
           (value >= 0x180B && value <= 0x180F) ||
           (value >= 0x200B && value <= 0x200F) ||
           (value >= 0x202A && value <= 0x202E) ||
           (value >= 0x2060 && value <= 0x206F) ||
           (value >= 0xFFF9 && value <= 0xFFFB) || value == 0xFEFF ||
           (value >= 0xE0000 && value <= 0xE007F) || variation_selector(value);
}

std::vector<char32_t> decode_utf8(std::string_view text) {
    std::vector<char32_t> output;
    for (std::size_t offset = 0; offset < text.size();) {
        const auto lead = static_cast<unsigned char>(text[offset]);
        std::size_t count = 0;
        char32_t value = 0;
        if (lead < 0x80) { count = 1; value = lead; }
        else if ((lead & 0xE0) == 0xC0) { count = 2; value = lead & 0x1F; }
        else if ((lead & 0xF0) == 0xE0) { count = 3; value = lead & 0x0F; }
        else if ((lead & 0xF8) == 0xF0) { count = 4; value = lead & 0x07; }
        else throw std::invalid_argument("Invalid UTF-8 leading byte");
        if (offset + count > text.size()) throw std::invalid_argument("Truncated UTF-8 sequence");
        for (std::size_t index = 1; index < count; ++index) {
            const auto continuation = static_cast<unsigned char>(text[offset + index]);
            if ((continuation & 0xC0) != 0x80)
                throw std::invalid_argument("Invalid UTF-8 continuation byte");
            value = (value << 6) | (continuation & 0x3F);
        }
        const char32_t minimum[] = {0, 0, 0x80, 0x800, 0x10000};
        if (value < minimum[count] || value > 0x10FFFF ||
            (value >= 0xD800 && value <= 0xDFFF))
            throw std::invalid_argument("Invalid UTF-8 scalar");
        output.push_back(value);
        offset += count;
    }
    return output;
}

bool han(char32_t c) {
    return (c >= 0x3400 && c <= 0x9FFF) || (c >= 0x20000 && c <= 0x323AF);
}
char32_t glyph_unicode(const char* name) {
    std::string_view value(name);
    if (value.starts_with("uni") && value.size() == 7) value.remove_prefix(3);
    else if (value.starts_with("u") && value.size() >= 5 && value.size() <= 7) value.remove_prefix(1);
    else return 0;
    char32_t result = 0;
    for (const auto c : value) {
        const auto digit = c >= '0' && c <= '9' ? c-'0' : c >= 'A' && c <= 'F' ? c-'A'+10 : c >= 'a' && c <= 'f' ? c-'a'+10 : -1;
        if (digit < 0) return 0;
        result = result * 16 + digit;
    }
    return result <= 0x10FFFF && !(result >= 0xD800 && result <= 0xDFFF) ? result : 0;
}
std::map<char32_t, char32_t> substituted_cjk(FT_Face face) {
    // No family names, book ids or platform settings. Normal OpenType fonts
    // retain the default shaper, including genuine marks and cursive joining.
    if (!FT_IS_SFNT(face) || !FT_HAS_GLYPH_NAMES(face) || !face->charmap ||
        face->charmap->encoding != FT_ENCODING_UNICODE || face->units_per_EM == 0) return {};
    for (const auto tag : {FT_MAKE_TAG('G','S','U','B'), FT_MAKE_TAG('G','P','O','S'), FT_MAKE_TAG('G','D','E','F')}) {
        FT_ULong size = 0;
        if (FT_Load_Sfnt_Table(face, tag, 0, nullptr, &size) == 0 && size != 0) return {};
    }
    std::map<char32_t,char32_t> result;
    std::map<FT_UInt,char32_t> names;
    FT_UInt glyph = 0;
    auto cp = FT_Get_First_Char(face, &glyph);
    std::size_t visited = 0, marks = 0, han_mappings = 0;
    while (glyph != 0) {
        if (++visited > 131072 || result.size() > 4096) return {};
        if (cp > 0x7F && cp <= 0x10FFFF && !han(cp) && !default_ignorable_for_coverage(cp)) {
            auto cached = names.find(glyph);
            if (cached == names.end()) {
                char name[64]{};
                char32_t mapped = 0;
                if (FT_Get_Glyph_Name(face, glyph, name, sizeof(name)) == 0) mapped = glyph_unicode(name);
                const bool punctuation = (mapped >= 0x21 && mapped <= 0x7E) ||
                    (mapped >= 0x2000 && mapped <= 0x206F) || (mapped >= 0x3000 && mapped <= 0x303F) ||
                    (mapped >= 0xFF00 && mapped <= 0xFFEF);
                const auto category = hb_unicode_general_category(hb_unicode_funcs_get_default(),mapped);
                const bool spacing_punctuation = punctuation && category >= HB_UNICODE_GENERAL_CATEGORY_CONNECT_PUNCTUATION &&
                    category <= HB_UNICODE_GENERAL_CATEGORY_OPEN_PUNCTUATION;
                if (!han(mapped) && !spacing_punctuation) mapped = 0;
                // The named Han glyph must really be a full-size spacing glyph,
                // not an ordinary combining accent with an unfortunate name.
                if (mapped && (FT_Load_Glyph(face, glyph, FT_LOAD_NO_SCALE | FT_LOAD_NO_HINTING) != 0 ||
                    (han(mapped) ? (face->glyph->metrics.horiAdvance < face->units_per_EM * .75 ||
                        face->glyph->metrics.width < face->units_per_EM * .5 || face->glyph->metrics.height < face->units_per_EM * .5)
                        : (face->glyph->metrics.horiAdvance <= 0 || face->glyph->metrics.width <= 0 || face->glyph->metrics.height <= 0)))) mapped = 0;
                cached = names.emplace(glyph,mapped).first;
            }
            if (cached->second) {
                result.emplace(static_cast<char32_t>(cp),cached->second);
                const auto category = hb_unicode_general_category(hb_unicode_funcs_get_default(),cp);
                if (han(cached->second)) ++han_mappings;
                if (han(cached->second) && (category == HB_UNICODE_GENERAL_CATEGORY_NON_SPACING_MARK ||
                    category == HB_UNICODE_GENERAL_CATEGORY_SPACING_MARK ||
                    category == HB_UNICODE_GENERAL_CATEGORY_ENCLOSING_MARK)) ++marks;
            }
        }
        cp = FT_Get_Next_Char(face,cp,&glyph);
    }
    // Multiple independent mappings, including several proven false marks,
    // are required. A single symbol/alternate glyph can never enable this.
    if (han_mappings < 16 || marks < 4) return {};
    return result;
}

struct ClusterRange { std::uint32_t begin = 0, end = 0; };

std::vector<ClusterRange> grapheme_ranges(std::string_view text,
                                          const std::string& language) {
    std::vector<ClusterRange> output;
    if (text.empty()) return output;
    // Validate first; libunibreak is then only responsible for UAX #29.
    (void)decode_utf8(text);
    std::vector<char> breaks(text.size());
    set_graphemebreaks_utf8(reinterpret_cast<const utf8_t*>(text.data()), text.size(),
        language.empty() ? nullptr : language.c_str(), breaks.data());
    std::size_t begin = 0;
    for (std::size_t index = 0; index < text.size(); ++index) {
        if (breaks[index] == GRAPHEMEBREAK_BREAK || index + 1 == text.size()) {
            output.push_back({static_cast<std::uint32_t>(begin),
                              static_cast<std::uint32_t>(index + 1)});
            begin = index + 1;
        }
    }
    return output;
}

struct Coverage { bool base = true; bool variations = true; };

Coverage coverage(const FontFace& face, std::string_view cluster) {
    Coverage result;
    char32_t previous = 0;
    for (const auto scalar : decode_utf8(cluster)) {
        if (variation_selector(scalar)) {
            if (previous != 0 && !face.has_glyph(previous, scalar)) result.variations = false;
            continue;
        }
        if (!default_ignorable_for_coverage(scalar) && !face.has_glyph(scalar))
            result.base = false;
        if (!default_ignorable_for_coverage(scalar)) previous = scalar;
    }
    return result;
}

std::uint32_t choose_face(std::span<const FontFace> cascade,
                          std::string_view cluster) {
    std::optional<std::uint32_t> base_match;
    for (std::size_t index = 0; index < cascade.size(); ++index) {
        const auto match = coverage(cascade[index], cluster);
        if (!match.base) continue;
        if (!base_match) base_match = static_cast<std::uint32_t>(index);
        if (match.variations) return static_cast<std::uint32_t>(index);
    }
    return base_match.value_or(static_cast<std::uint32_t>(cascade.size() - 1));
}

std::vector<Feature> segment_features(const ShapeRequest& request,
                                      std::uint32_t begin, std::uint32_t end) {
    std::vector<Feature> output;
    for (const auto& feature : request.features) {
        const auto feature_end = feature.source_end == UINT32_MAX ?
            static_cast<std::uint32_t>(request.utf8.size()) : feature.source_end;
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

} // namespace

struct TextEngine::Impl {
    FT_Library library = nullptr;
    // FreeType permits independent faces to shape concurrently, but face
    // creation/destruction on one FT_Library must be serialized.
    mutable std::mutex face_lifecycle_mutex;

    Impl() {
        if (FT_Init_FreeType(&library) != 0)
            throw std::runtime_error("FreeType initialization failed");
    }
    ~Impl() { if (library) FT_Done_FreeType(library); }
};

struct FontFace::Impl {
    std::shared_ptr<TextEngine::Impl> engine;
    std::shared_ptr<const std::vector<std::uint8_t>> bytes;
    FT_Face face = nullptr;
    hb_font_t* font = nullptr;
    mutable std::mutex mutex;
    std::map<char32_t,char32_t> substituted;
    hb_unicode_funcs_t* unicode = nullptr;
    static hb_codepoint_t mapped(hb_codepoint_t c, void* data) {
        const auto& values = *static_cast<const std::map<char32_t,char32_t>*>(data);
        const auto found = values.find(c);
        return found == values.end() ? c : found->second;
    }
    // Shared with every alias of this face and protected by mutex. The face
    // and variation axes are private/immutable outside these locked methods.
    std::optional<FT_F26Dot6> configured_size;

    Impl(std::shared_ptr<TextEngine::Impl> owner,
         std::shared_ptr<const std::vector<std::uint8_t>> source,
         std::uint32_t face_index, std::span<const Variation> variations)
        : engine(std::move(owner)), bytes(std::move(source)) {
        if (!bytes || bytes->empty() ||
            bytes->size() > static_cast<std::size_t>(std::numeric_limits<FT_Long>::max()))
            throw std::invalid_argument("Invalid font data size");
        if (variations.size() > 64)
            throw std::invalid_argument("Font variation axis limit exceeded");
        std::vector<hb_variation_t> native_variations;
        native_variations.reserve(variations.size());
        for (const auto& variation : variations) {
            if (variation.tag == 0 || !std::isfinite(variation.value))
                throw std::invalid_argument("Invalid font variation axis");
            native_variations.push_back({variation.tag, variation.value});
        }

        std::lock_guard library_lock(engine->face_lifecycle_mutex);
        const auto error = FT_New_Memory_Face(engine->library, bytes->data(),
            static_cast<FT_Long>(bytes->size()), static_cast<FT_Long>(face_index), &face);
        if (error != 0) throw std::invalid_argument("Unsupported or corrupt font data");
        font = hb_ft_font_create_referenced(face);
        if (!font) {
            FT_Done_Face(face); face = nullptr;
            throw std::runtime_error("HarfBuzz font creation failed");
        }
        hb_ft_font_set_load_flags(font, FT_LOAD_DEFAULT | FT_LOAD_NO_HINTING);
        substituted = substituted_cjk(face);
        if (!substituted.empty()) {
            unicode = hb_unicode_funcs_create(hb_unicode_funcs_get_default());
            auto* data = &substituted;
            hb_unicode_funcs_set_general_category_func(unicode, [](hb_unicode_funcs_t*, hb_codepoint_t c, void* d) {
                return hb_unicode_general_category(hb_unicode_funcs_get_default(),mapped(c,d));
            },data,nullptr);
            hb_unicode_funcs_set_combining_class_func(unicode, [](hb_unicode_funcs_t*, hb_codepoint_t c, void* d) {
                return hb_unicode_combining_class(hb_unicode_funcs_get_default(),mapped(c,d));
            },data,nullptr);
            hb_unicode_funcs_set_script_func(unicode, [](hb_unicode_funcs_t*, hb_codepoint_t c, void* d) {
                return hb_unicode_script(hb_unicode_funcs_get_default(),mapped(c,d));
            },data,nullptr);
            hb_unicode_funcs_set_mirroring_func(unicode, [](hb_unicode_funcs_t*, hb_codepoint_t c, void* d) {
                return mapped(c,d) == c ? hb_unicode_mirroring(hb_unicode_funcs_get_default(),c) : c;
            },data,nullptr);
            hb_unicode_funcs_set_decompose_func(unicode, [](hb_unicode_funcs_t*, hb_codepoint_t c, hb_codepoint_t* a, hb_codepoint_t* b, void* d) -> hb_bool_t {
                return mapped(c,d) == c && hb_unicode_decompose(hb_unicode_funcs_get_default(),c,a,b);
            },data,nullptr);
            hb_unicode_funcs_set_compose_func(unicode, [](hb_unicode_funcs_t*, hb_codepoint_t a, hb_codepoint_t b, hb_codepoint_t* out, void* d) -> hb_bool_t {
                return mapped(a,d) == a && mapped(b,d) == b && hb_unicode_compose(hb_unicode_funcs_get_default(),a,b,out);
            },data,nullptr);
            hb_unicode_funcs_make_immutable(unicode);
        }
        if (!native_variations.empty()) {
            hb_font_set_variations(font, native_variations.data(),
                                   static_cast<unsigned>(native_variations.size()));
            // HarfBuzz 11+ synchronizes hb-ft automatically; the explicit call
            // also keeps the contract correct if the pinned version changes.
            (void)hb_ft_hb_font_changed(font);
        }
    }

    ~Impl() {
        if (unicode) hb_unicode_funcs_destroy(unicode);
        if (font) hb_font_destroy(font);
        if (face) {
            std::lock_guard library_lock(engine->face_lifecycle_mutex);
            FT_Done_Face(face);
        }
    }

    void set_size(float size) {
        const auto fixed = size_26_6(size);
        // Validate first, and compare the actual 26.6 size given to FreeType.
        // Refreshing an unchanged face clears hb-ft's glyph-advance cache and
        // repeats size/variation synchronization on every short text fragment.
        if (configured_size && *configured_size == fixed) return;
        if (FT_Set_Char_Size(face, 0, fixed, 72, 72) != 0 && face->num_fixed_sizes == 0)
            throw std::runtime_error("FreeType font sizing failed");
        hb_font_set_scale(font, fixed, fixed);
        // hb-ft selects and transforms a fixed bitmap strike when scalable
        // outlines are unavailable (notably Android color emoji fonts).
        hb_ft_font_changed(font);
        // hb_ft_font_changed resets the scale to the selected strike. Restore
        // logical sizing for bitmap-only faces; hb-ft then scales that strike.
        // Scalable/variable fonts retain their exact FreeType-derived scale.
        if (!FT_IS_SCALABLE(face) && face->num_fixed_sizes)
            hb_font_set_scale(font, fixed, fixed);
        if (!face->size) throw std::runtime_error("FreeType font sizing failed");
        configured_size = fixed;
    }
};

TextEngine::TextEngine() : impl_(std::make_shared<Impl>()) {}
TextEngine::~TextEngine() = default;
TextEngine::TextEngine(TextEngine&&) noexcept = default;
TextEngine& TextEngine::operator=(TextEngine&&) noexcept = default;

FontFace TextEngine::load_font(std::span<const std::uint8_t> bytes,
                               std::uint32_t face_index,
                               std::span<const Variation> variations) const {
    return load_font(std::make_shared<const std::vector<std::uint8_t>>(
                         bytes.begin(), bytes.end()),
                     face_index, variations);
}

FontFace TextEngine::load_font(
    std::shared_ptr<const std::vector<std::uint8_t>> bytes,
    std::uint32_t face_index,
    std::span<const Variation> variations) const {
    if (!impl_) throw std::logic_error("TextEngine has been moved from");
    return FontFace(std::make_shared<FontFace::Impl>(
        impl_, std::move(bytes), face_index, variations));
}

FontFace::FontFace(std::shared_ptr<Impl> impl) : impl_(std::move(impl)) {}
FontFace::operator bool() const noexcept { return static_cast<bool>(impl_); }

bool FontFace::has_glyph(char32_t codepoint, char32_t variation_selector) const {
    if (!impl_) throw std::logic_error("FontFace is empty");
    if (unicode_ranges_ && !unicode_contains(*unicode_ranges_, codepoint)) return false;
    const auto valid_scalar = [](char32_t value) {
        return value <= 0x10FFFF && !(value >= 0xD800 && value <= 0xDFFF);
    };
    if (!valid_scalar(codepoint) ||
        (variation_selector != 0 && !valid_scalar(variation_selector))) {
        throw std::invalid_argument("Invalid Unicode scalar");
    }
    std::lock_guard lock(impl_->mutex);
    hb_codepoint_t glyph = 0;
    if (variation_selector != 0) {
        return hb_font_get_variation_glyph(impl_->font,
            static_cast<hb_codepoint_t>(codepoint),
            static_cast<hb_codepoint_t>(variation_selector), &glyph);
    }
    return hb_font_get_nominal_glyph(impl_->font,
        static_cast<hb_codepoint_t>(codepoint), &glyph);
}

FontFace FontFace::with_unicode_ranges(std::span<const UnicodeRange> ranges) const {
    if (!impl_ || !valid_unicode_ranges(ranges)) throw std::invalid_argument("Invalid font Unicode coverage");
    auto face = *this;
    face.unicode_ranges_ = std::make_shared<const std::vector<UnicodeRange>>(ranges.begin(), ranges.end());
    return face;
}
bool FontFace::supports_cluster(std::string_view cluster) const {
    const auto result = coverage(*this, cluster);
    return result.base && result.variations;
}

bool FontFace::has_substitution(std::uint32_t feature) const {
    if (!impl_) throw std::logic_error("FontFace is empty");
    std::lock_guard lock(impl_->mutex);
    const hb_tag_t wanted[] = {feature, HB_TAG_NONE};
    auto* found = hb_set_create();
    hb_ot_layout_collect_features(hb_font_get_face(impl_->font), HB_OT_TAG_GSUB, nullptr, nullptr, wanted, found);
    const bool any = !hb_set_is_empty(found);
    hb_set_destroy(found);
    return any;
}

FontMetrics FontFace::metrics(float font_size) const {
    if (!impl_) throw std::logic_error("FontFace is empty");
    std::lock_guard lock(impl_->mutex);
    impl_->set_size(font_size);
    hb_font_extents_t extents{};
    if (!hb_font_get_h_extents(impl_->font, &extents))
        throw std::runtime_error("HarfBuzz font metrics unavailable");
    FontMetrics out;
    out.ascent = pixels(extents.ascender);
    out.descent = -pixels(extents.descender);
    out.line_height = out.ascent + out.descent + pixels(extents.line_gap);
    float em_ratio = 0;
    if (const auto* os2 = static_cast<const TT_OS2*>(
            FT_Get_Sfnt_Table(impl_->face, ft_sfnt_os2)); os2) {
        const auto typo_ascent = static_cast<int>(os2->sTypoAscender);
        const auto typo_descent = -static_cast<int>(os2->sTypoDescender);
        if (typo_ascent > 0 && typo_descent >= 0 &&
            typo_ascent <= std::numeric_limits<int>::max() - typo_descent &&
            typo_ascent + typo_descent > 0) {
            em_ratio = static_cast<float>(typo_ascent) /
                static_cast<float>(typo_ascent + typo_descent);
        }
    }
    if (!(em_ratio > 0 && em_ratio <= 1)) {
        const auto total = out.ascent + out.descent;
        em_ratio = total > 0 ? std::clamp(out.ascent / total, 0.f, 1.f) : .5f;
    }
    out.em_ascent = font_size * em_ratio;
    out.em_descent = font_size - out.em_ascent;

    out.x_height = font_size * .5f;
    const auto x_glyph = FT_Get_Char_Index(impl_->face, static_cast<FT_ULong>('x'));
    if (x_glyph != 0 && FT_Load_Glyph(
            impl_->face, x_glyph, FT_LOAD_DEFAULT | FT_LOAD_NO_HINTING) == 0) {
        const auto x_height = pixels(impl_->face->glyph->metrics.height);
        if (std::isfinite(x_height) && x_height > 0) out.x_height = x_height;
    }
    const auto& metrics = impl_->face->size->metrics;
    const float metric_scale = impl_->face->num_fixed_sizes != 0 && metrics.y_ppem != 0 ?
        font_size / static_cast<float>(metrics.y_ppem) : 1.0F;
    out.underline_position = -pixels(FT_MulFix(impl_->face->underline_position,
                                                metrics.y_scale)) * metric_scale;
    out.underline_thickness = pixels(FT_MulFix(impl_->face->underline_thickness,
                                                metrics.y_scale)) * metric_scale;
    return out;
}

float FontFace::glyph_advance(std::uint32_t glyph_id, float font_size) const {
    if (!impl_) throw std::logic_error("FontFace is empty");
    std::lock_guard lock(impl_->mutex);
    impl_->set_size(font_size);
    auto* font = impl_->font;
    if (glyph_id >= hb_face_get_glyph_count(hb_font_get_face(font))) return 0;
    return pixels(hb_font_get_glyph_h_advance(font, glyph_id));
}

std::optional<MathMetrics> FontFace::math_metrics(float font_size) const {
    if (!impl_) throw std::logic_error("FontFace is empty");
    std::lock_guard lock(impl_->mutex);
    impl_->set_size(font_size);
    auto* font = impl_->font;
    if (!hb_ot_math_has_data(hb_font_get_face(font))) return std::nullopt;

    // HarfBuzz scales dimensions along their declared axis. Three percentage
    // constants are raw integers and must not undergo the 26.6 conversion.
    const auto length = [font](hb_ot_math_constant_t key) {
        return pixels(hb_ot_math_get_constant(font, key));
    };
    const auto percent = [font](hb_ot_math_constant_t key) {
        return static_cast<float>(hb_ot_math_get_constant(font, key));
    };
    MathMetrics m;
    m.script_percent_scale_down = percent(HB_OT_MATH_CONSTANT_SCRIPT_PERCENT_SCALE_DOWN);
    m.script_script_percent_scale_down = percent(HB_OT_MATH_CONSTANT_SCRIPT_SCRIPT_PERCENT_SCALE_DOWN);
    m.delimited_sub_formula_min_height = length(HB_OT_MATH_CONSTANT_DELIMITED_SUB_FORMULA_MIN_HEIGHT);
    m.display_operator_min_height = length(HB_OT_MATH_CONSTANT_DISPLAY_OPERATOR_MIN_HEIGHT);
    m.math_leading = length(HB_OT_MATH_CONSTANT_MATH_LEADING);
    m.axis_height = length(HB_OT_MATH_CONSTANT_AXIS_HEIGHT);
    m.accent_base_height = length(HB_OT_MATH_CONSTANT_ACCENT_BASE_HEIGHT);
    m.flattened_accent_base_height = length(HB_OT_MATH_CONSTANT_FLATTENED_ACCENT_BASE_HEIGHT);

    m.subscript_shift_down = length(HB_OT_MATH_CONSTANT_SUBSCRIPT_SHIFT_DOWN);
    m.subscript_top_max = length(HB_OT_MATH_CONSTANT_SUBSCRIPT_TOP_MAX);
    m.subscript_baseline_drop_min = length(HB_OT_MATH_CONSTANT_SUBSCRIPT_BASELINE_DROP_MIN);
    m.superscript_shift_up = length(HB_OT_MATH_CONSTANT_SUPERSCRIPT_SHIFT_UP);
    m.superscript_shift_up_cramped = length(HB_OT_MATH_CONSTANT_SUPERSCRIPT_SHIFT_UP_CRAMPED);
    m.superscript_bottom_min = length(HB_OT_MATH_CONSTANT_SUPERSCRIPT_BOTTOM_MIN);
    m.superscript_baseline_drop_max = length(HB_OT_MATH_CONSTANT_SUPERSCRIPT_BASELINE_DROP_MAX);
    m.sub_superscript_gap_min = length(HB_OT_MATH_CONSTANT_SUB_SUPERSCRIPT_GAP_MIN);
    m.superscript_bottom_max_with_subscript =
        length(HB_OT_MATH_CONSTANT_SUPERSCRIPT_BOTTOM_MAX_WITH_SUBSCRIPT);
    m.space_after_script = length(HB_OT_MATH_CONSTANT_SPACE_AFTER_SCRIPT);

    m.upper_limit_gap_min = length(HB_OT_MATH_CONSTANT_UPPER_LIMIT_GAP_MIN);
    m.upper_limit_baseline_rise_min = length(HB_OT_MATH_CONSTANT_UPPER_LIMIT_BASELINE_RISE_MIN);
    m.lower_limit_gap_min = length(HB_OT_MATH_CONSTANT_LOWER_LIMIT_GAP_MIN);
    m.lower_limit_baseline_drop_min = length(HB_OT_MATH_CONSTANT_LOWER_LIMIT_BASELINE_DROP_MIN);

    m.stack_top_shift_up = length(HB_OT_MATH_CONSTANT_STACK_TOP_SHIFT_UP);
    m.stack_top_display_style_shift_up = length(HB_OT_MATH_CONSTANT_STACK_TOP_DISPLAY_STYLE_SHIFT_UP);
    m.stack_bottom_shift_down = length(HB_OT_MATH_CONSTANT_STACK_BOTTOM_SHIFT_DOWN);
    m.stack_bottom_display_style_shift_down =
        length(HB_OT_MATH_CONSTANT_STACK_BOTTOM_DISPLAY_STYLE_SHIFT_DOWN);
    m.stack_gap_min = length(HB_OT_MATH_CONSTANT_STACK_GAP_MIN);
    m.stack_display_style_gap_min = length(HB_OT_MATH_CONSTANT_STACK_DISPLAY_STYLE_GAP_MIN);
    m.stretch_stack_top_shift_up = length(HB_OT_MATH_CONSTANT_STRETCH_STACK_TOP_SHIFT_UP);
    m.stretch_stack_bottom_shift_down = length(HB_OT_MATH_CONSTANT_STRETCH_STACK_BOTTOM_SHIFT_DOWN);
    m.stretch_stack_gap_above_min = length(HB_OT_MATH_CONSTANT_STRETCH_STACK_GAP_ABOVE_MIN);
    m.stretch_stack_gap_below_min = length(HB_OT_MATH_CONSTANT_STRETCH_STACK_GAP_BELOW_MIN);

    m.fraction_numerator_shift_up = length(HB_OT_MATH_CONSTANT_FRACTION_NUMERATOR_SHIFT_UP);
    m.fraction_numerator_display_style_shift_up =
        length(HB_OT_MATH_CONSTANT_FRACTION_NUMERATOR_DISPLAY_STYLE_SHIFT_UP);
    m.fraction_denominator_shift_down = length(HB_OT_MATH_CONSTANT_FRACTION_DENOMINATOR_SHIFT_DOWN);
    m.fraction_denominator_display_style_shift_down =
        length(HB_OT_MATH_CONSTANT_FRACTION_DENOMINATOR_DISPLAY_STYLE_SHIFT_DOWN);
    m.fraction_numerator_gap_min = length(HB_OT_MATH_CONSTANT_FRACTION_NUMERATOR_GAP_MIN);
    m.fraction_num_display_style_gap_min = length(HB_OT_MATH_CONSTANT_FRACTION_NUM_DISPLAY_STYLE_GAP_MIN);
    m.fraction_rule_thickness = length(HB_OT_MATH_CONSTANT_FRACTION_RULE_THICKNESS);
    m.fraction_denominator_gap_min = length(HB_OT_MATH_CONSTANT_FRACTION_DENOMINATOR_GAP_MIN);
    m.fraction_denom_display_style_gap_min = length(HB_OT_MATH_CONSTANT_FRACTION_DENOM_DISPLAY_STYLE_GAP_MIN);
    m.skewed_fraction_horizontal_gap = length(HB_OT_MATH_CONSTANT_SKEWED_FRACTION_HORIZONTAL_GAP);
    m.skewed_fraction_vertical_gap = length(HB_OT_MATH_CONSTANT_SKEWED_FRACTION_VERTICAL_GAP);

    m.overbar_vertical_gap = length(HB_OT_MATH_CONSTANT_OVERBAR_VERTICAL_GAP);
    m.overbar_rule_thickness = length(HB_OT_MATH_CONSTANT_OVERBAR_RULE_THICKNESS);
    m.overbar_extra_ascender = length(HB_OT_MATH_CONSTANT_OVERBAR_EXTRA_ASCENDER);
    m.underbar_vertical_gap = length(HB_OT_MATH_CONSTANT_UNDERBAR_VERTICAL_GAP);
    m.underbar_rule_thickness = length(HB_OT_MATH_CONSTANT_UNDERBAR_RULE_THICKNESS);
    m.underbar_extra_descender = length(HB_OT_MATH_CONSTANT_UNDERBAR_EXTRA_DESCENDER);

    m.radical_vertical_gap = length(HB_OT_MATH_CONSTANT_RADICAL_VERTICAL_GAP);
    m.radical_display_style_vertical_gap = length(HB_OT_MATH_CONSTANT_RADICAL_DISPLAY_STYLE_VERTICAL_GAP);
    m.radical_rule_thickness = length(HB_OT_MATH_CONSTANT_RADICAL_RULE_THICKNESS);
    m.radical_extra_ascender = length(HB_OT_MATH_CONSTANT_RADICAL_EXTRA_ASCENDER);
    m.radical_kern_before_degree = length(HB_OT_MATH_CONSTANT_RADICAL_KERN_BEFORE_DEGREE);
    m.radical_kern_after_degree = length(HB_OT_MATH_CONSTANT_RADICAL_KERN_AFTER_DEGREE);
    m.radical_degree_bottom_raise_percent = percent(HB_OT_MATH_CONSTANT_RADICAL_DEGREE_BOTTOM_RAISE_PERCENT);
    return m;
}

MathStretch FontFace::math_stretch(std::uint32_t glyph_id, float font_size, MathAxis axis) const {
    if (!impl_) throw std::logic_error("FontFace is empty");
    if (axis != MathAxis::Vertical && axis != MathAxis::Horizontal)
        throw std::invalid_argument("Invalid math stretch axis");
    std::lock_guard lock(impl_->mutex);
    impl_->set_size(font_size);
    auto* font = impl_->font;
    auto* face = hb_font_get_face(font);
    const auto glyphs = hb_face_get_glyph_count(face);
    if (glyph_id >= glyphs || !hb_ot_math_has_data(face)) return {};

    // OpenType gives vertical assemblies in bottom-to-top construction
    // order. Preserve that order and let layout choose repeats and overlap.
    const auto direction = axis == MathAxis::Vertical ? HB_DIRECTION_BTT : HB_DIRECTION_LTR;
    MathStretch result;
    unsigned count = hb_ot_math_get_glyph_variants(font, glyph_id, direction, 0, nullptr, nullptr);
    if (count) {
        std::vector<hb_ot_math_glyph_variant_t> variants(count);
        hb_ot_math_get_glyph_variants(font, glyph_id, direction, 0, &count, variants.data());
        result.variants.reserve(count);
        for (unsigned i = 0; i < count; ++i) {
            const auto& v = variants[i];
            if (v.glyph < glyphs && v.advance > 0)
                result.variants.push_back({v.glyph, pixels(v.advance)});
        }
    }
    count = hb_ot_math_get_glyph_assembly(font, glyph_id, direction, 0, nullptr, nullptr, nullptr);
    if (count) {
        hb_position_t correction = 0;
        std::vector<hb_ot_math_glyph_part_t> parts(count);
        hb_ot_math_get_glyph_assembly(font, glyph_id, direction, 0, &count, parts.data(), &correction);
        result.parts.reserve(count);
        for (unsigned i = 0; i < count; ++i) {
            const auto& p = parts[i];
            // A damaged assembly cannot be repaired by omitting a part.
            // Independently usable size variants are still available.
            if (p.glyph >= glyphs || p.full_advance <= 0) {
                result.parts.clear();
                return result;
            }
            result.parts.push_back({p.glyph, pixels(p.start_connector_length),
                                    pixels(p.end_connector_length), pixels(p.full_advance),
                                    (p.flags & HB_OT_MATH_GLYPH_PART_FLAG_EXTENDER) != 0});
        }
        result.italic_correction = pixels(correction);
        result.min_overlap = pixels(hb_ot_math_get_min_connector_overlap(font, direction));
    }
    return result;
}

float FontFace::math_italic_correction(std::uint32_t glyph_id, float font_size) const {
    if (!impl_) throw std::logic_error("FontFace is empty");
    std::lock_guard lock(impl_->mutex);
    impl_->set_size(font_size);
    auto* font = impl_->font;
    if (glyph_id >= hb_face_get_glyph_count(hb_font_get_face(font))) return 0;
    return pixels(hb_ot_math_get_glyph_italics_correction(font, glyph_id));
}

std::vector<InkInterval> FontFace::ink_intervals(
    std::uint32_t glyph_id, float font_size,
    float band_top, float band_bottom, InkTransform transform) const {
    if (!impl_) throw std::logic_error("FontFace is empty");
    if (!std::isfinite(band_top) || !std::isfinite(band_bottom))
        throw std::invalid_argument("Invalid glyph ink band");
    if (!std::isfinite(transform.embolden_em) || transform.embolden_em < 0 ||
        transform.embolden_em > 1 || !std::isfinite(transform.skew_x) ||
        std::abs(transform.skew_x) > 16)
        throw std::invalid_argument("Invalid glyph ink transform");
    if (band_bottom < band_top) std::swap(band_top, band_bottom);
    std::lock_guard lock(impl_->mutex);
    impl_->set_size(font_size);
    if (FT_Load_Glyph(impl_->face, glyph_id, FT_LOAD_DEFAULT | FT_LOAD_NO_HINTING) != 0)
        return {};
    if (impl_->face->glyph->format == FT_GLYPH_FORMAT_OUTLINE) {
        // Transform only the freshly loaded slot, never shared FT_Face state.
        // The raster backend's shear precedes outline emboldening. Do not use
        // FT_GlyphSlot_Embolden: it also changes advances, unlike positioned paint.
        if (transform.skew_x != 0) {
            FT_Matrix shear{0x10000, static_cast<FT_Fixed>(
                std::lround(-transform.skew_x * 65536.f)), 0, 0x10000};
            FT_Outline_Transform(&impl_->face->glyph->outline, &shear);
        }
        if (transform.embolden_em != 0) {
            const auto em = FT_MulFix(impl_->face->units_per_EM, impl_->face->size->metrics.y_scale);
            const auto strength = static_cast<FT_Pos>(em * static_cast<double>(transform.embolden_em));
            if (FT_Outline_Embolden(&impl_->face->glyph->outline, strength) != 0) return {};
        }
    }

    struct Point { float x = 0, y = 0; };
    struct Edge { Point a, b; };
    struct OutlineSink {
        std::vector<Edge> edges;
        Point start{}, current{};
        bool open = false;
        static Point point(const FT_Vector& value) {
            return {pixels(value.x), -pixels(value.y)};
        }
        void close() {
            if (open && (current.x != start.x || current.y != start.y))
                edges.push_back({current, start});
            open = false;
        }
        void move(Point value) { close(); start = current = value; open = true; }
        void line(Point value) {
            if (!open) move(value);
            else { edges.push_back({current, value}); current = value; }
        }
        void quadratic(Point control, Point end) {
            const auto begin = current;
            constexpr int steps = 10;
            for (int index = 1; index <= steps; ++index) {
                const float t = static_cast<float>(index) / steps;
                const float u = 1.f - t;
                line({u * u * begin.x + 2 * u * t * control.x + t * t * end.x,
                      u * u * begin.y + 2 * u * t * control.y + t * t * end.y});
            }
        }
        void cubic(Point first, Point second, Point end) {
            const auto begin = current;
            constexpr int steps = 14;
            for (int index = 1; index <= steps; ++index) {
                const float t = static_cast<float>(index) / steps;
                const float u = 1.f - t;
                line({u * u * u * begin.x + 3 * u * u * t * first.x +
                          3 * u * t * t * second.x + t * t * t * end.x,
                      u * u * u * begin.y + 3 * u * u * t * first.y +
                          3 * u * t * t * second.y + t * t * t * end.y});
            }
        }
    } sink;

    if (impl_->face->glyph->format == FT_GLYPH_FORMAT_OUTLINE &&
        impl_->face->glyph->outline.n_contours > 0) {
        FT_Outline_Funcs functions{};
        functions.move_to = [](const FT_Vector* to, void* user) {
            static_cast<OutlineSink*>(user)->move(OutlineSink::point(*to)); return 0;
        };
        functions.line_to = [](const FT_Vector* to, void* user) {
            static_cast<OutlineSink*>(user)->line(OutlineSink::point(*to)); return 0;
        };
        functions.conic_to = [](const FT_Vector* control, const FT_Vector* to, void* user) {
            static_cast<OutlineSink*>(user)->quadratic(
                OutlineSink::point(*control), OutlineSink::point(*to)); return 0;
        };
        functions.cubic_to = [](const FT_Vector* first, const FT_Vector* second,
                                const FT_Vector* to, void* user) {
            static_cast<OutlineSink*>(user)->cubic(
                OutlineSink::point(*first), OutlineSink::point(*second),
                OutlineSink::point(*to)); return 0;
        };
        if (FT_Outline_Decompose(&impl_->face->glyph->outline, &functions, &sink) != 0)
            return {};
        sink.close();
    } else if (impl_->face->glyph->format == FT_GLYPH_FORMAT_BITMAP) {
        const auto& slot = *impl_->face->glyph;
        const float top = -static_cast<float>(slot.bitmap_top);
        const float bottom = top + static_cast<float>(slot.bitmap.rows);
        if (bottom >= band_top && top <= band_bottom)
            return {{static_cast<float>(slot.bitmap_left),
                     static_cast<float>(slot.bitmap_left + slot.bitmap.width)}};
        return {};
    } else return {};

    std::vector<InkInterval> output;
    const float height = std::max(.01f, band_bottom - band_top);
    for (const float fraction : {.1f, .3f, .5f, .7f, .9f}) {
        const float y = band_top + height * fraction;
        std::vector<float> crossings;
        crossings.reserve(sink.edges.size());
        for (const auto& edge : sink.edges) {
            if (!((edge.a.y <= y && edge.b.y > y) ||
                  (edge.b.y <= y && edge.a.y > y))) continue;
            const float t = (y - edge.a.y) / (edge.b.y - edge.a.y);
            crossings.push_back(edge.a.x + t * (edge.b.x - edge.a.x));
        }
        std::sort(crossings.begin(), crossings.end());
        for (std::size_t index = 0; index + 1 < crossings.size(); index += 2) {
            if (crossings[index + 1] > crossings[index])
                output.push_back({crossings[index], crossings[index + 1]});
        }
    }
    std::sort(output.begin(), output.end(), [](const auto& left, const auto& right) {
        return left.left < right.left;
    });
    std::vector<InkInterval> merged;
    for (const auto& interval : output) {
        if (merged.empty() || interval.left > merged.back().right)
            merged.push_back(interval);
        else
            merged.back().right = std::max(merged.back().right, interval.right);
    }
    return merged;
}

std::optional<InkBounds> FontFace::ink_bounds(
    std::uint32_t glyph_id, float font_size, InkTransform transform) const {
    if (!impl_) throw std::logic_error("FontFace is empty");
    if (!std::isfinite(transform.embolden_em) || transform.embolden_em < 0 ||
        transform.embolden_em > 1 || !std::isfinite(transform.skew_x) ||
        std::abs(transform.skew_x) > 16)
        throw std::invalid_argument("Invalid glyph ink transform");
    std::lock_guard lock(impl_->mutex);
    impl_->set_size(font_size);
    if (FT_Load_Glyph(impl_->face, glyph_id, FT_LOAD_DEFAULT | FT_LOAD_NO_HINTING) != 0)
        return std::nullopt;
    auto* slot = impl_->face->glyph;
    if (slot->format == FT_GLYPH_FORMAT_OUTLINE) {
        if (transform.skew_x != 0) {
            FT_Matrix shear{0x10000, static_cast<FT_Fixed>(
                std::lround(-transform.skew_x * 65536.f)), 0, 0x10000};
            FT_Outline_Transform(&slot->outline, &shear);
        }
        if (transform.embolden_em != 0) {
            const auto em = FT_MulFix(impl_->face->units_per_EM,
                                      impl_->face->size->metrics.y_scale);
            const auto strength = static_cast<FT_Pos>(
                em * static_cast<double>(transform.embolden_em));
            if (FT_Outline_Embolden(&slot->outline, strength) != 0) return std::nullopt;
        }
        if (slot->outline.n_contours <= 0) return std::nullopt;
        FT_BBox bounds{};
        FT_Outline_Get_CBox(&slot->outline, &bounds);
        const InkBounds result{pixels(bounds.xMin), -pixels(bounds.yMax),
                               pixels(bounds.xMax), -pixels(bounds.yMin)};
        if (result.right <= result.left || result.bottom <= result.top) return std::nullopt;
        return result;
    }
    if (slot->format == FT_GLYPH_FORMAT_BITMAP && slot->bitmap.width && slot->bitmap.rows) {
        const float left = static_cast<float>(slot->bitmap_left);
        const float top = -static_cast<float>(slot->bitmap_top);
        return InkBounds{left, top, left + static_cast<float>(slot->bitmap.width),
                         top + static_cast<float>(slot->bitmap.rows)};
    }
    return std::nullopt;
}

bool FontFace::has_substituted_cjk() const noexcept { return impl_ && !impl_->substituted.empty(); }
char32_t FontFace::layout_codepoint(char32_t original) const noexcept {
    if (!impl_ || (unicode_ranges_ && !std::any_of(unicode_ranges_->begin(),unicode_ranges_->end(),[&](const auto& range) { return original >= range.first && original <= range.last; }))) return original;
    const auto found = impl_->substituted.find(original);
    return found == impl_->substituted.end() ? original : found->second;
}

GlyphRun FontFace::shape(const ShapeRequest& request) const {
    if (!impl_) throw std::logic_error("FontFace is empty");
    if (request.utf8.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()))
        throw std::length_error("Text run exceeds HarfBuzz limit");

    std::lock_guard lock(impl_->mutex);
    impl_->set_size(request.font_size);

    auto* buffer = hb_buffer_create();
    if (!buffer || !hb_buffer_allocation_successful(buffer)) {
        if (buffer) hb_buffer_destroy(buffer);
        throw std::bad_alloc();
    }
    const bool contextual = !request.context_utf8.empty();
    const auto context = contextual ? request.context_utf8 : request.utf8;
    const auto item_begin = contextual ? request.context_begin : 0U;
    if (item_begin > context.size() || request.utf8.size() > context.size() - item_begin ||
        context.substr(item_begin, request.utf8.size()) != request.utf8) {
        hb_buffer_destroy(buffer);
        throw std::invalid_argument("Shaping context does not contain the requested run");
    }
    if (context.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()) ||
        item_begin > static_cast<std::uint32_t>(std::numeric_limits<int>::max()) ||
        request.utf8.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        hb_buffer_destroy(buffer);
        throw std::length_error("Shaping context exceeds HarfBuzz limit");
    }
    const auto context_length = static_cast<int>(context.size());
    const auto length = static_cast<int>(request.utf8.size());
    if (impl_->unicode) hb_buffer_set_unicode_funcs(buffer,impl_->unicode);
    hb_buffer_add_utf8(buffer, context.data(), context_length,
                       static_cast<unsigned>(item_begin), length);
    hb_buffer_set_cluster_level(buffer, HB_BUFFER_CLUSTER_LEVEL_MONOTONE_GRAPHEMES);
    if (const auto requested = hb_direction(request.direction);
        requested != HB_DIRECTION_INVALID) hb_buffer_set_direction(buffer, requested);
    if (!request.language.empty())
        hb_buffer_set_language(buffer, hb_language_from_string(request.language.c_str(), -1));
    if (request.script_tag != 0)
        hb_buffer_set_script(buffer, hb_script_from_iso15924_tag(request.script_tag));
    hb_buffer_guess_segment_properties(buffer);

    std::vector<hb_feature_t> features;
    features.reserve(request.features.size());
    for (const auto& feature : request.features) {
        const auto begin = feature.source_begin > UINT32_MAX - item_begin
            ? UINT32_MAX : feature.source_begin + item_begin;
        const auto end = feature.source_end == UINT32_MAX ||
            feature.source_end > UINT32_MAX - item_begin
            ? UINT32_MAX : feature.source_end + item_begin;
        features.push_back({feature.tag, feature.value, begin, end});
    }
    hb_shape(impl_->font, buffer, features.data(), static_cast<unsigned>(features.size()));

    unsigned count = 0;
    const auto* info = hb_buffer_get_glyph_infos(buffer, &count);
    const auto* positions = hb_buffer_get_glyph_positions(buffer, &count);
    if ((count != 0 && (!info || !positions)) || !hb_buffer_allocation_successful(buffer)) {
        hb_buffer_destroy(buffer);
        throw std::runtime_error("HarfBuzz shaping failed");
    }

    std::vector<std::uint32_t> boundaries;
    boundaries.reserve(count + 1);
    const auto item_end = item_begin + static_cast<std::uint32_t>(request.utf8.size());
    boundaries.push_back(item_end);
    for (unsigned i = 0; i < count; ++i)
        boundaries.push_back(std::clamp(info[i].cluster, item_begin, item_end));
    std::sort(boundaries.begin(), boundaries.end());
    boundaries.erase(std::unique(boundaries.begin(), boundaries.end()), boundaries.end());

    GlyphRun run;
    run.direction = direction(hb_buffer_get_direction(buffer));
    run.source_size = static_cast<std::uint32_t>(request.utf8.size());
    run.glyphs.reserve(count);
    for (unsigned i = 0; i < count; ++i) {
        const auto absolute_begin = std::clamp(info[i].cluster, item_begin, item_end);
        const auto next = std::upper_bound(boundaries.begin(), boundaries.end(), absolute_begin);
        const auto absolute_end = next == boundaries.end() ? item_end : *next;
        const auto begin = absolute_begin - item_begin;
        const auto end = absolute_end - item_begin;
        Glyph glyph;
        glyph.id = info[i].codepoint;
        glyph.source_begin = begin;
        glyph.source_end = std::max(begin, end);
        glyph.x_advance = pixels(positions[i].x_advance);
        glyph.y_advance = -pixels(positions[i].y_advance);
        glyph.x_offset = pixels(positions[i].x_offset);
        glyph.y_offset = -pixels(positions[i].y_offset); // BookCore y grows downward.
        run.x_advance += glyph.x_advance;
        run.y_advance += glyph.y_advance;
        run.glyphs.push_back(glyph);
    }
    hb_buffer_destroy(buffer);
    return run;
}

std::string uncovered_clusters(std::span<const FontFace> cascade, std::string_view text,
    const std::string& language) {
    std::string uncovered;
    for (const auto range : grapheme_ranges(text, language)) {
        const auto cluster = text.substr(range.begin, range.end - range.begin);
        if (std::none_of(cascade.begin(), cascade.end(), [&](const auto& face) {
                const auto result = coverage(face, cluster);
                return result.base && result.variations;
            }))
            uncovered += cluster;
    }
    return uncovered;
}

std::uint32_t font_for_cluster(std::span<const FontFace> cascade, std::string_view cluster) {
    if (cascade.empty()) throw std::invalid_argument("Font cascade is empty");
    for (const auto& face : cascade)
        if (!face) throw std::invalid_argument("Font cascade contains an empty face");
    return choose_face(cascade,cluster);
}

FallbackShapeResult shape_with_fallback(std::span<const FontFace> cascade,
                                        const ShapeRequest& request) {
    if (cascade.empty()) throw std::invalid_argument("Font cascade is empty");
    if (request.utf8.size() > UINT32_MAX)
        throw std::length_error("Text run exceeds BookCore source range");
    for (const auto& face : cascade)
        if (!face) throw std::invalid_argument("Font cascade contains an empty face");

    FallbackShapeResult output;
    output.source_size = static_cast<std::uint32_t>(request.utf8.size());
    const auto clusters = grapheme_ranges(request.utf8, request.language);
    for (const auto cluster : clusters) {
        const auto index = choose_face(cascade, request.utf8.substr(
            cluster.begin, cluster.end - cluster.begin));
        if (!output.runs.empty() && output.runs.back().font_index == index &&
            output.runs.back().source_end == cluster.begin) {
            output.runs.back().source_end = cluster.end;
        } else {
            FallbackRun run;
            run.font_index = index;
            run.source_begin = cluster.begin;
            run.source_end = cluster.end;
            output.runs.push_back(std::move(run));
        }
    }
    for (auto& run : output.runs) {
        ShapeRequest segment = request;
        segment.utf8 = request.utf8.substr(run.source_begin,
                                           run.source_end - run.source_begin);
        if (!segment.context_utf8.empty()) {
            if (segment.context_begin > UINT32_MAX - run.source_begin)
                throw std::length_error("Fallback shaping context exceeds source range");
            segment.context_begin += run.source_begin;
        }
        segment.features = segment_features(request, run.source_begin, run.source_end);
        run.glyphs = cascade[run.font_index].shape(segment);
    }
    return output;
}

} // namespace bookcore::text
