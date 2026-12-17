#include "html_checkpoint.h"
#include "book/core/html_pagination.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace bookcore::html {

namespace {

// A scene position is later projected through a platform scale and rounded to
// device pixels. Treat sub-half-CSS-pixel edges as the same live origin so a
// page action can never select a boundary which rounds back to its current
// scroll position indefinitely.
constexpr float live_origin_epsilon = .5f;
constexpr float first_footnote_gap = 8.f;
constexpr float subsequent_footnote_gap = 4.f;
constexpr std::size_t maximum_footnotes_per_page = 128;
constexpr std::size_t maximum_pending_notes = 4096;
constexpr std::size_t maximum_promoted_notes = 65536;

int hexadecimal(char value) {
	if (value >= '0' && value <= '9') return value - '0';
	if (value >= 'a' && value <= 'f') return value - 'a' + 10;
	if (value >= 'A' && value <= 'F') return value - 'A' + 10;
	return -1;
}

std::optional<std::string> local_fragment(std::string_view href) {
	if (href.size() < 2 || href.front() != '#') return std::nullopt;
	std::string result;
	result.reserve(href.size() - 1);
	for (std::size_t index = 1; index < href.size(); ++index) {
		if (href[index] != '%') {
			if (href[index] == '\0') return std::nullopt;
			result.push_back(href[index]);
			continue;
		}
		if (index + 2 >= href.size()) return std::nullopt;
		const auto high = hexadecimal(href[index + 1]);
		const auto low = hexadecimal(href[index + 2]);
		if (high < 0 || low < 0) return std::nullopt;
		const auto decoded = static_cast<char>((high << 4) | low);
		if (decoded == '\0') return std::nullopt;
		result.push_back(decoded);
		index += 2;
	}
	if (result.empty()) return std::nullopt;
	return result;
}

bool valid_box(const Box& value) {
	return std::isfinite(value.x) && std::isfinite(value.y) &&
		std::isfinite(value.width) && std::isfinite(value.height) &&
		value.width > 0 && value.height > 0;
}

class FootnoteIndex {
public:
	struct Target {
		std::uint32_t source_scene = 0;
		Box bounds;
		const std::vector<FragmentationBoundary>* breaks = nullptr;
		float first_reference = std::numeric_limits<float>::infinity();
	};

	struct Pending {
		const Target* target = nullptr;
		float source_top = 0;
	};

	struct State {
		std::vector<Pending> pending;
	};

	FootnoteIndex(const Scene& scene,
		const std::vector<PageSourceScene>& source_scenes,
		const std::vector<ResolvedPageFootnote>& resolved_footnotes) {
		targets_.reserve(scene.anchors.size() + resolved_footnotes.size());
		std::unordered_map<std::string, Target*> targets;
		targets.reserve(scene.anchors.size());
		for (const auto& anchor : scene.anchors) {
			if (!scene.footnotes_in_flow && anchor.footnote && valid_box(anchor.bounds) &&
				anchor.bounds.y >= 0 && anchor.bounds.y + anchor.bounds.height <= scene.height + .01f) {
				targets_.push_back({0, anchor.bounds, &scene.fragmentation_breaks});
				targets.emplace(anchor.id, &targets_.back());
			}
		}
		values_.reserve(scene.links.size() + resolved_footnotes.size());
		std::size_t order = 0;
		for (const auto& link : scene.links) {
			if (!link.footnote || !valid_box(link.bounds)) continue;
			const auto fragment = local_fragment(link.href);
			if (!fragment) continue;
			const auto found = targets.find(*fragment);
			if (found == targets.end()) continue;
			values_.push_back({link.bounds.y, link.bounds.y + link.bounds.height,
				found->second, order++});
		}

		std::unordered_map<std::uint64_t, Target*> external_targets;
		external_targets.reserve(resolved_footnotes.size());
		for (const auto& resolved : resolved_footnotes) {
			if (!valid_box(resolved.reference) || resolved.reference.x < -.01f ||
				resolved.reference.y < -.01f ||
				resolved.reference.x + resolved.reference.width > scene.width + .01f ||
				resolved.reference.y + resolved.reference.height > scene.height + .01f ||
				resolved.source_scene == 0 ||
				resolved.source_scene > source_scenes.size() || !valid_box(resolved.source))
				throw std::invalid_argument("Invalid resolved cross-resource footnote");
			const auto& source_scene = source_scenes[resolved.source_scene - 1];
			if (resolved.source.x < -.01f || resolved.source.y < -.01f ||
				resolved.source.x + resolved.source.width > source_scene.width + .01f ||
				resolved.source.y + resolved.source.height > source_scene.height + .01f)
				throw std::invalid_argument("Cross-resource footnote is outside its source scene");
			const std::uint64_t key =
				(static_cast<std::uint64_t>(resolved.source_scene) << 32) |
				resolved.source_id;
			auto found = external_targets.find(key);
			if (found == external_targets.end()) {
				targets_.push_back({resolved.source_scene, resolved.source,
					&source_scene.fragmentation_breaks});
				found = external_targets.emplace(key, &targets_.back()).first;
			} else if (!(found->second->bounds == resolved.source)) {
				throw std::invalid_argument("Conflicting cross-resource footnote target");
			}
			values_.push_back({resolved.reference.y,
				resolved.reference.y + resolved.reference.height, found->second, order++});
		}
		std::stable_sort(values_.begin(), values_.end(), [](const auto& left, const auto& right) {
			if (left.reference_top != right.reference_top)
				return left.reference_top < right.reference_top;
			return left.order < right.order;
		});
		for (const auto& entry : values_)
			entry.target->first_reference = std::min(entry.target->first_reference, entry.reference_top);
	}

	struct Placement {
		std::vector<PageFootnote> values;
		float reserved_height = 0;
		State next_state;
		bool forced = false;
	};

	// Checkpoints use stable target ordinals in the validated input order.
	std::size_t ordinal(const Pending& note) const {
		return static_cast<std::size_t>(note.target - targets_.data());
	}
	Pending resume(std::size_t ordinal, float y, float top) const {
		if (ordinal >= targets_.size()) throw std::invalid_argument("Unknown footnote target");
		const auto& target = targets_[ordinal];
		if (target.first_reference >= top || !std::isfinite(y) ||
			y < target.bounds.y || y >= target.bounds.y + target.bounds.height)
			throw std::invalid_argument("Invalid footnote continuation");
		return {&target, y};
	}
	void commit(const Scene& scene, PageSlice& page, std::set<float>& promoted);
	bool valid_promotion(const Scene& scene, float end, float top);
	void find_terminal_notes(const Scene& scene, float extent);
	float body_end(const Scene& scene) const {
		return terminal_ ? scene.anchors[*terminal_].bounds.y : scene.height;
	}
	bool fits_with_calls(const Scene& scene, float top, float available) const {
		// The caller has already deducted repeated headers. If no call has
		// been passed, the whole suffix can stay in its original position.
		return terminal_ && top - .01f <= first_call_ && scene.height <= top + available;
	}

