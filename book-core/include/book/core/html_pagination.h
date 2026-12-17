#pragma once

#include "book/core/html_document.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace bookcore::html {

struct RepeatedTableHeader {
	std::uint32_t table_id = 0;
	float source_top = 0;
	float source_bottom = 0;
	float destination_top = 0;
	bool operator==(const RepeatedTableHeader&) const = default;
};

struct RepeatedTableFooter {
	std::uint32_t table_id = 0;
	float source_top = 0;
	float source_bottom = 0;
	float destination_top = 0;
	bool operator==(const RepeatedTableFooter&) const = default;
};

/**
 * An EPUB footnote promoted into the bottom of the page which contains its
 * noteref. The source rectangle still belongs to an immutable continuous scene;
 * a platform compositor only clips and translates it.
 */
struct PageFootnote {
	Box source;
	float destination_top = 0;
	// Zero is the body scene. Positive values index the external source scenes
	// supplied to paginate_continuous_scene/compose_page.
	std::uint32_t source_scene = 0;
	bool operator==(const PageFootnote&) const = default;
};

/** One independently laid-out XHTML scene referenced by a cross-resource note. */
struct PageSourceScene {
	// External scene ids are dense and one-based; zero is reserved for the body.
	std::uint32_t id = 0;
	float width = 0;
	float height = 0;
	std::vector<FragmentationBoundary> fragmentation_breaks;
	bool operator==(const PageSourceScene&) const = default;
};

/** A host-resolved noteref/target pair whose target belongs to another scene. */
struct ResolvedPageFootnote {
	Box reference;
	std::uint32_t source_scene = 0;
	// Stable only within one page-map request; paired with source_scene for
	// deduplication of repeated references to the same target.
	std::uint32_t source_id = 0;
	Box source;
	bool operator==(const ResolvedPageFootnote&) const = default;
};

struct PageSlice {
	float source_top = 0;
	float source_bottom = 0;
	// True when either the body or an oversized footnote needed a geometric
	// fallback because no legal line/block boundary fitted its fragmentainer.
	bool forced = false;
	// True when an author break-before/after rule required this page end.
	bool required = false;
	// Source header bands to replay before this page's continued table rows.
	// Continuous scrolling ignores this list; a paged presenter consumes it.
	std::vector<RepeatedTableHeader> repeated_table_headers;
	// Source footer bands to replay below a continued table fragment. The
	// destination is page-local and already accounts for the bottom inset.
	std::vector<RepeatedTableFooter> repeated_table_footers;
	// Local or cross-resource footnotes referenced by this source slice. A long note is
	// represented by contiguous source rectangles on successive pages. Their
	// content is never reshaped or copied into a platform-specific text model.
	std::vector<PageFootnote> footnotes;
	// Side requested for the following page by the author boundary which ended
	// this slice. Any means an ordinary page/always break.
	FragmentationPageSide next_page_side = FragmentationPageSide::Any;
	// A parity spacer contains no source content and leaves source_top equal to
	// source_bottom. It is still a real physical sheet for left/right counting.
	bool blank = false;
	// Indices in Scene::anchors, from the bottom upwards. These whole local
	// notes form a contiguous, full-width tail already painted on earlier
	// pages. Only Body paint is shortened. The page map and scrolling scene
	// retain their original source ranges.
	std::vector<std::size_t> promoted_footnote_tail{};
	// When a chapter ends in a certified group of detached, referenced notes,
	// the final body slice owns the remaining logical source. Its ordinary
	// paint stops at this anchor and note fragments continue on later sheets.
	std::optional<std::size_t> terminal_footnotes{};
	bool operator==(const PageSlice&) const = default;
};

enum class PageFragmentKind : std::uint8_t {
	Body,
	RepeatedTableHeader,
	RepeatedTableFooter,
	TableFragmentEdge,
	Footnote,
};

/**
 * One immutable source-to-page mapping. A presenter clips to [source] in the
 * continuous display list, translates its top-left to [destination], then
 * clips the result to PageComposition::content_clip. No glyph is reshaped and
 * no paint command is duplicated in BookCore.
 */
struct PagePaintFragment {
	PageFragmentKind kind = PageFragmentKind::Body;
	std::uint32_t table_id = 0;
	// Logical continuous-scene boundary whose already-resolved border paint is
	// replayed. Zero for ordinary body/header/footer fragments.
	float source_edge_y = 0;
	Box source;
	Box destination;
	// Zero for body/table fragments and local notes; positive for a source box
	// in PageSourceScene with the matching id.
	std::uint32_t source_scene = 0;
	bool operator==(const PagePaintFragment&) const = default;
};

struct PageComposition {
	float width = 0;
	float height = 0;
	Box content_clip;
	// Paint order: body first, followed by exact table-edge repairs and repeated
	// bands. Repairs reuse resolved display-list commands rather than inventing
	// a generic border.
	std::vector<PagePaintFragment> fragments;
	bool operator==(const PageComposition&) const = default;
};

