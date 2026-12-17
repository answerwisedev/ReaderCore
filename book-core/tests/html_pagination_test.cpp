#if defined(NDEBUG)
#error "BookCore pagination tests require active assertions in optimized builds"
#endif

#include "book/core/html_pagination.h"
#include "book/core/html_scene_cache.h"
#include "../src/html_checkpoint.h" // checksummed negative fixtures

#include <algorithm>
#include <cassert>
#include <cmath>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

template<class Exception, class Function>
bool rejects(Function&& function) {
	try { function(); }
	catch (const Exception&) { return true; }
	return false;
}

bookcore::html::Scene scene(float height, std::vector<float> breaks) {
	bookcore::html::Scene result;
	result.width = 360;
	result.height = height;
	for (const auto value : breaks)
		result.fragmentation_breaks.push_back({value, bookcore::html::FragmentationRule::Allow});
	return result;
}

bookcore::html::Scene scene(float height,
	std::vector<bookcore::html::FragmentationBoundary> breaks) {
	bookcore::html::Scene result;
	result.width = 360;
	result.height = height;
	result.fragmentation_breaks = std::move(breaks);
	return result;
}

void assert_contiguous(const std::vector<bookcore::html::PageSlice>& pages, float height) {
	assert(!pages.empty());
	assert(std::abs(pages.front().source_top) < .01f);
	for (std::size_t index = 0; index < pages.size(); ++index) {
		if (pages[index].blank) {
			assert(pages[index].source_bottom == pages[index].source_top);
			assert(pages[index].repeated_table_headers.empty());
			assert(pages[index].repeated_table_footers.empty());
			assert(pages[index].footnotes.empty());
			assert(pages[index].promoted_footnote_tail.empty());
		} else assert(pages[index].source_bottom > pages[index].source_top);
		if (index) assert(std::abs(pages[index - 1].source_bottom - pages[index].source_top) < .01f);
	}
	assert(std::abs(pages.back().source_bottom - height) < .01f);
}

// Stop at each possible boundary, including both ends. Reconstruct a new
// cursor over a reloaded cache, without retaining the old page or index.
void assert_resumable(const bookcore::html::Scene& value,
		const bookcore::html::PaginationConfig& config,
		const std::vector<bookcore::html::PageSourceScene>& sources = {},
		const std::vector<bookcore::html::ResolvedPageFootnote>& resolved = {}) {
	using namespace bookcore::html;
	const auto pages = paginate_continuous_scene(value, config, sources, resolved);
	auto cached = deserialize_scene(serialize_scene(value));
	// Cache consumers rebind the process-local font handles.
	for (auto& font : cached.fonts) font.id += 100;
	for (auto& c : cached.commands)
		if (c.kind == CommandKind::Text || c.kind == CommandKind::TextShadow) c.font += 100;
	PaginationCursor cursor(value, config, sources, resolved);
	for (std::size_t i = 0; i <= pages.size(); ++i) {
		assert(cursor.pages_emitted() == i && cursor.done() == (i == pages.size()));
		const auto saved = cursor.checkpoint();
		PaginationCursor resumed(cached, config, sources, resolved);
		resumed.restore(saved);
		assert(resumed.pages_emitted() == i && resumed.checkpoint() == saved);
		// Flip only the pending blank flag after magic, identity, count and
		// source position. A valid checksum must not conceal a parity change.
		detail::CheckpointWriter altered;
		altered.data.assign(saved.begin(), saved.end() - 8);
		altered.data.at(4 + 8 + 8 + 4) ^= 1;
		altered.wide(detail::checksum(altered.data));
		assert(rejects<std::invalid_argument>([&] { resumed.restore(altered.data); }));
		assert(resumed.checkpoint() == saved);
		if (i == pages.size()) {
			assert(resumed.done() && !resumed.next() && !cursor.next());
			assert(resumed.checkpoint() == saved && cursor.checkpoint() == saved);
			break;
		}
		const auto direct = cursor.next();
		const auto next = resumed.next();
		assert(direct && next && *direct == pages[i] && *next == *direct);
		assert(compose_page(cached, *next, config, sources) ==
			compose_page(value, *direct, config, sources));
		assert(resumed.checkpoint() == cursor.checkpoint());
	}
}

} // namespace