	[[nodiscard]] Placement at(const State& state, float top, float bottom,
		float available, float destination_bottom) const {
		Placement result;
		std::vector<Pending> work = state.pending;
		std::unordered_set<const Target*> seen;
		seen.reserve(work.size() + 8);
		for (const auto& pending : work) seen.insert(pending.target);

		auto current = std::lower_bound(values_.begin(), values_.end(), top - .01f,
			[](const Candidate& candidate, float value) {
				return candidate.reference_top < value;
			});
		for (; current != values_.end() && current->reference_top < bottom - .01f; ++current) {
			// A geometric cut through a terminal noteref must enqueue the
			// note once, on the page where its reference starts.
			if (current->reference_top < top - .01f ||
				(current->reference_bottom > bottom + .01f &&
					(!terminal_ || current->target->source_scene)) ||
				!seen.insert(current->target).second) continue;
			const auto& source = current->target->bounds;
			// A note already visible in the body must not be cloned over itself.
			if (current->target->source_scene == 0 &&
				source.y < bottom - .01f && source.y + source.height > top + .01f) continue;
			if (work.size() >= maximum_pending_notes)
				throw std::length_error("HTML pending footnote limit exceeded");
			work.push_back({current->target, source.y});
		}

		struct SourceSlice { Box box; std::uint32_t source_scene = 0; };
		std::vector<SourceSlice> sources;
		sources.reserve(std::min(work.size(), maximum_footnotes_per_page));
		for (std::size_t index = 0; index < work.size(); ++index) {
			const auto& pending = work[index];
			if (!pending.target) continue;
			const auto& target = pending.target->bounds;
			const float source_bottom = target.y + target.height;
			if (pending.source_top < target.y - .01f ||
				pending.source_top >= source_bottom - .01f) continue;

			// Never replay a continued slice over the same source material while
			// that material is already visible in the ordinary body fragment.
			if (pending.target->source_scene == 0 &&
				pending.source_top < bottom - .01f && source_bottom > top + .01f) {
				result.next_state.pending.insert(result.next_state.pending.end(),
					work.begin() + static_cast<std::ptrdiff_t>(index), work.end());
				break;
			}

			const float gap = sources.empty() ? first_footnote_gap : subsequent_footnote_gap;
			const float capacity = available - result.reserved_height - gap;
			if (!(capacity > .01f) || sources.size() == maximum_footnotes_per_page) {
				result.next_state.pending.insert(result.next_state.pending.end(),
					work.begin() + static_cast<std::ptrdiff_t>(index), work.end());
				break;
			}

			const float remaining = source_bottom - pending.source_top;
			float piece_bottom = source_bottom;
			bool forced_piece = false;
			if (remaining > capacity + .01f) {
				const float limit = pending.source_top + capacity;
				const float minimum_useful_cut = pending.source_top + capacity * .5f;
				const FragmentationBoundary* preferred = nullptr;
				const FragmentationBoundary* avoided = nullptr;
				const auto& breaks = *pending.target->breaks;
				for (auto boundary = std::upper_bound(breaks.begin(), breaks.end(),
						pending.source_top + .01f,
						[](float value, const FragmentationBoundary& candidate) {
							return value < candidate.y;
						});
					boundary != breaks.end() && boundary->y <= limit + .005f &&
						boundary->y < source_bottom - .01f; ++boundary) {
					if (boundary->y < minimum_useful_cut - .005f) continue;
					if (boundary->rule == FragmentationRule::Allow ||
						boundary->rule == FragmentationRule::Force) preferred = &*boundary;
					else if (boundary->rule == FragmentationRule::Avoid) avoided = &*boundary;
				}
				const auto* chosen = preferred ? preferred : avoided;
				if (chosen) piece_bottom = chosen->y;
				else {
					// The note contains an atomic region taller than its allowed page
					// area. Preserve every source pixel by clipping it across pages and
					// report the page as forced instead of silently dropping the note.
					piece_bottom = limit;
					forced_piece = true;
				}
			}
			if (!(piece_bottom > pending.source_top + .005f)) {
				result.next_state.pending.insert(result.next_state.pending.end(),
					work.begin() + static_cast<std::ptrdiff_t>(index), work.end());
				break;
			}

			const Box source{target.x, pending.source_top, target.width,
				piece_bottom - pending.source_top};
			result.reserved_height += gap + source.height;
			sources.push_back({source, pending.target->source_scene});
			result.forced = result.forced || forced_piece;
			if (piece_bottom < source_bottom - .01f) {
				result.next_state.pending.push_back({pending.target, piece_bottom});
				result.next_state.pending.insert(result.next_state.pending.end(),
					work.begin() + static_cast<std::ptrdiff_t>(index + 1), work.end());
				break;
			}
		}

		float cursor = destination_bottom - result.reserved_height;
		result.values.reserve(sources.size());
		for (const auto& source : sources) {
			cursor += result.values.empty() ? first_footnote_gap : subsequent_footnote_gap;
			result.values.push_back({source.box, cursor, source.source_scene});
			cursor += source.box.height;
		}
		return result;
	}

private:
	struct Candidate {
		float reference_top = 0;
		float reference_bottom = 0;
		Target* target = nullptr;
		std::size_t order = 0;
	};
	std::vector<Target> targets_;
	std::vector<Candidate> values_;
	struct Band {
		std::size_t anchor;
		std::size_t matched = 0;
		float first_reference = std::numeric_limits<float>::infinity();
		float last_reference = -1;
	};
	std::optional<std::map<float, Band>> bands_;
	std::optional<std::size_t> terminal_;
	float first_call_ = -1;
	const std::map<float, Band>& bands(const Scene& scene);
};

float validate_config(const PaginationConfig& config) {
	if (!std::isfinite(config.viewport_height) || config.viewport_height <= 0 ||
		!std::isfinite(config.inset_top) || config.inset_top < 0 ||
		!std::isfinite(config.inset_bottom) || config.inset_bottom < 0 ||
		!std::isfinite(config.minimum_fill_ratio) || config.minimum_fill_ratio < 0 ||
		config.minimum_fill_ratio > 1 || config.maximum_pages == 0 ||
		config.progression > PaginationConfig::Progression::RightToLeft ||
		config.first_page_side > PaginationConfig::PhysicalSide::Right ||
		config.opening_side > FragmentationPageSide::Verso)
		throw std::invalid_argument("Invalid HTML pagination configuration");
	const float extent = config.viewport_height - config.inset_top - config.inset_bottom;
	if (!(extent > 0) || !std::isfinite(extent))
		throw std::invalid_argument("HTML page content height is empty");
	return extent;
}

void validate_fragmentation_boundaries(float height,
	const std::vector<FragmentationBoundary>& breaks) {
	if (!std::isfinite(height) || height <= 0 ||
		breaks.size() < 2 || breaks.front().y != 0 ||
		std::abs(breaks.back().y - height) >= .01f ||
		!std::is_sorted(breaks.begin(), breaks.end(),
			[](const auto& left, const auto& right) { return left.y < right.y; }))
		throw std::invalid_argument("HTML scene has no valid fragmentation boundaries");
	for (std::size_t index = 0; index < breaks.size(); ++index) {
		const auto& value = breaks[index];
		if (!std::isfinite(value.y) || value.y < 0 || value.y > height ||
			value.rule > FragmentationRule::Prohibit ||
			value.page_side > FragmentationPageSide::Verso ||
			(value.rule != FragmentationRule::Force &&
				value.page_side != FragmentationPageSide::Any) ||
			(index && value.y - breaks[index - 1].y < .01f))
			throw std::invalid_argument("Invalid HTML fragmentation boundary");
	}
}

void validate_fragmentation_boundaries(const Scene& scene) {
	validate_fragmentation_boundaries(scene.height, scene.fragmentation_breaks);
}

float validate(const Scene& scene, const PaginationConfig& config,
	const std::vector<PageSourceScene>& source_scenes) {
	const float extent = validate_config(config);
	validate_fragmentation_boundaries(scene);
	if (source_scenes.size() > 4096)
		throw std::invalid_argument("HTML page source scene limit exceeded");
	for (std::size_t index = 0; index < source_scenes.size(); ++index) {
		const auto& source = source_scenes[index];
		if (source.id != index + 1 || !std::isfinite(source.width) || source.width <= 0 ||
			std::abs(source.width - scene.width) >= .01f)
			throw std::invalid_argument("Invalid HTML page source scene");
		validate_fragmentation_boundaries(source.height, source.fragmentation_breaks);
	}
	std::size_t continuation_count = 0;
	std::size_t edge_count = 0;
	for (std::size_t index = 0; index < scene.table_fragmentation_contexts.size(); ++index) {
		const auto& table = scene.table_fragmentation_contexts[index];
		const bool header_absent = table.header_top == 0 && table.header_bottom == 0;
		const bool footer_absent = table.footer_top == 0 && table.footer_bottom == 0;
		if (table.id != index + 1 || !std::isfinite(table.table_left) ||
			!std::isfinite(table.table_right) || table.table_right <= table.table_left ||
			!std::isfinite(table.table_top) ||
			!std::isfinite(table.table_bottom) || !std::isfinite(table.header_top) ||
			!std::isfinite(table.header_bottom) || !std::isfinite(table.footer_top) ||
			!std::isfinite(table.footer_bottom) || table.table_top < 0 ||
			table.table_bottom <= table.table_top || table.table_bottom > scene.height ||
			(!header_absent && (table.table_top > table.header_top ||
				table.header_top >= table.header_bottom ||
				table.header_bottom > table.table_bottom)) ||
			(!footer_absent && (table.footer_top <
					(header_absent ? table.table_top : table.header_bottom) ||
				table.footer_top >= table.footer_bottom ||
				table.footer_bottom > table.table_bottom)) ||
			table.continuation_boundaries.empty() ||
			!std::is_sorted(table.continuation_boundaries.begin(),
				table.continuation_boundaries.end()))
			throw std::invalid_argument("Invalid HTML table fragmentation context");
		if (table.continuation_boundaries.size() > 4096 ||
			continuation_count > 500000 || table.continuation_boundaries.size() >
				500000 - continuation_count)
			throw std::invalid_argument("HTML table continuation boundary limit exceeded");
		continuation_count += table.continuation_boundaries.size();
		const float continuation_start = header_absent ? table.table_top : table.header_bottom;
		const float continuation_end = footer_absent ? table.table_bottom : table.footer_top;
		for (std::size_t boundary_index = 0;
			boundary_index < table.continuation_boundaries.size(); ++boundary_index) {
			const auto value = table.continuation_boundaries[boundary_index];
			if (!std::isfinite(value) || value < continuation_start - .01f ||
				value >= continuation_end - .01f ||
				(boundary_index && value - table.continuation_boundaries[boundary_index - 1] < .01f))
				throw std::invalid_argument("Invalid HTML table continuation boundary");
			const auto found = std::lower_bound(scene.fragmentation_breaks.begin(),
				scene.fragmentation_breaks.end(), value - .01f,
				[](const FragmentationBoundary& boundary, float target) {
					return boundary.y < target;
				});
			if (found == scene.fragmentation_breaks.end() ||
				std::abs(found->y - value) >= .01f ||
				found->rule == FragmentationRule::Prohibit)
				throw std::invalid_argument("Table continuation is not a legal fragmentation boundary");
		}
		if (table.edges.size() > 4096 || edge_count > 500000 ||
			table.edges.size() > 500000 - edge_count)
			throw std::invalid_argument("HTML table fragment edge limit exceeded");
		edge_count += table.edges.size();
		for (std::size_t edge_index = 0; edge_index < table.edges.size(); ++edge_index) {
			const auto& edge = table.edges[edge_index];
			const auto matches = [&](float value) { return std::abs(value - edge.y) < .01f; };
			const bool eligible = matches(table.table_top) || matches(table.table_bottom) ||
				(!header_absent && (matches(table.header_top) || matches(table.header_bottom))) ||
				(!footer_absent && (matches(table.footer_top) || matches(table.footer_bottom))) ||
				std::any_of(table.continuation_boundaries.begin(),
					table.continuation_boundaries.end(), matches);
			if (!eligible || !std::isfinite(edge.y) || !std::isfinite(edge.ink.x) ||
				!std::isfinite(edge.ink.y) || !std::isfinite(edge.ink.width) ||
				!std::isfinite(edge.ink.height) || !(edge.ink.width > 0) ||
				!(edge.ink.height > 0) || edge.ink.y > edge.y + .01f ||
				edge.ink.y + edge.ink.height < edge.y - .01f ||
				(edge_index && edge.y - table.edges[edge_index - 1].y < .01f))
				throw std::invalid_argument("Invalid HTML table fragment edge");
		}
	}
	return extent;
}

std::vector<RepeatedTableHeader> repeated_headers_at(
	const Scene& scene, float top, const PaginationConfig& config, float extent) {
	std::vector<const TableFragmentationContext*> active;
	for (const auto& table : scene.table_fragmentation_contexts) {
		if (table.header_top == 0 && table.header_bottom == 0) continue;
		const auto found = std::lower_bound(table.continuation_boundaries.begin(),
			table.continuation_boundaries.end(), top - .01f);
		if (found != table.continuation_boundaries.end() && std::abs(*found - top) < .01f)
			active.push_back(&table);
	}
	std::sort(active.begin(), active.end(), [](const auto* left, const auto* right) {
		if (left->table_top != right->table_top) return left->table_top < right->table_top;
		if (left->table_bottom != right->table_bottom) return left->table_bottom > right->table_bottom;
		return left->id < right->id;
	});

	std::vector<RepeatedTableHeader> result;
	float repeated_height = 0;
	const float maximum_headers = extent * (1 - config.minimum_fill_ratio);
	for (const auto* table : active) {
		const float header_height = table->header_bottom - table->header_top;
		if (!(header_height > 0) || repeated_height + header_height > maximum_headers + .01f)
			continue;
		result.push_back({
			table->id,
			table->header_top,
			table->header_bottom,
			config.inset_top + repeated_height,
		});
		repeated_height += header_height;
	}
	return result;
}

std::vector<RepeatedTableFooter> repeated_footers_at(
	const Scene& scene, float bottom, const PaginationConfig& config,
	float extent, float repeated_header_height) {
	std::vector<const TableFragmentationContext*> active;
	for (const auto& table : scene.table_fragmentation_contexts) {
		if (table.footer_top == 0 && table.footer_bottom == 0) continue;
		const auto found = std::lower_bound(table.continuation_boundaries.begin(),
			table.continuation_boundaries.end(), bottom - .01f);
		if (found != table.continuation_boundaries.end() && std::abs(*found - bottom) < .01f)
			active.push_back(&table);
	}
	// Outer footer is bottommost. Allocate it first from the page bottom, then
	// stack any nested footer immediately above it.
	std::sort(active.begin(), active.end(), [](const auto* left, const auto* right) {
		if (left->table_top != right->table_top) return left->table_top < right->table_top;
		if (left->table_bottom != right->table_bottom) return left->table_bottom > right->table_bottom;
		return left->id < right->id;
	});

	std::vector<RepeatedTableFooter> result;
	float repeated_height = 0;
	const float maximum_decorations = extent * (1 - config.minimum_fill_ratio);
	for (const auto* table : active) {
		const float footer_height = table->footer_bottom - table->footer_top;
		if (!(footer_height > 0) || repeated_header_height + repeated_height + footer_height >
			maximum_decorations + .01f) continue;
		repeated_height += footer_height;
		result.push_back({
			table->id,
			table->footer_top,
			table->footer_bottom,
			config.viewport_height - config.inset_bottom - repeated_height,
		});
	}
	return result;
}

float repeated_height(const std::vector<RepeatedTableFooter>& footers) {
	float result = 0;
	for (const auto& footer : footers) result += footer.source_bottom - footer.source_top;
	return result;
}

struct PageDecorations {
	std::vector<RepeatedTableFooter> footers;
	std::vector<PageFootnote> footnotes;
	float reserved_height = 0;
	FootnoteIndex::State next_footnotes;
	bool forced_footnote = false;
};

PageDecorations page_decorations_at(const Scene& scene, const FootnoteIndex* footnote_index,
	const FootnoteIndex::State* footnote_state,
	float top, float bottom, const PaginationConfig& config, float full_extent,
	float repeated_header_height) {
	PageDecorations result;
	if (footnote_state) result.next_footnotes = *footnote_state;
	if (!(full_extent > 0)) return result;
	result.footers = repeated_footers_at(
		scene, bottom, config, full_extent, repeated_header_height);
	const float footer_height = repeated_height(result.footers);
	result.reserved_height = footer_height;
	if (!footnote_index || !footnote_state) return result;
	const float maximum_decorations = full_extent * (1 - config.minimum_fill_ratio);
	const float available = maximum_decorations - repeated_header_height - footer_height;
	const float page_bottom = config.viewport_height - config.inset_bottom;
	auto placement = footnote_index->at(
		*footnote_state, top, bottom, available, page_bottom);
	result.next_footnotes = std::move(placement.next_state);
	result.forced_footnote = placement.forced;
	if (!(placement.reserved_height > 0)) return result;
	// Footnotes own the physical page bottom. A repeated table footer remains
	// adjacent to the continued table body immediately above the note block.
	for (auto& footer : result.footers)
		footer.destination_top -= placement.reserved_height;
	result.reserved_height += placement.reserved_height;
	result.footnotes = std::move(placement.values);
	return result;
}

void discard_footnotes(PageDecorations& decorations,
	FootnoteIndex::State deferred_footnotes) {
	decorations.next_footnotes = std::move(deferred_footnotes);
	decorations.forced_footnote = false;
	if (decorations.footnotes.empty()) return;
	const float footer_height = repeated_height(decorations.footers);
	const float footnote_height = decorations.reserved_height - footer_height;
	for (auto& footer : decorations.footers) footer.destination_top += footnote_height;
	decorations.footnotes.clear();
	decorations.reserved_height = footer_height;
}

PageSlice next_slice(const Scene& scene, float top, const PaginationConfig& config,
	float extent, float full_extent,
	std::vector<RepeatedTableHeader> repeated_headers = {},
	const FootnoteIndex* footnote_index = nullptr,
	const FootnoteIndex::State* footnote_state = nullptr,
	FootnoteIndex::State* next_footnote_state = nullptr) {
	const float body_end = footnote_index && !footnote_index->fits_with_calls(scene, top, extent)
		? footnote_index->body_end(scene) : scene.height;
	const float target = std::min(body_end, top + extent);
	float bottom = target;
	bool forced = false;
	bool required = false;
	FragmentationPageSide next_page_side = FragmentationPageSide::Any;
	PageDecorations decorations;
	if (footnote_state) decorations.next_footnotes = *footnote_state;
	const auto deferred_footnotes = [&](float body_bottom) {
		if (!footnote_index || !footnote_state) return FootnoteIndex::State{};
		return footnote_index->at(*footnote_state, top, body_bottom, 0,
			config.viewport_height - config.inset_bottom).next_state;
	};
	float repeated_header_height = 0;
	for (const auto& header : repeated_headers)
		repeated_header_height += header.source_bottom - header.source_top;
	auto upper = std::upper_bound(scene.fragmentation_breaks.begin(),
		scene.fragmentation_breaks.end(), target + .005f,
		[](float value, const FragmentationBoundary& boundary) { return value < boundary.y; });
	// A forced author break wins even when it produces a short page. Choose
	// the earliest one in this fragmentainer, not the last one near target.
	// Only live stepping has a pixel-rounded origin. On a very short step
	// that tolerance can exceed the entire search window.
	const float origin = full_extent > 0 ? top : top + live_origin_epsilon;
	for (auto candidate = std::upper_bound(scene.fragmentation_breaks.begin(),
		upper, origin,
		[](float value, const FragmentationBoundary& boundary) { return value < boundary.y; });
		candidate != upper; ++candidate) {
		if (candidate->rule == FragmentationRule::Force) {
			bottom = candidate->y;
			required = true;
			next_page_side = candidate->page_side;
			auto candidate_decorations = page_decorations_at(scene, footnote_index,
				footnote_state,
				top, bottom, config, full_extent, repeated_header_height);
			if (bottom - top > extent - candidate_decorations.reserved_height + .005f)
				discard_footnotes(candidate_decorations, deferred_footnotes(bottom));
			if (bottom - top <= extent - candidate_decorations.reserved_height + .005f)
				decorations = std::move(candidate_decorations);
			break;
		}
	}
	bool select_boundary = target < body_end - .01f;
	if (!required && !select_boundary) {
		auto final_decorations = page_decorations_at(scene, footnote_index,
			footnote_state,
			top, target, config, full_extent, repeated_header_height);
		if (target - top <= extent - final_decorations.reserved_height + .005f)
			decorations = std::move(final_decorations);
		else select_boundary = true;
	}
	if (!required && select_boundary) {
		using Candidate = std::pair<const FragmentationBoundary*, PageDecorations>;
		std::optional<Candidate> preferred;
		std::optional<Candidate> avoided;
		std::optional<Candidate> protective;
		for (auto candidate = upper; candidate != scene.fragmentation_breaks.begin();) {
			--candidate;
			if (candidate->y <= top + .01f) break;
			if ((candidate->rule == FragmentationRule::Allow &&
				(!preferred || !protective)) ||
				(candidate->rule == FragmentationRule::Avoid && !avoided)) {
				auto candidate_decorations = page_decorations_at(scene, footnote_index,
					footnote_state,
					top, candidate->y, config, full_extent, repeated_header_height);
				const float body_extent = extent - candidate_decorations.reserved_height;
				if (body_extent > 0 && candidate->y - top <= body_extent + .005f) {
					const bool filled = candidate->y - top >=
						body_extent * config.minimum_fill_ratio;
					if (candidate->rule == FragmentationRule::Allow) {
						if (filled && !preferred)
							preferred = std::make_pair(&*candidate, candidate_decorations);
						else if (!filled && !protective)
							protective = std::make_pair(&*candidate,
								std::move(candidate_decorations));
					} else if (filled && !avoided) {
						avoided = std::make_pair(&*candidate,
							std::move(candidate_decorations));
					}
				}
			}
		}
		bool defer_atomic_region = false;
		if (!preferred && protective) {
			// If the target lies inside a protected run, or directly inside the
			// gap between two legal edges, and that complete region fits in a
			// fresh fragmentainer, accept a short current page and move it whole.
			// The direct-gap case covers atomic replaced elements and unbreakable
			// line/block boxes without adding media-specific scene metadata.
			// Avoid edges remain eligible when a protected run is oversized;
			// Prohibit edges never become legal and lead to explicit fallback.
			const auto* end = protective->first + 1;
			const auto* breaks_end = scene.fragmentation_breaks.data() +
				scene.fragmentation_breaks.size();
			while (end != breaks_end &&
				(end->rule == FragmentationRule::Avoid ||
					end->rule == FragmentationRule::Prohibit)) ++end;
			if (end != breaks_end) {
				// Live-origin stepping passes a zero full_extent to suppress
				// repeated table bands, not to erase the actual viewport size used
				// by keep-together/atomic fit decisions.
				float next_extent = full_extent > 0 ? full_extent : extent;
				if (full_extent > 0)
					for (const auto& header : repeated_headers_at(
						scene, protective->first->y, config, full_extent))
						next_extent -= header.source_bottom - header.source_top;
				defer_atomic_region = next_extent > 0 &&
					end->y - protective->first->y <= next_extent + .005f;
			}
		}
		auto* chosen = preferred ? &*preferred :
			defer_atomic_region ? &*protective : avoided ? &*avoided : nullptr;
		if (chosen) {
			bottom = chosen->first->y;
			decorations = std::move(chosen->second);
		}
		else {
			// A very early legal edge would produce a visibly short page and
			// could strand live page stepping on a quantized near-duplicate.
			// Preserve the requested window extent instead. `forced` truthfully
			// records that no sufficiently filled legal edge was available.
			bottom = target;
			forced = true;
			decorations.next_footnotes = deferred_footnotes(bottom);
		}
	}
	if (!(bottom > top) || !std::isfinite(bottom))
		throw std::runtime_error("HTML pagination made no progress");
	forced = forced || decorations.forced_footnote;
	if (next_footnote_state)
		*next_footnote_state = std::move(decorations.next_footnotes);
	return {top, bottom, forced, required, std::move(repeated_headers),
		std::move(decorations.footers), std::move(decorations.footnotes),
		next_page_side, false};
}

PaginationConfig::PhysicalSide physical_side_at(std::size_t page_index,
	PaginationConfig::PhysicalSide first) {
	if ((page_index & 1U) == 0) return first;
	return first == PaginationConfig::PhysicalSide::Left
		? PaginationConfig::PhysicalSide::Right : PaginationConfig::PhysicalSide::Left;
}

std::optional<PaginationConfig::PhysicalSide> required_physical_side(
	FragmentationPageSide requirement, PaginationConfig::Progression progression) {
	using Physical = PaginationConfig::PhysicalSide;
	switch (requirement) {
	case FragmentationPageSide::Any: return std::nullopt;
	case FragmentationPageSide::Left: return Physical::Left;
	case FragmentationPageSide::Right: return Physical::Right;
	case FragmentationPageSide::Recto:
		return progression == PaginationConfig::Progression::LeftToRight
			? Physical::Right : Physical::Left;
	case FragmentationPageSide::Verso:
		return progression == PaginationConfig::Progression::LeftToRight
			? Physical::Left : Physical::Right;
	}
	throw std::invalid_argument("Invalid HTML page-side requirement");
}

// A separate stream of notes can outlive the body, or leave a final sheet
// containing only short notes already shown in earlier page footers.
// Waiting until all slices are emitted to hide their originals would either
// duplicate paint or invalidate an earlier page.
// Detach only a verified terminal group. Check actual ink and the decoded
// note text, allowing ordinary whitespace collapsing between paragraphs.
void FootnoteIndex::find_terminal_notes(const Scene& scene, float extent) {
	if (scene.commands.empty()) return;
	bool oversized = false;
	float last_reference = -1;
	for (const auto& ref : values_) {
		if (ref.target->source_scene) continue;
		oversized |= ref.target->bounds.height > extent;
		last_reference = ref.reference_top; // sorted by source position
	}
	if (last_reference < 0) return;
	struct Note { std::size_t anchor; std::size_t matched = 0; bool referenced = false; };
	std::map<float, Note> ordered;
	for (std::size_t i = 0; i < scene.anchors.size(); ++i) {
		const auto& a = scene.anchors[i];
		if (!a.footnote) continue;
		const auto& b = a.bounds;
		if (a.id.starts_with(inline_footnote_id_prefix) || a.footnote_text.empty() || b.height <= .01f ||
			!valid_box(b) || b.x < 0 || b.x + b.width > scene.width + .01f ||
			b.y <= .01f || b.y + b.height > scene.height + .01f ||
			!ordered.emplace(b.y, Note{i}).second) return;
	}
	if (ordered.empty()) return;
	const float start = ordered.begin()->first;
	// Adjacent short bands ending exactly at the document edge already
	// have a committed-page path below. A trailing gap breaks that test,
	// and a distant group may occupy a page of its own.
	const auto& last = scene.anchors[ordered.rbegin()->second.anchor].bounds;
	if (!oversized && last.y + last.height >= scene.height - .01f &&
		start <= last_reference + extent + .01f) return;
	const auto edge = std::lower_bound(scene.fragmentation_breaks.begin(),
		scene.fragmentation_breaks.end(), start,
		[](const auto& point, float y) { return point.y < y; });
	if (edge == scene.fragmentation_breaks.end() || edge->y != start ||
		edge->rule == FragmentationRule::Prohibit ||
		std::any_of(edge, scene.fragmentation_breaks.end(),
			[](const auto& point) { return point.rule == FragmentationRule::Force; })) return;
	for (const auto& ref : values_) {
		if (ref.reference_bottom > start || ref.reference_top < 0) return;
		if (ref.target->source_scene) continue;
		auto it = ordered.find(ref.target->bounds.y);
		if (it == ordered.end() || it->second.referenced) return;
		it->second.referenced = true;
	}
	for (const auto& media : scene.media_regions)
		if (media.bounds.y + media.bounds.height > start) return;
	for (const auto& region : scene.horizontal_scroll_regions)
		if (region.viewport.y + region.viewport.height > start) return;
	for (const auto& table : scene.table_fragmentation_contexts)
		if (table.table_bottom > start) return;

	const auto space = [](char c) {
		return c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == '\f';
	};
	for (const auto& command : scene.commands) {
		const auto& box = command.box;
		if (command.viewport_fixed) return;
		if (box.y + box.height <= start) continue;
		if (!valid_box(box) || command.scroll_region ||
			(command.kind != CommandKind::Text && command.kind != CommandKind::TextDecoration)) return;
		auto it = ordered.upper_bound(box.y);
		if (it == ordered.begin()) return;
		auto& note = std::prev(it)->second;
		const auto& anchor = scene.anchors[note.anchor];
		const auto& band = anchor.bounds;
		if (box.y + box.height > band.y + band.height + .01f ||
			box.x < band.x - .01f || box.x + box.width > band.x + band.width + .01f) return;
		if (command.kind == CommandKind::TextDecoration) continue;
		const auto& text = anchor.footnote_text;
		for (const char c : command.text) {
			if (space(c)) continue;
			while (note.matched < text.size() && space(text[note.matched])) ++note.matched;
			if (note.matched == text.size() || text[note.matched++] != c) return;
		}
	}
	float previous_end = 0;
	for (const auto& [top, note] : ordered) {
		const auto& a = scene.anchors[note.anchor];
		if (!note.referenced || !note.matched || top < previous_end ||
			a.footnote_text.find_first_not_of(" \t\r\n\f", note.matched) != std::string::npos)
			return;
		previous_end = top + a.bounds.height;
	}
	terminal_ = ordered.begin()->second.anchor;
	// External targets can still reserve space when all local calls and
	// notes fit together. Keep the established detached path in that case.
	if (values_.size() == ordered.size()) first_call_ = values_.front().reference_top;
}

// A body clip can give up a strip only if an earlier page painted precisely
// that strip. Keep a partial note, a note sharing its row or a note spanning
// body pages in normal flow. Never change the break chosen by next_slice.
bool whole_note_tail(const Scene& scene, const ElementAnchor& anchor,
		float top, float bottom) {
	const auto& box = anchor.bounds;
	if (!anchor.footnote || anchor.id.starts_with(inline_footnote_id_prefix) ||
		!valid_box(box) || box.x != 0 || box.width != scene.width ||
		box.y <= top + .01f || box.y >= bottom || box.y + box.height != bottom) return false;
	const auto edge = std::lower_bound(scene.fragmentation_breaks.begin(),
		scene.fragmentation_breaks.end(), box.y,
		[](const auto& boundary, float y) { return boundary.y < y; });
	return edge != scene.fragmentation_breaks.end() && edge->y == box.y &&
		edge->rule != FragmentationRule::Prohibit;
}

// Build this scene index only for books which actually promote full-width
// local notes. It describes safe source bands, never candidate or future pages.
const std::map<float, FootnoteIndex::Band>& FootnoteIndex::bands(const Scene& scene) {
	if (bands_) return *bands_;
	// Reject overlapping local notes, including unreferenced targets. The
	// remaining disjoint bands can be checked in a single pass over paint.
	std::vector<std::size_t> notes;
	for (std::size_t i = 0; i < scene.anchors.size(); ++i)
		if (scene.anchors[i].footnote && valid_box(scene.anchors[i].bounds))
			notes.push_back(i);
	std::sort(notes.begin(), notes.end(), [&](auto left, auto right) {
		return scene.anchors[left].bounds.y < scene.anchors[right].bounds.y;
	});
	std::map<float, Band> bands;
	float previous_bottom = 0;
	for (std::size_t i = 0; i < notes.size(); ++i) {
		const auto& box = scene.anchors[notes[i]].bounds;
		const float end = box.y + box.height;
		if (box.y >= previous_bottom && box.x == 0 && box.width == scene.width &&
			(i + 1 == notes.size() || scene.anchors[notes[i + 1]].bounds.y >= end) &&
			whole_note_tail(scene, scene.anchors[notes[i]], 0, end))
			bands.emplace(end, Band{notes[i]});
		previous_bottom = std::max(previous_bottom, end);
	}
	// A second reference on the source page relies on the in-flow note. It
	// did not reserve another copy in the footer.
	for (const auto& reference : values_) {
		if (reference.target->source_scene) continue;
		const auto& box = reference.target->bounds;
		const auto it = bands.find(box.y + box.height);
		if (it != bands.end()) {
			it->second.first_reference = reference.target->first_reference;
			it->second.last_reference = reference.reference_top;
		}
	}
	const auto keep_body = [&](float top, float bottom) {
		auto it = bands.upper_bound(top);
		while (it != bands.end() && scene.anchors[it->second.anchor].bounds.y < bottom)
			it = bands.erase(it);
	};
	for (const auto& media : scene.media_regions)
		keep_body(media.bounds.y, media.bounds.y + media.bounds.height);
	for (const auto& region : scene.horizontal_scroll_regions)
		keep_body(region.viewport.y, region.viewport.y + region.viewport.height);
	for (const auto& table : scene.table_fragmentation_contexts)
		keep_body(table.table_top, table.table_bottom);
	// The anchor box alone cannot establish ownership of overlapping floats,
	// negative margins or positioned content. Accept plain, isolated text
	// when paint is available. Retain ambiguous or decorated bands intact.
	for (const auto& command : scene.commands) {
		if (bands.empty()) break;
		const auto& box = command.box;
		if (command.viewport_fixed) {
			bands.clear();
			break;
		}
		if (!valid_box(box)) continue;
		auto it = bands.upper_bound(box.y);
		while (it != bands.end()) {
			auto& band = it->second;
			const auto& anchor = scene.anchors[band.anchor];
			if (anchor.bounds.y >= box.y + box.height) break;
			if (command.kind != CommandKind::Text || command.scroll_region ||
				box.y < anchor.bounds.y || box.y + box.height > it->first ||
				!std::string_view(anchor.footnote_text).substr(band.matched).starts_with(command.text)) {
				it = bands.erase(it);
				continue;
			}
			band.matched += command.text.size();
			++it;
		}
	}
	if (!scene.commands.empty())
		std::erase_if(bands, [&](const auto& entry) {
			const auto& band = entry.second;
			return band.matched != scene.anchors[band.anchor].footnote_text.size();
		});
	return bands_.emplace(std::move(bands));
}

bool FootnoteIndex::valid_promotion(const Scene& scene, float end, float top) {
	if (terminal_ || !std::isfinite(end) || end <= top || end > scene.height + .01f) return false;
	const auto& index = bands(scene);
	const auto it = index.find(end);
	return it != index.end() && it->second.first_reference < top &&
		scene.anchors[it->second.anchor].bounds.y >= top;
}

void FootnoteIndex::commit(const Scene& scene, PageSlice& page, std::set<float>& promoted) {
	if (terminal_) {
		if (page.source_bottom < scene.height && page.source_bottom >= body_end(scene) - .01f) {
			page.terminal_footnotes = terminal_;
			page.source_bottom = scene.height;
		}
		return;
	}
	// Only actual, committed rectangles can cancel later body paint. Never
	// infer promotion from a reference, speculative break or partial slice.
	std::set<float> additions;
	for (const auto& note : page.footnotes) {
		const auto& box = note.source;
		if (note.source_scene || box.y < page.source_bottom ||
			box.x != 0 || box.width != scene.width) continue;
		const float end = box.y + box.height;
		const auto& index = bands(scene);
		const auto it = index.find(end);
		if (it != index.end() && scene.anchors[it->second.anchor].bounds == box &&
			!promoted.contains(end)) additions.insert(end);
	}

	float end = page.source_bottom;
	while (promoted.contains(end)) {
		const auto& band = bands(scene).at(end);
		const auto& anchor = scene.anchors[band.anchor];
		if (band.last_reference >= page.source_top - .01f ||
			!whole_note_tail(scene, anchor, page.source_top, end)) break;
		page.promoted_footnote_tail.push_back(band.anchor);
		end = anchor.bounds.y;
	}

	// Forget bands as soon as any part belongs to an emitted body page.
	// Allocate and check all changes before touching continuation state.
	auto expire = promoted.upper_bound(page.source_bottom);
	if (expire != promoted.end() &&
		scene.anchors[bands(scene).at(*expire).anchor].bounds.y < page.source_bottom)
		++expire;
	if (promoted.size() + additions.size() > maximum_promoted_notes &&
		static_cast<std::size_t>(std::distance(expire, promoted.end())) +
		additions.size() > maximum_promoted_notes)
		throw std::length_error("HTML promoted footnote limit exceeded");
	promoted.erase(promoted.begin(), expire);
	promoted.merge(additions);
}

using detail::Fingerprint;
using detail::CheckpointWriter;
using detail::CheckpointReader;
using detail::checksum;

// Identify the document and all inputs to break selection and promotion.
// This runs once on a cursor's first checkpoint/restore, never on next().
std::uint64_t pagination_identity(const Scene& scene, const PaginationConfig& config,
		const std::vector<PageSourceScene>& sources,
		const std::vector<ResolvedPageFootnote>& resolved) {
	Fingerprint h;
	h.number(config.viewport_height); h.number(config.inset_top); h.number(config.inset_bottom);
	h.number(config.minimum_fill_ratio); h.integer(config.maximum_pages);
	h.byte(static_cast<std::uint8_t>(config.progression));
	h.byte(static_cast<std::uint8_t>(config.first_page_side));
	if (config.opening_side != FragmentationPageSide::Any)
		h.byte(static_cast<std::uint8_t>(config.opening_side));
	h.number(scene.width); h.number(scene.height); h.boundaries(scene.fragmentation_breaks);
	h.integer(scene.table_fragmentation_contexts.size());
	for (const auto& table : scene.table_fragmentation_contexts) {
		h.integer(table.id);
		h.number(table.table_left); h.number(table.table_right);
		h.number(table.table_top); h.number(table.table_bottom);
		h.number(table.header_top); h.number(table.header_bottom);
		h.number(table.footer_top); h.number(table.footer_bottom);
		h.integer(table.continuation_boundaries.size());
		for (float y : table.continuation_boundaries) h.number(y);
		h.integer(table.edges.size());
		for (const auto& edge : table.edges) { h.number(edge.y); h.box(edge.ink); }
	}
	h.integer(scene.text_nodes.size());
	for (const auto& node : scene.text_nodes) {
		h.integer(node.id); h.text(node.text);
		h.integer(node.html_source_begin); h.integer(node.html_source_end);
	}
	h.integer(scene.commands.size());
	for (const auto& command : scene.commands) {
		h.byte(static_cast<std::uint8_t>(command.kind)); h.box(command.box);
		h.byte(static_cast<std::uint8_t>(command.text_axis));
        if (command.text_axis == TextAxis::VerticalCombined || command.text_axis == TextAxis::MathStretch)
            h.number(command.text_scale_x);
		h.byte(command.viewport_fixed); h.integer(command.scroll_region); h.text(command.text);
		h.integer(command.text_node); h.integer(command.source_begin); h.integer(command.source_end);
	}
	h.byte(scene.footnotes_in_flow);
	h.integer(scene.anchors.size());
	for (const auto& anchor : scene.anchors) {
		h.text(anchor.id); h.box(anchor.bounds); h.byte(anchor.footnote); h.text(anchor.footnote_text);
	}
	h.integer(scene.links.size());
	for (const auto& link : scene.links) {
		h.text(link.href); h.box(link.bounds); h.byte(link.footnote); h.integer(link.scroll_region);
	}
	h.integer(scene.horizontal_scroll_regions.size());
	for (const auto& region : scene.horizontal_scroll_regions) h.box(region.viewport);
	h.integer(scene.media_regions.size());
	for (const auto& media : scene.media_regions) { h.text(media.source); h.box(media.bounds); }
	h.integer(scene.svgs.size());
	for (const auto& svg : scene.svgs) { h.text(svg.key); h.text(svg.source); h.text(svg.base); }
	h.integer(sources.size());
	for (const auto& source : sources) {
		h.integer(source.id); h.number(source.width); h.number(source.height);
		h.boundaries(source.fragmentation_breaks);
	}
	h.integer(resolved.size());
	for (const auto& note : resolved) {
		h.box(note.reference); h.integer(note.source_scene); h.integer(note.source_id); h.box(note.source);
	}
	return h.value;
}

constexpr std::uint32_t cursor_magic = 0x01475042; // BPG, version 1
constexpr std::size_t checkpoint_bytes = 44;
constexpr std::size_t maximum_checkpoint_bytes =
	checkpoint_bytes + maximum_pending_notes * 8 + maximum_promoted_notes * 4;

} // namespace