struct PaginationConfig {
	float viewport_height = 0;
	float inset_top = 0;
	float inset_bottom = 0;
	float minimum_fill_ratio = .5f;
	std::size_t maximum_pages = 100000;
	enum class Progression : std::uint8_t { LeftToRight, RightToLeft };
	enum class PhysicalSide : std::uint8_t { Left, Right };
	Progression progression = Progression::LeftToRight;
	PhysicalSide first_page_side = PhysicalSide::Right;
	// A package-level page-spread request overrides the opening CSS break.
	// The first physical slot stays unchanged and may be left blank.
	FragmentationPageSide opening_side = FragmentationPageSide::Any;
};

/**
 * Incrementally paginate one completed, immutable scene. The caller keeps
 * the scene alive. Other inputs are owned by the cursor. Each next() commits
 * at most one physical sheet, including parity blanks and footnote-only pages.
 * Stop calling next() to suspend. No emitted page is retained or revised.
 *
 * A checkpoint is a versioned local cache entry. It contains no host pointers,
 * scene data or prior pages. Restore on the same layout (including after scene
 * cache reload) and the same pagination inputs. Invalid checkpoints throw
 * std::invalid_argument without advancing the cursor. The checksum detects
 * accidental corruption and is not an authentication mechanism.
 */
class PaginationCursor final {
public:
	PaginationCursor(const Scene& scene, const PaginationConfig& config,
		const std::vector<PageSourceScene>& source_scenes = {},
		const std::vector<ResolvedPageFootnote>& resolved_footnotes = {});
	PaginationCursor(Scene&&, const PaginationConfig&,
		const std::vector<PageSourceScene>& = {},
		const std::vector<ResolvedPageFootnote>& = {}) = delete;
	~PaginationCursor();
	PaginationCursor(PaginationCursor&&) noexcept;
	PaginationCursor& operator=(PaginationCursor&&) noexcept;
	PaginationCursor(const PaginationCursor&) = delete;
	PaginationCursor& operator=(const PaginationCursor&) = delete;

	[[nodiscard]] std::optional<PageSlice> next();
	[[nodiscard]] bool done() const noexcept;
	[[nodiscard]] std::size_t pages_emitted() const noexcept;
	[[nodiscard]] std::vector<std::uint8_t> checkpoint() const;
	void restore(std::span<const std::uint8_t> checkpoint);

private:
	struct Impl;
	std::unique_ptr<Impl> impl_;
};

enum class PageStepDirection : std::int8_t {
	Backward = -1,
	Forward = 1,
};

/**
 * Immutable, prevalidated index for repeated live-origin page actions.
 *
 * Construction copies only the completed scene's height and legal
 * fragmentation boundaries. A later step is O(log n + visible boundaries),
 * does not retain draw commands, and does not rescan the whole chapter. Host
 * adapters replace the index whenever typography or viewport width reflows the
 * scene.
 */
class ContinuousPageStepIndex {
public:
	explicit ContinuousPageStepIndex(const Scene& scene);

	[[nodiscard]] float step(float current_top, PageStepDirection direction,
		const PaginationConfig& config) const;
	[[nodiscard]] float scene_height() const noexcept { return scene_.height; }
	[[nodiscard]] std::size_t boundary_count() const noexcept {
		return scene_.fragmentation_breaks.size();
	}

private:
	Scene scene_;
};

// Builds a deterministic page map over one completed continuous-layout scene.
// It never reshapes text or moves commands. Break-before/after/inside plus
// widows/orphans and completed float bands feed boundary priorities; moving or
// cloning floats across pages, split-cell decoration and paint transitions
// remain later work. Side-specific author breaks insert semantic blank sheets
// according to progression/first-page-side. Local and host-resolved cross-resource
// footnotes may continue across pages, including footnote-only tail pages after
// the body scene is exhausted. Table header/footer continuation is emitted as
// source geometry rather than duplicated commands, allowing each platform
// presenter to replay the same display list.
[[nodiscard]] std::vector<PageSlice> paginate_continuous_scene(
	const Scene& scene, const PaginationConfig& config,
	const std::vector<PageSourceScene>& source_scenes = {},
	const std::vector<ResolvedPageFootnote>& resolved_footnotes = {});

// Resolves one PageSlice into platform-neutral paint fragments. Table bands
// retain their exact horizontal table clip, including intrinsically wide
// tables; the host applies its existing horizontal-scroll transform while
// replaying the referenced continuous display list.
[[nodiscard]] PageComposition compose_page(
	const Scene& scene, const PageSlice& page, const PaginationConfig& config,
	const std::vector<PageSourceScene>& source_scenes = {});

// Returns the next continuous-scroll viewport origin from an arbitrary current
// origin. This is the hybrid reader gesture: free vertical scrolling remains
// available, while a page action advances/retreats by one legally adjusted
// visible window without assigning a persistent page-number identity.
[[nodiscard]] float step_continuous_scene(
	const Scene& scene, float current_top, PageStepDirection direction,
	const PaginationConfig& config);

} // namespace bookcore::html
