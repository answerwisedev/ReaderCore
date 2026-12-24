#pragma once

#include "book/core/epub_publication.h"
#include "book/core/html_pages.h"
#include "book/core/html_interaction.h"
#include "book/core/svg.h"

#include <memory>

namespace bookcore::epub {
[[nodiscard]] bool is_fixed(const SpineItem& item);

// Publisher uses the available display orientation for auto and landscape.
// Single suppresses synthetic spreads. Facing also pairs auto pages on a
// portrait display. Explicit none and center always remain single pages.
enum class SpreadPreference { Publisher, Single, Facing };

struct SpineSlot {
    std::size_t spine_index = 0;
    PageSpread side = PageSpread::Center;
    friend bool operator==(const SpineSlot&, const SpineSlot&) = default;
};

struct SpineView {
    // Reading order, even when the first page is physically on the right.
    // A single sided slot implies that the opposite slot is blank.
    std::vector<SpineSlot> pages;
    bool fixed = false;
    std::optional<std::size_t> previous, next;
};

// Standalone SVGs without pagination metadata get one centered canvas.
// Only the package is needed. Reflowable XHTML items are individual entries for
// the host paginator. Auxiliary items are directly accessible but skipped
// when turning pages. Every public spine index is zero-based.
class RenditionPlan {
public:
    RenditionPlan(const Publication& publication, FixedViewport display,
                  SpreadPreference preference = SpreadPreference::Publisher);
    [[nodiscard]] const SpineView& view(std::size_t spine_index) const;
    [[nodiscard]] std::optional<std::size_t> first() const noexcept { return first_; }

private:
    std::vector<SpineView> views_;
    std::vector<std::size_t> indices_;
    std::optional<std::size_t> first_;
};

// Lay out one resolved fixed-layout resource in author coordinates. Use
// the same cached Scene for all target displays. A fixed Scene is one
// physical page, clipped to [0,width) x [0,height). Never paginate it.
// For SVG reading targets containing text, supply the same font loader
// used to paint the page. The callback is borrowed only during layout.
[[nodiscard]] html::Scene layout_fixed_page(
    const std::string& source, const std::string& href, std::string_view media_type,
    html::Platform& platform, const std::string& language = {},
    const PublicationLimits& limits = {}, const svg::FontLoader& svg_fonts = {});

// Faces for a fixed page, chosen like a chapter's (see reader::Options), and
// what became of the request. Horizontal text needs none.
struct FixedFonts {
    std::function<html::FontCascade(std::uint32_t, const html::Scene&)> fonts;
    std::function<html::FontSupply(std::uint32_t, const html::Scene&)> supply;
    bool needs_fonts = false;
    std::string font_error;
    std::vector<UnicodeRange> pending, missing;
    // Where the page will be shown. Used for a page that does not give its
    // size in numbers, such as width=device-width.
    FixedViewport display{};
};
[[nodiscard]] html::Scene layout_fixed_page(
    const std::string& source, const std::string& href, std::string_view media_type,
    html::Platform& platform, const std::string& language,
    const PublicationLimits& limits, const svg::FontLoader& svg_fonts, FixedFonts& fonts);

struct FixedPoint {
    float x, y;
};

struct FixedPlacement {
    SpineSlot page;
    FixedViewport source;
    html::Box destination;
    float scale;

    // Clip boxes to the authored page. Reject taps in letterboxing, blank
    // slots and the adjacent page. Points on a shared edge belong to the
    // page physically to its right.
    [[nodiscard]] std::optional<html::Box> project(html::Box author) const;
    [[nodiscard]] std::optional<FixedPoint> unproject(float x, float y) const;
    [[nodiscard]] std::vector<html::Box> selection(
        const html::SceneTextIndex& text, html::TextRange range) const;
};

// Supply one authored viewport per slot in view.pages order. Pages share
// a scale and meet at a common edge, even with different source sizes.
[[nodiscard]] std::vector<FixedPlacement> compose_fixed_view(
    const SpineView& view, FixedViewport display, std::span<const FixedViewport> sources);

struct FixedHit {
    std::size_t spine_index;
    FixedPoint author;
    std::optional<html::TextHit> text;
    std::optional<html::LinkRegion> link;
    std::optional<html::MediaRegion> media;
};

struct FixedSelection {
    std::size_t spine_index;
    html::TextRange range; // endpoint envelope, including any hidden gap
    std::vector<html::TextRange> visible_ranges;
    std::string text; // original text from visible_ranges only
    std::vector<html::Box> highlights; // clipped display coordinates
};

// A simultaneous view over one or two immutable scenes. Pass scenes in
// placement order and keep them alive for the lifetime of this index.
class FixedViewIndex {
public:
    FixedViewIndex(std::span<const FixedPlacement> placements, std::span<const html::Scene* const> scenes);
    // The point and the hit geometry in a FixedHit are author coordinates.
    [[nodiscard]] std::optional<FixedHit> hit_test(FixedPoint display) const;
    // Include the clusters at both endpoints. Return per-document ranges in
    // spine order, independent of binding direction and drag direction.
    [[nodiscard]] std::vector<FixedSelection> select(FixedPoint from, FixedPoint to) const;
private:
    struct Entry {
        FixedPlacement placement;
        std::unique_ptr<html::SceneTextIndex> text;
        std::unique_ptr<html::SceneInteractionIndex> targets;
        std::vector<html::TextRange> visible;
    };
    std::vector<Entry> entries_;
};

} // namespace bookcore::epub