struct PaginationCursor::Impl {
	const Scene& scene;
	PaginationConfig config;
	float extent;
	std::vector<PageSourceScene> sources;
	std::vector<ResolvedPageFootnote> resolved;
	FootnoteIndex notes;
	mutable std::optional<std::uint64_t> fingerprint;

	struct State {
		float top = 0;
		std::size_t emitted = 0;
		bool blank = false;
		FootnoteIndex::State footnotes;
		std::set<float> promoted;
	} state;

	Impl(const Scene& input, const PaginationConfig& options,
			const std::vector<PageSourceScene>& external,
			const std::vector<ResolvedPageFootnote>& references)
		: scene(input), config(options), extent(validate(input, options, external)),
		  sources(external), resolved(references), notes(scene, sources, resolved) {
		notes.find_terminal_notes(input, extent);
		state.blank = needs_blank(scene.fragmentation_breaks.front().page_side, 0);
	}

	bool needs_blank(FragmentationPageSide side, std::size_t page) const {
		if (!page && config.opening_side != FragmentationPageSide::Any) side = config.opening_side;
		const auto required = required_physical_side(side, config.progression);
		return required && physical_side_at(page, config.first_page_side) != *required;
	}

	std::uint64_t identity() const {
		if (!fingerprint) fingerprint = pagination_identity(scene, config, sources, resolved);
		return *fingerprint;
	}
};

