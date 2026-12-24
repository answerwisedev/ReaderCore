#include "text_platform.h"
#include "resources.h"

#include "book/core/font_names.h"
#include "book/core/font_woff.h"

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

} // namespace

struct TextPlatform::Impl {
    explicit Impl(Resources& resources) : resources(resources) {
        FT_Library library = nullptr;
        if (FT_Init_FreeType(&library)) throw std::runtime_error("Cannot initialize FreeType");
        painter.reset(library);
    }

    Resources& resources;
    text::TextEngine engine;
    std::unique_ptr<FT_LibraryRec_, decltype(&FT_Done_FreeType)> painter{nullptr, FT_Done_FreeType};
    std::size_t bytes_loaded = 0;
    std::map<std::string, Face> faces;
    std::vector<const Face*> supplied;
    std::vector<html::FontFace> rules;
    std::set<std::string> failed;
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

void TextPlatform::font_face(const html::FontFace& face) {
    if (impl_->rules.size() >= 256) throw std::length_error("Too many @font-face rules");
    impl_->rules.push_back(face);
}

html::Font TextPlatform::font(const std::vector<std::string>& families, float size,
    int weight, bool italic, int, float spacing, const std::vector<html::FontFeature>& features) {
    html::FontCascade style;
    const auto add = [&](const Face& face, const html::FontFace* rule = nullptr) {
        if (style.faces.size() >= 64) throw std::length_error("Too many faces in font cascade");
        style.faces.push_back(rule ? face.shaper.with_unicode_ranges(rule->unicode_ranges) : face.shaper);
        style.descriptors.push_back(face.descriptor);
    };

    // Family order takes priority. Prefer a real matching style, then the
    // closest weight. Ties in the fallback list preserve command-line order.
    auto fallback = impl_->fallback_faces(weight, italic);
    for (const auto& family : families) {
        const auto name = folded(family);
        for (const auto* rule : impl_->matching_rules(name, weight, italic)) {
            if (const auto* face = impl_->author_face(*rule)) add(*face, rule);
        }
        for (auto& face : fallback) {
            if (face && face->family == name) {
                add(*face);
                face = nullptr;
            }
        }
    }
    for (const auto* face : fallback) if (face) add(*face);

    return register_style(std::move(style), size, spacing, features);
}

std::string TextPlatform::resolve(const std::string& reference, const std::string& base) {
    return impl_->resources.resolve(reference, base);
}

std::string TextPlatform::read_css(const std::string& key) { return impl_->resources.read(key); }

html::Box TextPlatform::image_size(const std::string& key) { return impl_->resources.image_size(key); }

} // namespace reader_render