int main() {
	using namespace bookcore::html;

	{
		// A map for this document would exceed the budget. Page one alone
		// must still succeed, and a failed step must be transactional.
		const auto huge = scene(2000000, std::vector<float>{0, 2000000});
		const PaginationConfig one{.viewport_height = 100, .maximum_pages = 1};
		PaginationCursor cursor(huge, one);
		const auto start = cursor.checkpoint();
		const auto first = cursor.next();
		assert(first && first->source_bottom == 100 && first->forced && !cursor.done());
		const auto saved = cursor.checkpoint();
		assert(saved.size() == start.size() && saved.size() < 64);
		assert(rejects<std::length_error>([&] { (void)cursor.next(); }));
		assert(cursor.checkpoint() == saved && cursor.pages_emitted() == 1);
		cursor.restore(start);
		assert(cursor.next() == first);
		assert(rejects<std::length_error>([&] { (void)paginate_continuous_scene(huge, one); }));
	}

	{
		// Continuation survives a leading spacer and an interior one.
		auto value = scene(160, {
			{0, FragmentationRule::Force, FragmentationPageSide::Recto},
			{80, FragmentationRule::Force, FragmentationPageSide::Recto},
			{160, FragmentationRule::Allow},
		});
		value.text_nodes.push_back({1, "Anchor", 12, 18});
		const PaginationConfig config{.viewport_height = 100,
			.progression = PaginationConfig::Progression::RightToLeft};
		assert_resumable(value, config);
		PaginationCursor cursor(value, config);
		assert(cursor.next()->blank);
		assert(!cursor.next()->blank);
		const auto saved = cursor.checkpoint();
		assert(cursor.next()->blank);
		const auto before = cursor.checkpoint();
		auto broken = saved;
		broken.back() ^= 1;
		assert(rejects<std::invalid_argument>([&] { cursor.restore(broken); }));
		assert(rejects<std::invalid_argument>([&] { cursor.restore({}); }));
		broken = saved;
		broken.push_back(0);
		assert(rejects<std::invalid_argument>([&] { cursor.restore(broken); }));
		broken.resize(300000);
		assert(rejects<std::invalid_argument>([&] { cursor.restore(broken); }));
		assert(cursor.checkpoint() == before);
		auto changed = value;
		changed.text_nodes[0].text = "Others";
		assert(rejects<std::invalid_argument>([&] { PaginationCursor(changed, config).restore(saved); }));
		changed = value;
		changed.fragmentation_breaks[1].y = 79;
		assert(rejects<std::invalid_argument>([&] { PaginationCursor(changed, config).restore(saved); }));
		auto resized = config;
		++resized.viewport_height;
		assert(rejects<std::invalid_argument>([&] { PaginationCursor(value, resized).restore(saved); }));
	}

	{
		// A request at the end of the source never creates a trailing blank.
		// The same boundary inside the source does require a spacer.
		const auto value = scene(160, {
			{0, FragmentationRule::Allow},
			{80, FragmentationRule::Force, FragmentationPageSide::Right},
			{160, FragmentationRule::Force, FragmentationPageSide::Right},
		});
		const PaginationConfig config{.viewport_height = 80};
		const auto pages = paginate_continuous_scene(value, config);
		assert(pages.size() == 3 && pages[1].blank && !pages.back().blank);
		assert_resumable(value, config);
	}

	{
		const auto pages = paginate_continuous_scene(scene(270, {0, 90, 180, 270}),
			PaginationConfig{.viewport_height = 90});
		assert(pages.size() == 3);
		assert_contiguous(pages, 270);
		for (const auto& page : pages) assert(!page.forced && !page.required);
		const auto composition = compose_page(
			scene(270, {0, 90, 180, 270}), pages.front(),
			PaginationConfig{.viewport_height = 90});
		assert(composition.fragments.size() == 1);
		assert(composition.fragments.front().kind == PageFragmentKind::Body);
		assert((composition.fragments.front().source == Box{0, 0, 360, 90}));
		assert((composition.fragments.front().destination == Box{0, 0, 360, 90}));
	}

	{
		const auto pages = paginate_continuous_scene(scene(270, {0, 70, 140, 210, 270}),
			PaginationConfig{.viewport_height = 100});
		assert(pages.size() == 4);
		assert_contiguous(pages, 270);
		for (const auto& page : pages) assert(!page.forced);
		assert(std::abs(pages[0].source_bottom - 70) < .01f);
		assert(std::abs(pages[1].source_bottom - 140) < .01f);
	}

	{
		// An atomic block taller than the viewport has no legal internal break.
		// The core must advance deterministically instead of stalling.
		const auto pages = paginate_continuous_scene(scene(300, {0, 300}),
			PaginationConfig{.viewport_height = 100});
		assert(pages.size() == 3);
		assert_contiguous(pages, 300);
		assert(pages[0].forced);
		assert(pages[1].forced);
		assert(!pages[2].forced);
	}

	{
		// A legal break too close to the page top is rejected by minimum fill.
		const auto pages = paginate_continuous_scene(scene(180, {0, 20, 180}),
			PaginationConfig{.viewport_height = 100, .minimum_fill_ratio = .5f});
		assert(pages.size() == 2);
		assert_contiguous(pages, 180);
		assert(pages[0].forced);
		assert(!pages[1].forced);
		assert(std::abs(pages[0].source_bottom - 100) < .01f);
	}

	{
		// Relax an avoid constraint before making an illegal geometric cut.
		const auto pages = paginate_continuous_scene(scene(180, {
			{0, FragmentationRule::Allow},
			{40, FragmentationRule::Allow},
			{90, FragmentationRule::Avoid},
			{180, FragmentationRule::Allow},
		}), PaginationConfig{.viewport_height = 100, .minimum_fill_ratio = .5f});
		assert(pages.size() == 2);
		assert(std::abs(pages[0].source_bottom - 90) < .01f);
		assert(!pages[0].forced && !pages[0].required);
	}

	{
		// A keep-together run which fits a fresh page moves as a unit even when
		// its leading edge would make the current page shorter than minimum fill.
		// The same rule is relaxed when the run itself is taller than a page.
		const PaginationConfig config{.viewport_height = 100, .minimum_fill_ratio = .5f};
		const auto fitting = paginate_continuous_scene(scene(180, {
			{0, FragmentationRule::Allow},
			{20, FragmentationRule::Allow},
			{60, FragmentationRule::Avoid},
			{90, FragmentationRule::Avoid},
			{110, FragmentationRule::Allow},
			{180, FragmentationRule::Allow},
		}), config);
		assert(fitting.front().source_bottom == 20);
		assert(!fitting.front().forced && !fitting.front().required);

		const auto oversized = paginate_continuous_scene(scene(220, {
			{0, FragmentationRule::Allow},
			{20, FragmentationRule::Allow},
			{60, FragmentationRule::Avoid},
			{90, FragmentationRule::Avoid},
			{160, FragmentationRule::Allow},
			{220, FragmentationRule::Allow},
		}), config);
		assert(oversized.front().source_bottom == 90);
		assert(!oversized.front().forced && !oversized.front().required);
	}

	{
		// Prohibited edges describe an atomic/protected band but can never be
		// relaxed into a purportedly safe cut. A fitting band moves to the next
		// page; an oversized band advances only through explicit fallback.
		const PaginationConfig config{.viewport_height = 100, .minimum_fill_ratio = .5f};
		const auto fitting = paginate_continuous_scene(scene(180, {
			{0, FragmentationRule::Allow},
			{20, FragmentationRule::Allow},
			{60, FragmentationRule::Prohibit},
			{90, FragmentationRule::Prohibit},
			{110, FragmentationRule::Allow},
			{180, FragmentationRule::Allow},
		}), config);
		assert(fitting.front().source_bottom == 20);
		assert(!fitting.front().forced && !fitting.front().required);

		const auto oversized = paginate_continuous_scene(scene(220, {
			{0, FragmentationRule::Allow},
			{20, FragmentationRule::Allow},
			{60, FragmentationRule::Prohibit},
			{90, FragmentationRule::Prohibit},
			{160, FragmentationRule::Prohibit},
			{220, FragmentationRule::Allow},
		}), config);
		assert(oversized.front().source_bottom == 100);
		assert(oversized.front().forced && !oversized.front().required);
	}

	{
		// A direct gap between legal edges is an atomic region even when it has
		// no Avoid/Prohibit marker of its own (for example a block image). Move a
		// fitting object whole; only an actually oversized object may use the
		// explicit viewport-sized geometric fallback.
		const PaginationConfig config{.viewport_height = 100, .minimum_fill_ratio = .5f};
		const auto fitting_scene = scene(200, {
			{0, FragmentationRule::Allow},
			{40, FragmentationRule::Allow},
			{120, FragmentationRule::Allow},
			{200, FragmentationRule::Allow},
		});
		const auto fitting = paginate_continuous_scene(fitting_scene, config);
		assert(fitting.front().source_bottom == 40);
		assert(!fitting.front().forced && !fitting.front().required);
		assert(step_continuous_scene(fitting_scene, 0,
			PageStepDirection::Forward, config) == 40);
		assert(step_continuous_scene(fitting_scene, 150,
			PageStepDirection::Backward, config) == 40);

		// CSS keep-together markers describe the same atomic interval with
		// explicit internal edges. Backward live stepping must still land on the
		// legal leading edge rather than relaxing an Avoid edge inside the box.
		const auto protected_scene = scene(200, {
			{0, FragmentationRule::Allow},
			{40, FragmentationRule::Allow},
			{60, FragmentationRule::Prohibit},
			{80, FragmentationRule::Avoid},
			{120, FragmentationRule::Allow},
			{200, FragmentationRule::Allow},
		});
		assert(step_continuous_scene(protected_scene, 150,
			PageStepDirection::Backward, config) == 40);

		const auto oversized_scene = scene(280, {
			{0, FragmentationRule::Allow},
			{40, FragmentationRule::Allow},
			{220, FragmentationRule::Allow},
			{280, FragmentationRule::Allow},
		});
		const auto oversized = paginate_continuous_scene(oversized_scene, config);
		assert(oversized.front().source_bottom == 100);
		assert(oversized.front().forced && !oversized.front().required);
		assert(step_continuous_scene(oversized_scene, 240,
			PageStepDirection::Backward, config) == 140);

		const auto oversized_protected_scene = scene(280, {
			{0, FragmentationRule::Allow},
			{40, FragmentationRule::Allow},
			{60, FragmentationRule::Prohibit},
			{90, FragmentationRule::Avoid},
			{160, FragmentationRule::Prohibit},
			{220, FragmentationRule::Allow},
			{280, FragmentationRule::Allow},
		});
		assert(step_continuous_scene(oversized_protected_scene, 240,
			PageStepDirection::Backward, config) == 140);

		// A normal line grid keeps the closest sufficiently filled boundary in
		// the requested window; symmetric atomic protection must not make every
		// backward text step overlap an extra line.
		const auto text_lines = scene(200, {0, 40, 60, 80, 100, 120, 200});
		assert(step_continuous_scene(text_lines, 150,
			PageStepDirection::Backward, config) == 60);
	}

	{
		const auto pages = paginate_continuous_scene(scene(180, {
			{0, FragmentationRule::Allow},
			{35, FragmentationRule::Force},
			{80, FragmentationRule::Force},
			{180, FragmentationRule::Allow},
		}), PaginationConfig{.viewport_height = 100});
		assert(pages.size() == 3);
		assert(std::abs(pages[0].source_bottom - 35) < .01f && pages[0].required);
		assert(std::abs(pages[1].source_bottom - 80) < .01f && pages[1].required);
		assert(!pages[2].required);
	}

	{
		// Side-specific forced breaks count physical sheets. A right requirement
		// after the initial right page needs one blank left sheet; the following
		// left requirement already matches and adds no second spacer.
		const auto sided = paginate_continuous_scene(scene(120, {
			{0, FragmentationRule::Allow},
			{40, FragmentationRule::Force, FragmentationPageSide::Right},
			{80, FragmentationRule::Force, FragmentationPageSide::Left},
			{120, FragmentationRule::Allow},
		}), PaginationConfig{.viewport_height = 100});
		assert(sided.size() == 4);
		assert_contiguous(sided, 120);
		assert(!sided[0].blank && sided[0].source_bottom == 40);
		assert(sided[0].next_page_side == FragmentationPageSide::Right);
		assert(sided[1].blank && sided[1].source_top == 40);
		assert(!sided[2].blank && sided[2].source_top == 40 &&
			sided[2].source_bottom == 80);
		assert(sided[2].next_page_side == FragmentationPageSide::Left);
		assert(!sided[3].blank && sided[3].source_top == 80);
		const auto blank_composition = compose_page(
			scene(120, {{0, FragmentationRule::Allow},
				{40, FragmentationRule::Force, FragmentationPageSide::Right},
				{80, FragmentationRule::Force, FragmentationPageSide::Left},
				{120, FragmentationRule::Allow}}),
			sided[1], PaginationConfig{.viewport_height = 100});
		assert(blank_composition.fragments.empty());

		// Recto follows progression: it is left in an RTL publication. A side
		// requirement at source zero can therefore insert a leading parity sheet.
		const auto leading = paginate_continuous_scene(scene(80, {
			{0, FragmentationRule::Force, FragmentationPageSide::Recto},
			{80, FragmentationRule::Allow},
		}), PaginationConfig{
			.viewport_height = 100,
			.progression = PaginationConfig::Progression::RightToLeft,
			.first_page_side = PaginationConfig::PhysicalSide::Right,
		});
		assert(leading.size() == 2 && leading[0].blank);
		assert(leading[0].source_top == 0 && leading[1].source_top == 0);
		assert_contiguous(leading, 80);

		assert(rejects<std::length_error>([&] {
			(void)paginate_continuous_scene(scene(120, {
				{0, FragmentationRule::Allow},
				{40, FragmentationRule::Force, FragmentationPageSide::Right},
				{120, FragmentationRule::Allow},
			}), PaginationConfig{.viewport_height = 100, .maximum_pages = 2});
		}));
	}

	{
		const auto inset = paginate_continuous_scene(scene(160, {0, 80, 160}),
			PaginationConfig{.viewport_height = 100, .inset_top = 10, .inset_bottom = 10});
		assert(inset.size() == 2);
		assert_contiguous(inset, 160);
		assert(!inset[0].forced && !inset[1].forced);
	}

	{
		// A continuation beginning at a legal table-row edge reserves the
		// repeated header band. Source coordinates remain contiguous; only the
		// second page's available body extent becomes shorter.
		auto value = scene(420, {0, 60, 120, 180, 240, 300, 360, 420});
		value.table_fragmentation_contexts.push_back({
			.id = 1,
			.table_left = 12,
			.table_right = 308,
			.table_top = 0,
			.table_bottom = 360,
			.header_top = 0,
			.header_bottom = 60,
			.continuation_boundaries = {60, 120, 180, 240, 300},
		});
		const auto pages = paginate_continuous_scene(
			value, PaginationConfig{.viewport_height = 180});
		assert_contiguous(pages, 420);
		assert(pages.size() == 3);
		assert(pages[0].source_bottom == 180 && pages[0].repeated_table_headers.empty());
		assert(pages[1].source_top == 180 && pages[1].source_bottom == 300);
		assert(pages[1].repeated_table_headers.size() == 1);
		const auto& repeat = pages[1].repeated_table_headers.front();
		assert(repeat.table_id == 1 && repeat.source_top == 0 && repeat.source_bottom == 60);
		assert(repeat.destination_top == 0);
		assert(pages[2].source_top == 300 && pages[2].source_bottom == 420);
		assert(pages[2].repeated_table_headers.size() == 1);

		// A geometric cut through an oversized row is not an advertised table
		// continuation and therefore must not synthesize a repeated header.
		auto atomic = scene(300, {0, 20, 300});
		atomic.table_fragmentation_contexts.push_back({
			.id = 1, .table_left = 0, .table_right = 320,
			.table_top = 0, .table_bottom = 300,
			.header_top = 0, .header_bottom = 20,
			.continuation_boundaries = {20},
		});
		const auto forced = paginate_continuous_scene(
			atomic, PaginationConfig{.viewport_height = 100});
		assert(forced[1].source_top == 100);
		assert(forced[1].forced && forced[1].repeated_table_headers.empty());
	}

	{
		// A page ending inside a table reserves its authored footer at the
		// bottom. The resulting earlier row edge becomes the page boundary;
		// source coordinates remain contiguous and the last table fragment uses
		// the original footer rather than duplicating it.
		auto value = scene(450, {0, 40, 100, 160, 220, 280, 340, 390, 450});
		value.table_fragmentation_contexts.push_back({
			.id = 1,
			.table_left = 24,
			.table_right = 624,
			.table_top = 0,
			.table_bottom = 390,
			.header_top = 0,
			.header_bottom = 40,
			.footer_top = 360,
			.footer_bottom = 390,
			.continuation_boundaries = {40, 100, 160, 220, 280, 340},
		});
		const auto pages = paginate_continuous_scene(
			value, PaginationConfig{.viewport_height = 240});
		assert_contiguous(pages, 450);
		assert(pages.size() == 3);
		assert(pages[0].source_bottom == 160);
		assert(pages[0].repeated_table_headers.empty());
		assert(pages[0].repeated_table_footers.size() == 1);
		const auto& first_footer = pages[0].repeated_table_footers.front();
		assert(first_footer.table_id == 1 && first_footer.source_top == 360 &&
			first_footer.source_bottom == 390 && first_footer.destination_top == 210);
		assert(pages[1].source_top == 160 && pages[1].source_bottom == 280);
		assert(pages[1].repeated_table_headers.size() == 1);
		assert(pages[1].repeated_table_footers.size() == 1);
		assert(pages[2].source_top == 280 && pages[2].source_bottom == 450);
		assert(pages[2].repeated_table_headers.size() == 1);
		assert(pages[2].repeated_table_footers.empty());
		assert_resumable(value, {.viewport_height = 240});
		const auto composition = compose_page(
			value, pages[1], PaginationConfig{.viewport_height = 240});
		assert(composition.width == value.width && composition.height == 240);
		assert((composition.content_clip == Box{0, 0, value.width, 240}));
		assert(composition.fragments.size() == 3);
		const auto& body = composition.fragments[0];
		assert(body.kind == PageFragmentKind::Body && body.table_id == 0);
		assert((body.source == Box{0, 160, value.width, 120}));
		assert((body.destination == Box{0, 40, value.width, 120}));
		const auto& header = composition.fragments[1];
		assert(header.kind == PageFragmentKind::RepeatedTableHeader && header.table_id == 1);
		assert((header.source == Box{24, 0, 600, 40}));
		assert((header.destination == Box{24, 0, 600, 40}));
		const auto& footer = composition.fragments[2];
		assert(footer.kind == PageFragmentKind::RepeatedTableFooter && footer.table_id == 1);
		assert((footer.source == Box{24, 360, 600, 30}));
		assert((footer.destination == Box{24, 210, 600, 30}));
		auto invalid_header = pages[1];
		invalid_header.repeated_table_headers[0].destination_top = 1;
		assert(rejects<std::invalid_argument>([&] {
			(void)compose_page(value, invalid_header,
				PaginationConfig{.viewport_height = 240});
		}));
		auto overlapping_body = pages[1];
		overlapping_body.source_bottom += 60;
		assert(rejects<std::invalid_argument>([&] {
			(void)compose_page(value, overlapping_body,
				PaginationConfig{.viewport_height = 240});
		}));
		assert(step_continuous_scene(
			value, 0, PageStepDirection::Forward,
			PaginationConfig{.viewport_height = 240}) == 220);

		auto bordered = value;
		bordered.table_fragmentation_contexts[0].edges = {
			{0, {24, -2, 600, 4}},
			{40, {24, 38, 600, 4}},
			{160, {24, 158, 600, 4}},
			{280, {24, 278, 600, 4}},
			{360, {24, 358, 600, 4}},
			{390, {24, 388, 600, 4}},
		};
		const auto repaired = compose_page(
			bordered, pages[1], PaginationConfig{.viewport_height = 240});
		assert(repaired.fragments.size() == 7);
		assert(repaired.fragments[0].kind == PageFragmentKind::Body);
		assert(repaired.fragments[1].kind == PageFragmentKind::RepeatedTableHeader);
		assert(repaired.fragments[2].kind == PageFragmentKind::TableFragmentEdge &&
			repaired.fragments[2].source_edge_y == 0);
		assert(repaired.fragments[3].kind == PageFragmentKind::TableFragmentEdge &&
			repaired.fragments[3].source_edge_y == 40);
		assert((repaired.fragments[3].destination == Box{24, 38, 600, 4}));
		assert(repaired.fragments[4].kind == PageFragmentKind::RepeatedTableFooter);
		assert(repaired.fragments[5].kind == PageFragmentKind::TableFragmentEdge &&
			repaired.fragments[5].source_edge_y == 360);
		assert((repaired.fragments[5].destination == Box{24, 208, 600, 4}));
		assert(repaired.fragments[6].kind == PageFragmentKind::TableFragmentEdge &&
			repaired.fragments[6].source_edge_y == 390);

		auto oversized = value;
		oversized.table_fragmentation_contexts[0].footer_top = 290;
		oversized.table_fragmentation_contexts[0].footer_bottom = 390;
		oversized.table_fragmentation_contexts[0].continuation_boundaries =
			{40, 100, 160, 220, 280};
		const auto without_footer = paginate_continuous_scene(
			oversized, PaginationConfig{.viewport_height = 180});
		assert(without_footer.front().repeated_table_footers.empty());
	}

	{
		// A table does not need an authored header to expose certified
		// continuation edges. Its footer can still repeat without inventing an
		// empty header band or shifting the body down from the top inset.
		auto value = scene(450, {0, 60, 120, 180, 240, 300, 360, 390, 450});
		value.table_fragmentation_contexts.push_back({
			.id = 1,
			.table_left = 24,
			.table_right = 324,
			.table_top = 0,
			.table_bottom = 390,
			.footer_top = 360,
			.footer_bottom = 390,
			.continuation_boundaries = {60, 120, 180, 240, 300},
		});
		const PaginationConfig config{
			.viewport_height = 180, .inset_top = 12, .inset_bottom = 8};
		const auto pages = paginate_continuous_scene(value, config);
		assert_contiguous(pages, 450);
		assert(!pages.front().repeated_table_footers.empty());
		for (const auto& page : pages) assert(page.repeated_table_headers.empty());
		const auto composition = compose_page(value, pages.front(), config);
		assert(composition.fragments.size() == 2);
		assert(composition.fragments[0].kind == PageFragmentKind::Body);
		assert(composition.fragments[0].destination.y == 12);
		assert(composition.fragments[1].kind == PageFragmentKind::RepeatedTableFooter);
		assert(composition.fragments[1].destination.y == 142);
	}

	{
		// A same-document noteref reserves page-bottom space and replays the
		// original semantic scene rectangle. Repeated references to the same note
		// on one page are deduplicated, and continuous source pages stay contiguous.
		auto value = scene(360, {0, 60, 120, 180, 240, 300, 360});
		value.anchors.push_back({"note one", {20, 300, 320, 40}, true, "Footnote body"});
		value.links.push_back({"#note%20one", {100, 100, 12, 12}, true});
		value.links.push_back({"#note%20one", {140, 110, 12, 12}, true});
		const PaginationConfig config{.viewport_height = 180};
		const auto pages = paginate_continuous_scene(value, config);
		assert_contiguous(pages, 360);
		assert(pages.front().source_bottom == 120);
		assert(pages.front().footnotes.size() == 1);
		const auto& note = pages.front().footnotes.front();
		assert((note.source == Box{20, 300, 320, 40}));
		assert(note.destination_top == 140);
		const auto composition = compose_page(value, pages.front(), config);
		assert(composition.fragments.size() == 2);
		assert(composition.fragments[0].kind == PageFragmentKind::Body);
		assert((composition.fragments[0].destination == Box{0, 0, 360, 120}));
		assert(composition.fragments[1].kind == PageFragmentKind::Footnote);
		assert((composition.fragments[1].source == note.source));
		assert((composition.fragments[1].destination == Box{20, 140, 320, 40}));
		assert(step_continuous_scene(value, 0, PageStepDirection::Forward, config) == 180);

		auto malformed = value;
		malformed.links[0].href = "#note%2";
		malformed.links[1].href = "other.xhtml#note%20one";
		const auto without_local_note = paginate_continuous_scene(malformed, config);
		assert(without_local_note.front().footnotes.empty());
		assert(without_local_note.front().source_bottom == 180);
	}

	{
		// A promoted local note at the end of a later body page has exactly
		// one paint mapping. Its original scene and logical page stay intact.
		auto value = scene(260, {0, 60, 120, 180, 220, 240, 260});
		value.anchors.push_back({"note", {0, 220, 360, 40}, true, "Six feet."});
		value.links.push_back({"#note", {100, 40, 12, 12}, true});
		const auto text = [](Box box, std::string content) {
			Command command{};
			command.kind = CommandKind::Text;
			command.font = 1;
			command.shadow_layer = 23; // Transient and absent after reload.
			command.box = box;
			command.text = std::move(content);
			return command;
		};
		FontDefinition definition;
		definition.id = 1;
		definition.size = 16;
		value.fonts.push_back(definition);
		value.commands.push_back(text({0, 200, 150, 20}, "End of body."));
		value.commands.push_back(text({0, 220, 50, 20}, "Six "));
		value.commands.push_back(text({0, 240, 50, 20}, "feet."));
		const PaginationConfig config{.viewport_height = 192, .inset_top = 5, .inset_bottom = 7};
		assert_resumable(value, config);
		const auto pages = paginate_continuous_scene(value, config);
		assert_contiguous(pages, 260);
		assert(pages.size() == 2 && pages.front().source_bottom == 120);
		assert(pages.front().footnotes.size() == 1);
		assert(pages.front().footnotes.front().source == value.anchors[0].bounds);
		assert(pages.front().promoted_footnote_tail.empty());
		assert((pages.back().promoted_footnote_tail == std::vector<std::size_t>{0}));
		const auto last = compose_page(value, pages.back(), config);
		assert(last.fragments.size() == 1 && last.fragments[0].kind == PageFragmentKind::Body);
		assert((last.fragments[0].source == Box{0, 120, 360, 100}));
		assert((last.fragments[0].destination == Box{0, 5, 360, 100}));
		assert(value.commands.size() == 3 && value.commands.back().text == "feet.");
		assert(value.commands.back().box.y == 240 && value.anchors[0].bounds.y == 220);
		assert(step_continuous_scene(value, 0, PageStepDirection::Forward, config) == 180);
		auto invalid = pages.back();
		invalid.promoted_footnote_tail.push_back(0);
		assert(rejects<std::invalid_argument>([&] { (void)compose_page(value, invalid, config); }));
		invalid.promoted_footnote_tail = {1};
		assert(rejects<std::invalid_argument>([&] { (void)compose_page(value, invalid, config); }));

		const auto same = paginate_continuous_scene(value, {.viewport_height = 300});
		assert(same.size() == 1 && same[0].footnotes.empty() && same[0].promoted_footnote_tail.empty());
		const auto keep_body = [&](const Scene& input) {
			const auto result = paginate_continuous_scene(input, config);
			assert_contiguous(result, 260);
			const auto& end = result.back();
			assert(end.promoted_footnote_tail.empty());
			const auto page = compose_page(input, end, config);
			assert(page.fragments[0].source.height == end.source_bottom - end.source_top);
		};
		auto orphan = value;
		orphan.links.clear();
		keep_body(orphan);
		auto same_page_reference = value;
		same_page_reference.links.push_back({"#note", {120, 170, 10, 10}, true});
		keep_body(same_page_reference);
		auto shared = value;
		shared.anchors[0].bounds.width = 120;
		keep_body(shared);
		shared = value;
		shared.commands.push_back(text({150, 220, 55, 20}, "Other"));
		keep_body(shared);
		shared = value;
		shared.commands[0].box.height = 25;
		keep_body(shared);
		shared = value;
		shared.anchors.push_back({"orphan", {110, 220, 60, 20}, true, "Other"});
		keep_body(shared);
		shared = value;
		shared.media_regions.emplace_back().bounds = {120, 220, 60, 20};
		keep_body(shared);
		auto protected_note = value;
		protected_note.fragmentation_breaks[4].rule = FragmentationRule::Prohibit;
		keep_body(protected_note);

		// Adjacent notes can be removed together only when both were
		// promoted. Keep the unreferenced first note in its original place.
		auto pair = value;
		pair.anchors[0] = {"first", {0, 220, 360, 20}, true, "Six "};
		pair.anchors.push_back({"note", {0, 240, 360, 20}, true, "feet."});
		auto paired = paginate_continuous_scene(pair, config);
		assert((paired.back().promoted_footnote_tail == std::vector<std::size_t>{1}));
		assert(compose_page(pair, paired.back(), config).fragments[0].source.height == 120);
		pair.links.push_back({"#first", {140, 60, 12, 12}, true});
		paired = paginate_continuous_scene(pair, config);
		assert_resumable(pair, config);
		assert((paired.back().promoted_footnote_tail == std::vector<std::size_t>{1, 0}));
		assert(compose_page(pair, paired.back(), config).fragments[0].source.height == 100);

		// An external note may have identical coordinates. It cannot move
		// an unreferenced note from the local body.
		const std::vector<PageSourceScene> sources{{1, 360, 260, value.fragmentation_breaks}};
		const auto external = paginate_continuous_scene(orphan, config, sources,
			{{value.links[0].bounds, 1, 1, value.anchors[0].bounds}});
		assert(external.front().footnotes.front().source_scene == 1);
		assert(external.back().promoted_footnote_tail.empty());
	}

	{
		// A terminal group can include inset notes, paragraph margins and
		// a note longer than a viewport. All source lines have one owner,
		// including after a resume in the middle of note-only sheets.
		auto value = scene(560, {0, 60, 120, 180, 240, 260, 300, 360, 420, 480, 540, 560});
		value.anchors = {{"short", {20, 240, 320, 20}, true, "S"},
			{"letter", {20, 300, 320, 240}, true, "A\nB C D"}};
		value.links = {{"#short", {20, 20, 10, 10}, true}, {"#letter", {80, 125, 10, 10}, true}};
		FontDefinition font;
		font.id = 1;
		font.size = 16;
		value.fonts.push_back(font);
		for (const auto& [y, label] : std::vector<std::pair<float, std::string>>{
			{200, "body"}, {240, "S"}, {300, "A"}, {360, "B"}, {420, "C"}, {480, "D"}}) {
			Command command{};
			command.kind = CommandKind::Text;
			command.text = label;
			command.font = 1;
			command.box = {20, y, 150, 20};
			value.commands.push_back(command);
		}
		const PaginationConfig config{.viewport_height = 180};
		assert_resumable(value, config);
		const auto pages = paginate_continuous_scene(value, config);
		float body = 0, letter = 300, previous = 0;
		std::size_t short_notes = 0, long_notes = 0, ends = 0;
		for (const auto& page : pages) {
			assert(page.source_top == previous);
			previous = page.source_bottom;
			if (page.terminal_footnotes) {
				assert(*page.terminal_footnotes == 0 && page.source_bottom == 560);
				++ends;
			}
			const auto composed = compose_page(value, page, config);
			assert(!composed.fragments.empty());
			for (const auto& fragment : composed.fragments) {
				const auto& box = fragment.source;
				if (fragment.kind == PageFragmentKind::Body) {
					assert(box.y == body);
					body += box.height;
				} else if (box.y == 240) {
					assert(box == value.anchors.front().bounds);
					++short_notes;
				} else {
					assert(fragment.kind == PageFragmentKind::Footnote && box.y == letter);
					letter += box.height;
					++long_notes;
				}
			}
		}
		assert(body == 240 && letter == 540 && previous == 560);
		assert(ends == 1 && short_notes == 1 && long_notes > 1);
		const auto keep_original = [&](const Scene& input) {
			for (const auto& page : paginate_continuous_scene(input, config))
				assert(!page.terminal_footnotes);
		};
		auto mixed = value;
		mixed.commands[0].box.y = 270;
		keep_original(mixed);
		mixed = value;
		mixed.links.erase(mixed.links.begin());
		keep_original(mixed);
		mixed = value;
		mixed.commands.back().box.x = 0;
		keep_original(mixed);
	}

	{
		// A short note can have its own inset box and a trailing paragraph
		// margin. Its footer can then be followed by an otherwise empty sheet,
		// or by a body page with enough space to display the same note twice.
		const auto short_note = [](float height, std::vector<float> breaks, float start, float call) {
			auto value = scene(height, std::move(breaks));
			value.anchors = {{"note", {18, start, 324, 20}, true, "\nOne pull. Back\n"},
				{"signal", {18, start, 324, 20}, false, ""}};
			value.links = {{"#note", {80, call, 12, 10}, true},
				{"#call", {110, start + 1, 40, 18}, false}};
			FontDefinition font;
			font.id = 1;
			font.size = 16;
			value.fonts.push_back(font);
			for (const auto& [box, text] : std::vector<std::pair<Box, std::string>>{
					{{18, start - 25, 110, 18}, "last line"}, {{18, start + 1, 36, 18}, "One"},
					{{58, start + 1, 48, 18}, "pull."}, {{110, start + 1, 40, 18}, "Back"}}) {
				auto& cmd = value.commands.emplace_back();
				cmd.kind = CommandKind::Text;
				cmd.font = 1;
				cmd.text = text;
				cmd.box = box;
			}
			return value;
		};
		const auto separate = short_note(330, {0, 60, 120, 180, 240, 285, 305, 330}, 285, 35);
		const auto nearby = short_note(260, {0, 60, 120, 150, 180, 220, 240, 260}, 220, 80);
		const PaginationConfig config{.viewport_height = 180};
		for (const auto* example : {&separate, &nearby}) {
			const auto& value = *example;
			assert_resumable(value, config);
			const auto pages = paginate_continuous_scene(value, config);
			assert_contiguous(pages, value.height);
			assert(pages.size() == 2 && pages[0].footnotes.size() == 1);
			assert(pages[0].footnotes[0].source == value.anchors[0].bounds);
			assert(pages[1].terminal_footnotes == 0 && pages[1].footnotes.empty());
			const auto last = compose_page(value, pages[1], config);
			assert(last.fragments.size() == 1 && last.fragments[0].kind == PageFragmentKind::Body);
			const auto& box = last.fragments[0].source;
			assert(box.y == pages[0].source_bottom && box.y + box.height == value.anchors[0].bounds.y);
		}

		// When an earlier forced break puts the call and the note together,
		// the ordinary body owns both. A wider viewport has the same result.
		auto together = nearby;
		together.fragmentation_breaks[2].rule = FragmentationRule::Force;
		together.links[0].bounds.y = 135;
		assert_resumable(together, config);
		const auto natural = paginate_continuous_scene(together, config);
		assert(natural.size() == 2 && natural[1].source_top == 120);
		assert(natural[1].footnotes.empty() && !natural[1].terminal_footnotes);
		assert(compose_page(together, natural[1], config).fragments[0].source.height == 140);
		const auto single = paginate_continuous_scene(nearby, {.viewport_height = 260});
		assert(single.size() == 1 && !single[0].terminal_footnotes && single[0].footnotes.empty());

		// Ordinary ink in the apparent trailing margin prevents detachment.
		auto mixed = nearby;
		auto more = mixed.commands[0];
		more.box.y = 241;
		mixed.commands.push_back(more);
		const auto keep = paginate_continuous_scene(mixed, config);
		assert(!keep.back().terminal_footnotes);
		const auto body = compose_page(mixed, keep.back(), config).fragments[0].source;
		assert(body.y + body.height == mixed.height);
	}

	{
		// A note taller than its bounded page-bottom area continues through
		// certified source boundaries. Candidate-page probing must not consume
		// continuation state before the winning body boundary is committed.
		std::vector<float> breaks;
		for (float y = 0; y <= 900; y += 30) breaks.push_back(y);
		auto value = scene(900, breaks);
		value.anchors.push_back({"long-note", {20, 690, 320, 180}, true, "Long note"});
		value.links.push_back({"#long-note", {100, 40, 12, 12}, true});
		const PaginationConfig config{.viewport_height = 180};
		assert_resumable(value, config);
		const auto pages = paginate_continuous_scene(value, config);
		assert_contiguous(pages, 900);
		std::vector<Box> slices;
		for (const auto& page : pages)
			for (const auto& note : page.footnotes) slices.push_back(note.source);
		assert(slices.size() == 3);
		assert((slices[0] == Box{20, 690, 320, 60}));
		assert((slices[1] == Box{20, 750, 320, 60}));
		assert((slices[2] == Box{20, 810, 320, 60}));
		for (const auto& page : pages) assert(!page.forced);
		for (std::size_t index = 1; index < slices.size(); ++index)
			assert(std::abs(slices[index - 1].y + slices[index - 1].height -
				slices[index].y) < .01f);
		assert(step_continuous_scene(value, 0, PageStepDirection::Forward, config) == 180);

		// A final continuation slice is insufficient proof of an intact,
		// independently movable target on a single body page.
		value.anchors.front().bounds = {0, 720, 360, 180};
		const auto split = paginate_continuous_scene(value, config);
		assert_contiguous(split, 900);
		for (const auto& page : split) assert(page.promoted_footnote_tail.empty());
	}

	{
		// A resolved note in another XHTML scene keeps that scene's identity and
		// uses its own fragmentation boundaries. Its y range may overlap the body
		// scene because those coordinates belong to independent documents.
		auto value = scene(360, {0, 60, 120, 180, 240, 300, 360});
		const std::vector<PageSourceScene> sources{{
			.id = 1,
			.width = 360,
			.height = 240,
			.fragmentation_breaks = {
				{0, FragmentationRule::Allow}, {60, FragmentationRule::Allow},
				{120, FragmentationRule::Allow}, {180, FragmentationRule::Allow},
				{240, FragmentationRule::Allow},
			},
		}};
		const std::vector<ResolvedPageFootnote> resolved{
			{{100, 100, 12, 12}, 1, 7, {20, 60, 320, 120}},
			{{140, 110, 12, 12}, 1, 7, {20, 60, 320, 120}},
		};
		const PaginationConfig config{.viewport_height = 180};
		const auto pages = paginate_continuous_scene(value, config, sources, resolved);
		assert_resumable(value, config, sources, resolved);
		PaginationCursor cursor(value, config, sources, resolved);
		auto first_note = cursor.next();
		while (first_note && first_note->footnotes.empty()) first_note = cursor.next();
		assert(first_note && first_note->footnotes.size() == 1);
		const auto saved = cursor.checkpoint();
		auto modified = resolved;
		modified[0].source_id += 1;
		assert(rejects<std::invalid_argument>([&] {
			PaginationCursor(value, config, sources, modified).restore(saved);
		}));
		auto other = sources;
		other.front().fragmentation_breaks[1].y += 1;
		assert(rejects<std::invalid_argument>([&] {
			PaginationCursor(value, config, other, resolved).restore(saved);
		}));
		// More than a page's worth of references must continue or fail
		// explicitly. Never silently discard the 129th target.
		std::vector<ResolvedPageFootnote> many;
		for (std::uint32_t i = 0; i < 129; ++i)
			many.push_back({{100, 10, 12, 12}, 1, i, {0, 0, 360, 1}});
		const auto crowded = paginate_continuous_scene(value, config, sources, many);
		std::size_t placed = 0;
		for (const auto& page : crowded) placed += page.footnotes.size();
		assert(placed == many.size());
		for (std::uint32_t i = 129; i <= 4096; ++i)
			many.push_back({{100, 10, 12, 12}, 1, i, {0, 0, 360, 1}});
		PaginationCursor capped(value, config, sources, many);
		const auto original = capped.checkpoint();
		assert(rejects<std::length_error>([&] { (void)capped.next(); }));
		assert(capped.checkpoint() == original);
		assert_contiguous(pages, 360);
		std::vector<PageFootnote> notes;
		for (const auto& page : pages)
			for (const auto& note : page.footnotes) notes.push_back(note);
		assert(notes.size() == 2);
		assert(notes[0].source_scene == 1 && notes[1].source_scene == 1);
		assert((notes[0].source == Box{20, 60, 320, 60}));
		assert((notes[1].source == Box{20, 120, 320, 60}));
		const auto first_page = std::find_if(pages.begin(), pages.end(), [](const auto& page) {
			return !page.footnotes.empty();
		});
		assert(first_page != pages.end());
		const auto composition = compose_page(value, *first_page, config, sources);
		assert(composition.fragments.back().kind == PageFragmentKind::Footnote);
		assert(composition.fragments.back().source_scene == 1);
		assert(rejects<std::invalid_argument>([&] {
			(void)compose_page(value, *first_page, config);
		}));
	}

	{
		// If the body ends while a promoted note is still pending, trailing
		// footnote-only pages complete it. An atomic note with no internal legal
		// edge is geometrically clipped, explicitly marking those pages forced.
		auto value = scene(300, {0, 100, 200, 300});
		value.anchors.push_back({"atomic-note", {20, 100, 320, 200}, true, "Atomic note"});
		value.links.push_back({"#atomic-note", {100, 20, 12, 12}, true});
		const PaginationConfig config{
			.viewport_height = 100, .minimum_fill_ratio = .9f, .maximum_pages = 20};
		assert_resumable(value, config);
		const auto pages = paginate_continuous_scene(value, config);
		assert(pages.size() > 3);
		assert(pages.front().source_top == 0 && pages[2].source_bottom == 300);
		std::vector<Box> slices;
		bool saw_tail = false;
		for (const auto& page : pages) {
			if (page.source_top == page.source_bottom) {
				saw_tail = true;
				assert(page.source_top == 300 && !page.footnotes.empty());
				const auto composition = compose_page(value, page, config);
				assert(!composition.fragments.empty());
				for (const auto& fragment : composition.fragments)
					assert(fragment.kind == PageFragmentKind::Footnote);
			}
			for (const auto& note : page.footnotes) slices.push_back(note.source);
		}
		assert(saw_tail && !slices.empty());
		assert(std::abs(slices.front().y - 100) < .01f);
		assert(std::abs(slices.back().y + slices.back().height - 300) < .01f);
		for (std::size_t index = 1; index < slices.size(); ++index)
			assert(std::abs(slices[index - 1].y + slices[index - 1].height -
				slices[index].y) < .01f);
		assert(std::any_of(pages.begin(), pages.end(), [](const auto& page) {
			return page.forced && !page.footnotes.empty();
		}));
		assert(rejects<std::length_error>([&] {
			(void)paginate_continuous_scene(value, PaginationConfig{
				.viewport_height = 100, .minimum_fill_ratio = .9f, .maximum_pages = 3});
		}));
		auto invalid_tail = pages.back();
		invalid_tail.footnotes.clear();
		assert(rejects<std::invalid_argument>([&] {
			(void)compose_page(value, invalid_tail, config);
		}));
	}

	{
		// Page actions start from the live continuous viewport, not from a
		// preassigned page number. Forward and backward both preserve legal edges.
		const auto value = scene(300, {
			{0, FragmentationRule::Allow},
			{70, FragmentationRule::Allow},
			{140, FragmentationRule::Avoid},
			{210, FragmentationRule::Force},
			{300, FragmentationRule::Allow},
		});
		const PaginationConfig config{.viewport_height = 100, .minimum_fill_ratio = .5f};
		const ContinuousPageStepIndex index(value);
		assert(index.scene_height() == 300 && index.boundary_count() == 5);
		assert(std::abs(step_continuous_scene(value, 25, PageStepDirection::Forward, config) - 125) < .01f);
		assert(std::abs(index.step(25, PageStepDirection::Forward, config) - 125) < .01f);
		assert(std::abs(step_continuous_scene(value, 80, PageStepDirection::Forward, config) - 140) < .01f);
		assert(std::abs(step_continuous_scene(value, 150, PageStepDirection::Forward, config) - 210) < .01f);
		assert(std::abs(step_continuous_scene(value, 250, PageStepDirection::Backward, config) - 210) < .01f);
		assert(std::abs(step_continuous_scene(value, 190, PageStepDirection::Backward, config) - 140) < .01f);
		assert(step_continuous_scene(value, 0, PageStepDirection::Backward, config) == 0);
	}

	{
		// A boundary that differs from the platform-rounded live origin by a
		// fraction of one CSS pixel must not trap repeated page actions.
		const auto value = scene(160, {0, 20, 160});
		const PaginationConfig config{.viewport_height = 50, .minimum_fill_ratio = .5f};
		assert(step_continuous_scene(value, 19.8f, PageStepDirection::Forward, config) > 60);
		assert(step_continuous_scene(value, 20.2f, PageStepDirection::Backward, config) == 0);
	}

	{
		// Both live search windows may be narrower than the origin tolerance.
		// In the physical page map the same exact edge still specifies a side.
		const PaginationConfig config{.viewport_height = .25f};
		auto value = scene(1, {0, .25f, .375f, .625f, 1});
		assert(step_continuous_scene(value, 0, PageStepDirection::Forward, config) == .25f);
		assert(step_continuous_scene(value, 1, PageStepDirection::Backward, config) == .75f);
		value.fragmentation_breaks[1] = {.25f, FragmentationRule::Force, FragmentationPageSide::Right};
		const auto pages = paginate_continuous_scene(value, config);
		assert(pages.size() >= 3 && pages[0].required && pages[1].blank && pages[2].source_top == .25f);
		assert_resumable(value, config);
	}

	assert(rejects<std::invalid_argument>([] {
		(void)paginate_continuous_scene(scene(100, {0, 100}),
			PaginationConfig{.viewport_height = 0});
	}));
	assert(rejects<std::invalid_argument>([] {
		(void)paginate_continuous_scene(scene(100, {0, 90}),
			PaginationConfig{.viewport_height = 50});
	}));
	assert(rejects<std::invalid_argument>([] {
		(void)paginate_continuous_scene(scene(100, {0, 50, 50, 100}),
			PaginationConfig{.viewport_height = 50});
	}));
	assert(rejects<std::invalid_argument>([] {
		(void)paginate_continuous_scene(scene(100, {
			{0, FragmentationRule::Allow},
			{100, static_cast<FragmentationRule>(99)},
		}), PaginationConfig{.viewport_height = 50});
	}));
	assert(rejects<std::length_error>([] {
		(void)paginate_continuous_scene(scene(300, {0, 300}),
			PaginationConfig{.viewport_height = 100, .maximum_pages = 2});
	}));
	assert(rejects<std::invalid_argument>([] {
		auto value = scene(200, {0, 100, 200});
		value.table_fragmentation_contexts.push_back({
			.id = 1, .table_left = 0, .table_right = 320,
			.table_top = 0, .table_bottom = 200,
			.header_top = 0, .header_bottom = 40,
			.continuation_boundaries = {90},
		});
		(void)paginate_continuous_scene(value, PaginationConfig{.viewport_height = 100});
	}));
	assert(rejects<std::invalid_argument>([] {
		(void)step_continuous_scene(scene(100, {0, 100}), -1,
			PageStepDirection::Forward, PaginationConfig{.viewport_height = 50});
	}));
	assert(rejects<std::invalid_argument>([] {
		(void)ContinuousPageStepIndex(scene(100, {0, 90}));
	}));

	return 0;
}