PaginationCursor::PaginationCursor(const Scene& scene, const PaginationConfig& config,
		const std::vector<PageSourceScene>& source_scenes,
		const std::vector<ResolvedPageFootnote>& resolved_footnotes)
	: impl_(std::make_unique<Impl>(scene, config, source_scenes, resolved_footnotes)) {}

PaginationCursor::~PaginationCursor() = default;
PaginationCursor::PaginationCursor(PaginationCursor&&) noexcept = default;
PaginationCursor& PaginationCursor::operator=(PaginationCursor&&) noexcept = default;

std::size_t PaginationCursor::pages_emitted() const noexcept {
	return impl_->state.emitted;
}

bool PaginationCursor::done() const noexcept {
	const auto& state = impl_->state;
	return !state.blank && state.top >= impl_->scene.height - .01f && state.footnotes.pending.empty();
}

std::optional<PageSlice> PaginationCursor::next() {
	if (done()) return std::nullopt;
	auto& [top, emitted, blank, footnotes, promoted] = impl_->state;
	const auto& scene = impl_->scene;
	const auto& config = impl_->config;
	const float extent = impl_->extent;
	if (emitted >= config.maximum_pages)
		throw std::length_error("HTML page map exceeds configured limit");
	if (blank) {
		blank = false;
		++emitted;
		return PageSlice{top, top, false, false, {}, {}, {}, FragmentationPageSide::Any, true};
	}

	PageSlice page;
	FootnoteIndex::State next_notes;
	if (top < scene.height - .01f) {
		auto headers = repeated_headers_at(scene, top, config, extent);
		float height = 0;
		for (const auto& header : headers) height += header.source_bottom - header.source_top;
		page = next_slice(scene, top, config, extent - height, extent, std::move(headers),
			&impl_->notes, &footnotes, &next_notes);
		impl_->notes.commit(scene, page, promoted);
	} else {
		// The source is exhausted. Pending notes still own real tail sheets.
		auto placement = impl_->notes.at(footnotes, scene.height,
			scene.height, extent, config.viewport_height - config.inset_bottom);
		if (placement.values.empty())
			throw std::runtime_error("HTML footnote continuation made no progress");
		page.source_top = page.source_bottom = scene.height;
		page.forced = placement.forced;
		page.footnotes = std::move(placement.values);
		next_notes = std::move(placement.next_state);
	}
	top = page.source_bottom;
	footnotes = std::move(next_notes);
	++emitted;
	blank = top < scene.height - .01f && impl_->needs_blank(page.next_page_side, emitted);
	return page;
}

