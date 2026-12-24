#include "book/core/epub_fixed.h"
#include "html_dispatch.h"
#include "epub_fixed_input.h"
#include "epub_svg_styles.h"
#include "book/core/html_reading.h"
#include "html_reading_input.h"

#include <algorithm>
#include <cmath>
#include <tuple>

namespace bookcore::epub {
bool is_fixed(const SpineItem& item) {
    return item.rendition.layout == RenditionLayout::PrePaginated ||
           fixed_document_type(item.media_type) == FixedDocumentType::Svg;
}
namespace {
void check(FixedViewport v) {
    if (!(v.width > 0 && v.height > 0 && std::isfinite(v.width) && std::isfinite(v.height)))
        throw std::invalid_argument("Invalid fixed-layout viewport");
}

bool facing(const Rendition& r, FixedViewport display, SpreadPreference preference) {
    if (preference == SpreadPreference::Single || r.side == PageSpread::Center ||
        r.spread == RenditionSpread::None) return false;
    return r.spread == RenditionSpread::Both || display.width > display.height ||
           (r.spread == RenditionSpread::Auto && preference == SpreadPreference::Facing);
}


} // namespace

RenditionPlan::RenditionPlan(const Publication& book, FixedViewport display, SpreadPreference preference)
    : indices_(book.spine.size()) {
    check(display);
    const auto rtl = book.page_progression == PageProgression::RightToLeft;
    const auto leading = rtl ? PageSpread::Right : PageSpread::Left;
    const auto trailing = rtl ? PageSpread::Left : PageSpread::Right;
    std::optional<std::size_t> previous;
    std::optional<std::size_t> pending;
    // Pair consecutive leaves in reading order. Reserve a blank for
    // explicit physical sides, never assume that the first item is a cover.
    for (std::size_t i = 0; i < book.spine.size(); ++i) {
        const auto& item = book.spine[i];
        if (!item.linear) continue;
        if (!first_) first_ = i;
        // A standalone SVG without fixed-layout metadata still has its own
        // canvas. Only pair sheets when the author opted into pagination.
        const bool pair = item.rendition.layout == RenditionLayout::PrePaginated &&
                          facing(item.rendition, display, preference);
        auto side = is_fixed(item) ? PageSpread::Center : item.rendition.side;
        if (pair) {
            side = item.rendition.side;
            if (side == PageSpread::Auto) side = pending ? trailing : leading;
        }
        if (pair && pending && side == trailing) {
            views_[*pending].pages.push_back({i, side});
            indices_[i] = *pending;
            pending.reset();
            continue;
        }
        // When an explicit leading page forces an unpositioned opening
        // leaf to stand alone, put the blank before it. An isolated auto
        // page between different layout types occupies the whole display.
        if (pending) {
            auto& open = views_[*pending].pages.front();
            if (book.spine[open.spine_index].rendition.side == PageSpread::Auto)
                open.side = pair ? trailing : PageSpread::Center;
        }
        indices_[i] = views_.size();
        if (previous) views_[indices_[*previous]].next = i;
        views_.push_back({{{i, side}}, is_fixed(item), previous, std::nullopt});
        previous = i;
        pending.reset();
        if (pair && side == leading) pending = indices_[i];
    }
    if (pending) {
        auto& open = views_[*pending].pages.front();
        if (book.spine[open.spine_index].rendition.side == PageSpread::Auto &&
            (!*pending || !views_[*pending - 1].fixed ||
             views_[*pending - 1].pages.front().side == PageSpread::Center))
            open.side = PageSpread::Center;
    }

    std::optional<std::size_t> next;
    for (auto i = book.spine.size(); i-- > 0;) {
        if (book.spine[i].linear) {
            next = views_[indices_[i]].pages.front().spine_index;
            continue;
        }
        indices_[i] = views_.size();
        views_.push_back({{{i, PageSpread::Center}}, is_fixed(book.spine[i]), std::nullopt, next});
    }
    previous.reset();
    for (std::size_t i = 0; i < book.spine.size(); ++i) {
        auto& view = views_[indices_[i]];
        if (book.spine[i].linear) previous = view.pages.front().spine_index;
        else view.previous = previous;
    }
}

const SpineView& RenditionPlan::view(std::size_t index) const {
    return views_.at(indices_.at(index));
}

namespace {
// Overshoot is clipped by the page's slot and never creates another page.
html::Scene canvas(const std::string& markup, const std::string& href, FixedViewport size,
                   html::Platform& platform, const std::string& language, FixedFonts& fonts) {
    html::detail::DispatchOptions options;
    options.page.continuous = options.page.fixed_canvas = true;
    options.language = language;
    options.fonts = fonts.fonts;
    options.supply = fonts.supply;
    auto result = html::detail::dispatch_layout(markup, href, size.width, size.height, platform, std::move(options));
    fonts.needs_fonts = result.needs_fonts;
    fonts.font_error = std::move(result.font_error);
    fonts.pending = std::move(result.pending_fonts);
    fonts.missing = std::move(result.missing_fonts);
    return std::move(result.scene);
}

constexpr auto unsized = "Approximated layout: the page does not give its size in numbers";

// The book is wrong, but one page must not keep the reader from it. Take the
// size of its only picture, else the shape of the display.
FixedViewport page_size(FixedViewport given, const detail::FixedHint& hint, const std::string& href,
                        html::Platform& platform, FixedViewport display) {
    if (!(display.width > 0 && display.height > 0)) display = {768, 1024};
    if (given.width > 0) return {given.width, given.width * display.height / display.width};
    if (given.height > 0) return {given.height * display.width / display.height, given.height};
    if (!hint.image.empty())
        if (const auto path = platform.resolve(hint.image, href); !path.empty())
            if (const auto box = platform.image_size(path); box.width > 0 && box.height > 0)
                return {box.width, box.height};
    return display;
}

html::Scene fixed_page_scene(const std::string& source, const std::string& href,
                             std::string_view media, html::Platform& platform,
                             const std::string& language, const PublicationLimits& limits,
                             const svg::FontLoader& svg_fonts, FixedFonts& fonts) {
    platform.check_cancelled();
    const auto type = fixed_document_type(media);
    if (!type) throw PublicationError("Unsupported EPUB fixed-layout media type");
    const bool svg = *type == FixedDocumentType::Svg;
    if (source.size() > (svg ? 4u : 16u) * 1024 * 1024)
        throw PublicationError("Fixed-layout resource exceeds size limit");
    std::string normalized;
    detail::SvgAlternative alternative;
    const bool reading = platform.wants_reading_order();
    detail::FixedHint hint;
    auto size = detail::fixed_input(source, *type, limits, &normalized,
                                    reading && svg ? &alternative : nullptr, &hint);
    const auto& markup = normalized.empty() ? source : normalized;
    const bool guessed = !(size.width > 0 && size.height > 0);
    if (guessed) size = page_size(size, hint, href, platform, fonts.display);
    check(size);
    // The CSS renderer converts dimensions to integer raster and layout
    // coordinates internally. Bound the author viewport before conversion.
    if (std::max(size.width, size.height) > 1048576)
        throw PublicationError("Fixed-layout dimensions exceed layout budget");
    if (!svg) {
        auto scene = canvas(markup, href, size, platform, language, fonts);
        if (guessed) scene.warnings.push_back(unsized);
        return scene;
    }

    // Preserve the original viewBox (including its origin) in the resource.
    // The SVG backend owns its transform within the authored viewport.
    html::Scene scene;
    if (guessed) scene.warnings.push_back(unsized);
    scene.width = size.width;
    scene.height = size.height;
    scene.fragmentation_breaks = {{0, html::FragmentationRule::Allow},
                                  {size.height, html::FragmentationRule::Allow}};
    scene.svgs.push_back({"epub:svg", detail::svg_styles(markup, href, platform, limits, scene.warnings), href});
    auto& image = scene.commands.emplace_back();
    image.kind = html::CommandKind::Svg;
    image.text = scene.svgs.front().key;
    image.box = {0, 0, size.width, size.height};
    if (reading) {
        auto tree = std::make_shared<html::ReadingOrder>();
        const auto lang = html::detail::reading_language(
            alternative.language.empty() ? language : alternative.language);
        tree->nodes.push_back({html::ReadingRole::Document, 0, 0, {}, lang, {}, {}});
        if (!alternative.hidden) {
            tree->nodes.push_back({html::ReadingRole::Image, 1, 0, alternative.id, lang,
                                   std::move(alternative.label), image.text});
            if (!alternative.id.empty()) scene.anchors.push_back({alternative.id, image.box, false, {}});
            // The single original SVG remains the only paint and speech
            // object. Its addressable descendants share the same viewport.
            std::vector<std::string_view> ids;
            ids.reserve(alternative.parts.size());
            for (const auto& part : alternative.parts) ids.push_back(part.id);
            platform.check_cancelled();
            const auto boxes = bookcore::svg::element_bounds(scene.svgs.front().source,
                {size.width, size.height}, ids, svg_fonts);
            std::vector<std::uint32_t> parents{static_cast<std::uint32_t>(tree->nodes.size())};
            for (std::size_t i = 0; i < boxes.size(); ++i) {
                if (!(i % 256)) platform.check_cancelled();
                auto& part = alternative.parts[i];
                const auto& b = boxes[i];
                const auto parent = parents.at(part.parent);
                if (!(b.width > 0 && b.height > 0)) {
                    parents.push_back(parent);
                    continue;
                }
                scene.anchors.push_back({part.id, {b.x, b.y, b.width, b.height}, false, {}});
                tree->nodes.push_back({html::ReadingRole::Group, parent, 0, std::move(part.id),
                                       lang, std::move(part.label), {}});
                parents.push_back(static_cast<std::uint32_t>(tree->nodes.size()));
            }
        }
        html::validate_reading_order(*tree, scene);
        scene.reading_order = std::move(tree);
    }
    return scene;
}
} // namespace

html::Scene layout_fixed_page(const std::string& source, const std::string& href,
                              std::string_view media, html::Platform& platform,
                              const std::string& language, const PublicationLimits& limits,
                              const svg::FontLoader& svg_fonts) {
    FixedFonts none;
    return fixed_page_scene(source, href, media, platform, language, limits, svg_fonts, none);
}

html::Scene layout_fixed_page(const std::string& source, const std::string& href,
                              std::string_view media, html::Platform& platform,
                              const std::string& language, const PublicationLimits& limits,
                              const svg::FontLoader& svg_fonts, FixedFonts& fonts) {
    return fixed_page_scene(source, href, media, platform, language, limits, svg_fonts, fonts);
}

std::vector<FixedPlacement> compose_fixed_view(const SpineView& view, FixedViewport display,
                                              std::span<const FixedViewport> sources) {
    check(display);
    if (!view.fixed || view.pages.empty() || view.pages.size() > 2 || sources.size() != view.pages.size())
        throw std::invalid_argument("Expected one fixed-layout view");
    for (auto v : sources) check(v);
    const bool pair = sources.size() == 2;
    const auto first = view.pages.front().side;
    const bool center = first == PageSpread::Center;
    if (first == PageSpread::Auto || (pair && (center ||
        view.pages[1].side != (first == PageSpread::Left ? PageSpread::Right : PageSpread::Left) ||
        view.pages[0].spine_index == view.pages[1].spine_index)))
        throw std::invalid_argument("Invalid fixed-layout page slots");

    const auto left = sources[pair && first == PageSpread::Right ? 1 : 0];
    const auto right = sources[pair && first == PageSpread::Left ? 1 : 0];
    const double width = double(left.width) + (center ? 0 : right.width);
    const double height = std::max(left.height, right.height);
    const auto scale = static_cast<float>(std::min(display.width / width, display.height / height));
    if (!(scale > 0 && std::isfinite(scale))) throw std::invalid_argument("Invalid page scale");
    const double x = (display.width - width * scale) / 2;
    const auto seam = static_cast<float>(x + double(left.width) * scale);
    std::vector<FixedPlacement> result;
    for (std::size_t i = 0; i < sources.size(); ++i) {
        const auto& slot = view.pages[i];
        const auto w = sources[i].width * scale, h = sources[i].height * scale;
        const auto origin = slot.side == PageSpread::Right ? seam : seam - w;
        const auto top = (display.height - h) / 2;
        if (!(origin + w > origin && top + h > top))
            throw std::invalid_argument("Fixed-layout page below coordinate precision");
        result.push_back({slot, sources[i], {origin, top, w, h}, scale});
    }
    return result;
}

std::optional<html::Box> FixedPlacement::project(html::Box box) const {
    if (!(box.width > 0 && box.height > 0 && std::isfinite(box.x) && std::isfinite(box.y) &&
          std::isfinite(box.width) && std::isfinite(box.height))) return {};
    const auto x = std::max(box.x, 0.f), y = std::max(box.y, 0.f);
    const auto end = std::min(box.x + box.width, source.width);
    const auto bottom = std::min(box.y + box.height, source.height);
    if (!(x < end && y < bottom)) return {};
    return html::Box{destination.x + x * scale, destination.y + y * scale,
                     (end - x) * scale, (bottom - y) * scale};
}

std::optional<FixedPoint> FixedPlacement::unproject(float x, float y) const {
    const auto& d = destination;
    if (!(x >= d.x && x < d.x + d.width && y >= d.y && y < d.y + d.height)) return {};
    return FixedPoint{std::min((x - d.x) / scale, std::nextafter(source.width, 0.f)),
                      std::min((y - d.y) / scale, std::nextafter(source.height, 0.f))};
}

std::vector<html::Box> FixedPlacement::selection(const html::SceneTextIndex& text, html::TextRange range) const {
    std::vector<html::Box> boxes;
    for (const auto& cluster : text.selection_geometry(range.start, range.end, 0, source.height))
        if (auto b = project(cluster.bounds)) boxes.push_back(*b);
    return boxes;
}

FixedViewIndex::FixedViewIndex(std::span<const FixedPlacement> placements,
                               std::span<const html::Scene* const> scenes) {
    if (placements.empty() || placements.size() != scenes.size() || scenes.size() > 2)
        throw std::invalid_argument("Expected a scene for every page");
    for (std::size_t i = 0; i < placements.size(); ++i) {
        const auto& p = placements[i];
        if (!scenes[i] || scenes[i]->width != p.source.width || scenes[i]->height != p.source.height ||
            (i && p.page.spine_index <= placements[i-1].page.spine_index))
            throw std::invalid_argument("Mismatched fixed-layout scene or page order");
        auto text = std::make_unique<html::SceneTextIndex>(*scenes[i]);
        auto visible = text->painted_ranges({0, 0, p.source.width, p.source.height});
        entries_.push_back({p, std::move(text), std::make_unique<html::SceneInteractionIndex>(*scenes[i]), std::move(visible)});
    }
}

std::optional<FixedHit> FixedViewIndex::hit_test(FixedPoint display) const {
    for (const auto& e : entries_) {
        const auto at = e.placement.unproject(display.x, display.y);
        if (!at) continue;
        return FixedHit{e.placement.page.spine_index, *at, e.text->hit_test(at->x, at->y, 0),
                        e.targets->hit_test_link(at->x, at->y), e.targets->hit_test_media(at->x, at->y)};
    }
    return {};
}

std::vector<FixedSelection> FixedViewIndex::select(FixedPoint from, FixedPoint to) const {
    auto first = hit_test(from), last = hit_test(to);
    if (!first || !last || !first->text || !last->text) return {};
    const auto key = [](const FixedHit& hit) {
        const auto anchor = hit.text->cluster_begin;
        return std::tuple(hit.spine_index, anchor.node, anchor.offset);
    };
    if (key(*last) < key(*first)) std::swap(first, last);
    std::vector<FixedSelection> result;
    for (const auto& e : entries_) {
        const auto spine = e.placement.page.spine_index;
        if (e.visible.empty() || spine < first->spine_index || spine > last->spine_index) continue;
        html::TextRange range{e.visible.front().start, e.visible.back().end};
        if (spine == first->spine_index) range.start = first->text->cluster_begin;
        if (spine == last->spine_index) range.end = last->text->cluster_end;
        auto boxes = e.placement.selection(*e.text, range);
        if (boxes.empty()) continue;
        const auto less = [](const auto& a, const auto& b) {
            return std::tie(a.node, a.offset) < std::tie(b.node, b.offset);
        };
        auto& part = result.emplace_back(FixedSelection{spine, range, {}, {}, std::move(boxes)});
        for (const auto& visible : e.visible) {
            const auto start = std::max(range.start, visible.start, less);
            const auto end = std::min(range.end, visible.end, less);
            if (!less(start, end)) continue;
            part.visible_ranges.push_back({start, end});
            part.text += e.text->selected_text(start, end);
        }
    }
    return result;
}
} // namespace bookcore::epub