std::vector<std::uint8_t> PaginationCursor::checkpoint() const {
	const auto& state = impl_->state;
	CheckpointWriter writer;
	writer.data.reserve(checkpoint_bytes + 8 * state.footnotes.pending.size() + 4 * state.promoted.size());
	writer.word(cursor_magic);
	writer.wide(impl_->identity());
	writer.wide(state.emitted);
	writer.number(state.top);
	writer.word(state.blank);
	writer.word(static_cast<std::uint32_t>(state.footnotes.pending.size()));
	writer.word(static_cast<std::uint32_t>(state.promoted.size()));
	for (const auto& note : state.footnotes.pending) {
		const auto ordinal = impl_->notes.ordinal(note);
		if (ordinal > std::numeric_limits<std::uint32_t>::max())
			throw std::length_error("Footnote ordinal exceeds checkpoint format");
		writer.word(static_cast<std::uint32_t>(ordinal));
		writer.number(note.source_top);
	}
	for (const auto end : state.promoted) writer.number(end);
	writer.wide(checksum(writer.data));
	return std::move(writer.data);
}

void PaginationCursor::restore(std::span<const std::uint8_t> checkpoint) {
	if (checkpoint.size() < checkpoint_bytes || checkpoint.size() > maximum_checkpoint_bytes)
		throw std::invalid_argument("Invalid pagination checkpoint size");
	CheckpointReader reader{checkpoint.first(checkpoint.size() - 8)};
	if (checksum(reader.data) != CheckpointReader{checkpoint.last(8)}.wide() ||
		reader.word() != cursor_magic || reader.wide() != impl_->identity())
		throw std::invalid_argument("Corrupt or mismatched pagination checkpoint");

	Impl::State restored;
	const auto emitted = reader.wide();
	const float top = reader.number();
	const auto blank = reader.word();
	const auto pending = reader.word();
	const auto promoted = reader.word();
	const auto& scene = impl_->scene;
	if (emitted > impl_->config.maximum_pages || !std::isfinite(top) || top < 0 ||
		(top >= impl_->notes.body_end(scene) && top < scene.height) ||
		top > scene.height || blank > 1 || pending > maximum_pending_notes ||
		promoted > maximum_promoted_notes || reader.data.size() != 8 * pending + 4 * promoted)
		throw std::invalid_argument("Invalid pagination checkpoint fields");
	restored.top = top;
	restored.emitted = static_cast<std::size_t>(emitted);
	restored.blank = blank != 0;
	const bool leading_blank = impl_->needs_blank(scene.fragmentation_breaks.front().page_side, 0);
	if (top == 0) {
		if (pending || promoted || emitted > std::size_t(leading_blank) ||
			restored.blank != (leading_blank && !emitted))
			throw std::invalid_argument("Invalid initial pagination checkpoint");
	} else {
		if (emitted <= std::size_t(leading_blank))
			throw std::invalid_argument("Invalid pagination checkpoint page count");
		// A blank advances the physical page count without consuming source.
		// Recompute both states so a missing or repeated blank is rejected.
		const auto edge = std::lower_bound(scene.fragmentation_breaks.begin(),
			scene.fragmentation_breaks.end(), top,
			[](const auto& point, float y) { return point.y < y; });
		const bool expected_blank = top < scene.height - .01f &&
			edge != scene.fragmentation_breaks.end() && edge->y == top &&
			edge->rule == FragmentationRule::Force && impl_->needs_blank(edge->page_side, restored.emitted);
		if (restored.blank != expected_blank)
			throw std::invalid_argument("Invalid pagination checkpoint parity");
	}
	std::unordered_set<std::uint32_t> seen;
	for (std::size_t i = 0; i < pending; ++i) {
		const auto ordinal = reader.word();
		if (!seen.insert(ordinal).second) throw std::invalid_argument("Duplicate pending footnote");
		restored.footnotes.pending.push_back(impl_->notes.resume(ordinal, reader.number(), top));
	}
	for (std::size_t i = 0; i < promoted; ++i) {
		const float end = reader.number();
		if (!impl_->notes.valid_promotion(scene, end, top) || !restored.promoted.insert(end).second)
			throw std::invalid_argument("Invalid promoted footnote");
	}
	impl_->state = std::move(restored);
}

std::vector<PageSlice> paginate_continuous_scene(
		const Scene& scene, const PaginationConfig& config,
		const std::vector<PageSourceScene>& source_scenes,
		const std::vector<ResolvedPageFootnote>& resolved_footnotes) {
	PaginationCursor cursor(scene, config, source_scenes, resolved_footnotes);
	std::vector<PageSlice> pages;
	while (auto page = cursor.next()) pages.push_back(std::move(*page));
	return pages;
}

PageComposition compose_page(
		const Scene& scene, const PageSlice& page, const PaginationConfig& config,
		const std::vector<PageSourceScene>& source_scenes) {
	if (!std::isfinite(config.viewport_height) || config.viewport_height <= 0 ||
		!std::isfinite(config.inset_top) || config.inset_top < 0 ||
		!std::isfinite(config.inset_bottom) || config.inset_bottom < 0)
		throw std::invalid_argument("Invalid HTML page composition configuration");
	const float extent = config.viewport_height - config.inset_top - config.inset_bottom;
	if (!(extent > 0) || !std::isfinite(extent) ||
		!std::isfinite(scene.width) || scene.width <= 0 ||
		!std::isfinite(scene.height) || scene.height <= 0 ||
		!std::isfinite(page.source_top) || !std::isfinite(page.source_bottom) ||
		page.source_top < 0 || page.source_bottom < page.source_top ||
		(page.source_bottom == page.source_top &&
			(!page.blank &&
				(page.footnotes.empty() || std::abs(page.source_top - scene.height) >= .01f))) ||
		(page.blank && (page.source_bottom != page.source_top ||
			!page.repeated_table_headers.empty() || !page.repeated_table_footers.empty() ||
			!page.footnotes.empty() || !page.promoted_footnote_tail.empty() || page.terminal_footnotes)) ||
		page.source_bottom > scene.height + .01f)
		throw std::invalid_argument("Invalid HTML page slice");

	const auto table_for = [&](std::uint32_t id) -> const TableFragmentationContext& {
		if (!id || id > scene.table_fragmentation_contexts.size() ||
			scene.table_fragmentation_contexts[id - 1].id != id)
			throw std::invalid_argument("Page fragment refers to an unknown table");
		const auto& table = scene.table_fragmentation_contexts[id - 1];
		if (!std::isfinite(table.table_left) || !std::isfinite(table.table_right) ||
			table.table_right <= table.table_left || !std::isfinite(table.header_top) ||
			!std::isfinite(table.header_bottom) || !std::isfinite(table.footer_top) ||
			!std::isfinite(table.footer_bottom))
			throw std::invalid_argument("Page fragment refers to invalid table geometry");
		return table;
	};
	for (std::size_t index = 0; index < source_scenes.size(); ++index) {
		const auto& source = source_scenes[index];
		if (source.id != index + 1 || !std::isfinite(source.width) || source.width <= 0 ||
			!std::isfinite(source.height) || source.height <= 0 ||
			std::abs(source.width - scene.width) >= .01f)
			throw std::invalid_argument("Invalid HTML page source scene");
	}
	const auto source_scene_for = [&](std::uint32_t id) -> std::pair<float, float> {
		if (id == 0) return {scene.width, scene.height};
		if (id > source_scenes.size() || source_scenes[id - 1].id != id)
			throw std::invalid_argument("Page footnote refers to an unknown source scene");
		return {source_scenes[id - 1].width, source_scenes[id - 1].height};
	};
	const auto near = [](float left, float right) {
		return std::abs(left - right) < .01f;
	};

	PageComposition result{
		.width = scene.width,
		.height = config.viewport_height,
		.content_clip = {0, config.inset_top, scene.width, extent},
		.fragments = {},
	};
	if (page.blank) return result;
	result.fragments.reserve(1 + page.repeated_table_headers.size() * 3 +
		page.repeated_table_footers.size() * 3 +
		page.footnotes.size() +
		scene.table_fragmentation_contexts.size() * 2);

	float body_top = config.inset_top;
	std::unordered_set<std::uint32_t> header_ids;
	std::vector<PagePaintFragment> headers;
	headers.reserve(page.repeated_table_headers.size());
	for (const auto& header : page.repeated_table_headers) {
		const auto& table = table_for(header.table_id);
		const float height = header.source_bottom - header.source_top;
		if (!header_ids.insert(header.table_id).second || !(height > 0) ||
			!near(header.source_top, table.header_top) ||
			!near(header.source_bottom, table.header_bottom) ||
			!near(header.destination_top, body_top))
			throw std::invalid_argument("Invalid repeated table header fragment");
		headers.push_back({
			PageFragmentKind::RepeatedTableHeader,
			header.table_id,
			0,
			{table.table_left, header.source_top,
				table.table_right - table.table_left, height},
			{table.table_left, header.destination_top,
				table.table_right - table.table_left, height},
			0,
		});
		body_top += height;
	}

	float body_bottom_limit = config.viewport_height - config.inset_bottom;
	std::unordered_set<std::uint32_t> footer_ids;
	std::vector<PagePaintFragment> footers;
	footers.reserve(page.repeated_table_footers.size());
	for (const auto& footer : page.repeated_table_footers) {
		const auto& table = table_for(footer.table_id);
		const float height = footer.source_bottom - footer.source_top;
		if (!footer_ids.insert(footer.table_id).second || !(height > 0) ||
			!near(footer.source_top, table.footer_top) ||
			!near(footer.source_bottom, table.footer_bottom) ||
			!std::isfinite(footer.destination_top) ||
			footer.destination_top < config.inset_top - .01f ||
			footer.destination_top + height >
				config.viewport_height - config.inset_bottom + .01f)
			throw std::invalid_argument("Invalid repeated table footer fragment");
		for (const auto& other : footers) {
			const float other_bottom = other.destination.y + other.destination.height;
			const float footer_bottom = footer.destination_top + height;
			if (footer.destination_top < other_bottom - .01f &&
				footer_bottom > other.destination.y + .01f)
				throw std::invalid_argument("Overlapping repeated table footer fragments");
		}
		footers.push_back({
			PageFragmentKind::RepeatedTableFooter,
			footer.table_id,
			0,
			{table.table_left, footer.source_top,
				table.table_right - table.table_left, height},
			{table.table_left, footer.destination_top,
				table.table_right - table.table_left, height},
			0,
		});
		body_bottom_limit = std::min(body_bottom_limit, footer.destination_top);
	}

	std::vector<PagePaintFragment> footnotes;
	footnotes.reserve(page.footnotes.size());
	for (const auto& footnote : page.footnotes) {
		const auto& source = footnote.source;
		const auto [source_width, source_height] = source_scene_for(footnote.source_scene);
		if (!valid_box(source) || source.x < -.01f || source.y < -.01f ||
			source.x + source.width > source_width + .01f ||
			source.y + source.height > source_height + .01f ||
			!std::isfinite(footnote.destination_top) ||
			footnote.destination_top < config.inset_top - .01f ||
			footnote.destination_top + source.height >
				config.viewport_height - config.inset_bottom + .01f)
			throw std::invalid_argument("Invalid page footnote fragment");
		const Box destination{source.x, footnote.destination_top,
			source.width, source.height};
		for (const auto& other : footnotes)
			if (destination.y < other.destination.y + other.destination.height - .01f &&
				destination.y + destination.height > other.destination.y + .01f)
				throw std::invalid_argument("Overlapping page footnote fragments");
		for (const auto& footer : footers)
			if (destination.y < footer.destination.y + footer.destination.height - .01f &&
				destination.y + destination.height > footer.destination.y + .01f)
				throw std::invalid_argument("Page footnote overlaps a repeated table footer");
		footnotes.push_back({PageFragmentKind::Footnote, 0, 0, source, destination,
			footnote.source_scene});
		body_bottom_limit = std::min(body_bottom_limit, destination.y);
	}

	float body_end = page.source_bottom;
	if (page.terminal_footnotes) {
		const auto index = *page.terminal_footnotes;
		if (index >= scene.anchors.size() || body_end != scene.height ||
			!page.promoted_footnote_tail.empty() || !scene.anchors[index].footnote ||
			!valid_box(scene.anchors[index].bounds) ||
			scene.anchors[index].bounds.y <= page.source_top ||
			scene.anchors[index].bounds.y >= body_end)
			throw std::invalid_argument("Invalid terminal footnote region");
		body_end = scene.anchors[index].bounds.y;
	}
	const float body_height = body_end - page.source_top;
	if (body_top + body_height > body_bottom_limit + .01f)
		throw std::invalid_argument("HTML page body overlaps repeated table bands");
	float paint_bottom = body_end;
	for (const auto index : page.promoted_footnote_tail) {
		if (index >= scene.anchors.size() ||
			!whole_note_tail(scene, scene.anchors[index], page.source_top, paint_bottom))
			throw std::invalid_argument("Invalid promoted footnote tail");
		paint_bottom = scene.anchors[index].bounds.y;
	}
	const float paint_height = paint_bottom - page.source_top;
	if (paint_height > .01f)
		result.fragments.push_back({
			PageFragmentKind::Body,
			0,
			0,
			{0, page.source_top, scene.width, paint_height},
			{0, body_top, scene.width, paint_height},
			0,
		});
	const auto append_edge = [&](const TableFragmentationContext& table,
		float source_y, float destination_y) {
		const auto found = std::lower_bound(table.edges.begin(), table.edges.end(),
			source_y - .01f,
			[](const TableFragmentationContext::Edge& edge, float value) {
				return edge.y < value;
			});
		if (found == table.edges.end() || !near(found->y, source_y)) return;
		for (const auto& fragment : result.fragments)
			if (fragment.kind == PageFragmentKind::TableFragmentEdge &&
				fragment.table_id == table.id && near(fragment.source_edge_y, found->y) &&
				near(fragment.destination.y - fragment.source.y,
					destination_y - found->y)) return;
		result.fragments.push_back({
			PageFragmentKind::TableFragmentEdge,
			table.id,
			found->y,
			found->ink,
			{found->ink.x, destination_y + found->ink.y - found->y,
				found->ink.width, found->ink.height},
			0,
		});
	};
	// If a repeated band exists, its own resolved boundary is authoritative.
	// Otherwise repair only a real collapsed-grid edge present at the body cut.
	for (const auto& table : scene.table_fragmentation_contexts) {
		const auto starts_here = std::any_of(table.continuation_boundaries.begin(),
			table.continuation_boundaries.end(), [&](float value) {
				return near(value, page.source_top);
			});
		if (starts_here && !header_ids.contains(table.id))
			append_edge(table, page.source_top, body_top);
		const auto ends_here = std::any_of(table.continuation_boundaries.begin(),
			table.continuation_boundaries.end(), [&](float value) {
				return near(value, body_end);
			});
		if (ends_here && !footer_ids.contains(table.id))
			append_edge(table, body_end, body_top + body_height);
	}
	for (const auto& header : headers) {
		result.fragments.push_back(header);
		const auto& table = table_for(header.table_id);
		append_edge(table, table.header_top, header.destination.y);
		append_edge(table, table.header_bottom,
			header.destination.y + header.destination.height);
	}
	for (const auto& footer : footers) {
		result.fragments.push_back(footer);
		const auto& table = table_for(footer.table_id);
		append_edge(table, table.footer_top, footer.destination.y);
		append_edge(table, table.footer_bottom,
			footer.destination.y + footer.destination.height);
	}
	for (const auto& footnote : footnotes) result.fragments.push_back(footnote);
	return result;
}

ContinuousPageStepIndex::ContinuousPageStepIndex(const Scene& scene) {
	validate_fragmentation_boundaries(scene);
	scene_.width = scene.width;
	scene_.height = scene.height;
	scene_.fragmentation_breaks = scene.fragmentation_breaks;
}

float ContinuousPageStepIndex::step(float current_top,
	PageStepDirection direction, const PaginationConfig& config) const {
	const float extent = validate_config(config);
	if (!std::isfinite(current_top) || current_top < 0 || current_top > scene_.height ||
		(direction != PageStepDirection::Backward && direction != PageStepDirection::Forward))
		throw std::invalid_argument("Invalid continuous page-step request");
	if (direction == PageStepDirection::Forward) {
		if (current_top >= scene_.height - .01f) return scene_.height;
		// Hybrid continuous navigation does not paint repeated table bands, so
		// it must not reserve their height. Only the explicit page map does.
		return next_slice(scene_, current_top, config, extent, 0).source_bottom;
	}
	if (current_top <= .01f) return 0;
	const float target = std::max(0.f, current_top - extent);
	auto begin = std::lower_bound(scene_.fragmentation_breaks.begin(),
		scene_.fragmentation_breaks.end(), target - .005f,
		[](const FragmentationBoundary& boundary, float value) { return boundary.y < value; });
	// Restrict the search to [begin, end) even if a subpixel viewport puts
	// the rounded live origin before the nominal target.
	auto end = std::lower_bound(begin,
		scene_.fragmentation_breaks.end(), current_top - live_origin_epsilon,
		[](const FragmentationBoundary& boundary, float value) { return boundary.y < value; });
	// The last required boundary before the current viewport is the start of the
	// immediately preceding author-defined page segment.
	for (auto candidate = end; candidate != begin;) {
		--candidate;
		if (candidate->rule == FragmentationRule::Force) return candidate->y;
	}
	const float minimum = extent * config.minimum_fill_ratio;
	const FragmentationBoundary* preferred = nullptr;
	const FragmentationBoundary* avoided = nullptr;
	for (auto candidate = begin; candidate != end; ++candidate) {
		if (!preferred && candidate->rule == FragmentationRule::Allow &&
			current_top - candidate->y >= minimum) preferred = &*candidate;
		if (!avoided && candidate->rule == FragmentationRule::Avoid &&
			current_top - candidate->y >= minimum) avoided = &*candidate;
	}
	if (preferred) return preferred->y;
	// If the nominal backward target falls inside a fitting atomic/protected
	// region, land on its leading edge instead of entering the middle of an
	// image or unbreakable box. Only do this after failing to find an ordinary
	// sufficiently-filled edge in the requested window; normal text line grids
	// must retain their nearest useful backward step rather than over-scrolling.
	auto after_target = std::lower_bound(scene_.fragmentation_breaks.begin(),
		scene_.fragmentation_breaks.end(), target - .005f,
		[](const FragmentationBoundary& boundary, float value) {
			return boundary.y < value;
		});
	if (after_target != scene_.fragmentation_breaks.begin() &&
		(after_target == scene_.fragmentation_breaks.end() ||
			after_target->y > target + .005f)) {
		auto origin = after_target;
		--origin;
		while (origin != scene_.fragmentation_breaks.begin() &&
			(origin->rule == FragmentationRule::Avoid ||
				origin->rule == FragmentationRule::Prohibit)) --origin;
		auto region_end = origin + 1;
		while (region_end != scene_.fragmentation_breaks.end() &&
			(region_end->rule == FragmentationRule::Avoid ||
				region_end->rule == FragmentationRule::Prohibit)) ++region_end;
		if (region_end != scene_.fragmentation_breaks.end() &&
			origin->rule != FragmentationRule::Prohibit &&
			origin->y < target - .005f && region_end->y > target + .005f &&
			region_end->y - origin->y <= extent + .005f)
			return origin->y;
	}
	if (avoided) return avoided->y;
	// Mirroring the forward selector, do not create a very short backward
	// step merely because a legal edge exists near the current origin.
	return target;
}

float step_continuous_scene(const Scene& scene, float current_top,
	PageStepDirection direction, const PaginationConfig& config) {
	return ContinuousPageStepIndex(scene).step(current_top, direction, config);
}

} // namespace bookcore::html
