#include "render_inline_context.h"
#include "document.h"
#include "iterators.h"
#include "types.h"
#include "document_container.h"
#include "el_text.h"

namespace
{
	std::uint32_t utf8_codepoint_at(const litehtml::string& text, std::size_t offset)
	{
		if (offset >= text.size()) return 0;
		const auto first = static_cast<unsigned char>(text[offset]);
		if (first < 0x80) return first;
		int count = (first & 0xE0) == 0xC0 ? 2 : (first & 0xF0) == 0xE0 ? 3 : 4;
		std::uint32_t value = first & (count == 2 ? 0x1F : count == 3 ? 0x0F : 0x07);
		for (int i = 1; i < count && offset + i < text.size(); ++i)
			value = (value << 6) | (static_cast<unsigned char>(text[offset + i]) & 0x3F);
		return value;
	}

	std::size_t utf8_previous(const litehtml::string& text, std::size_t offset)
	{
		if (offset == 0) return 0;
		--offset;
		while (offset > 0 && (static_cast<unsigned char>(text[offset]) & 0xC0) == 0x80) --offset;
		return offset;
	}

	bool is_cjk_word(std::uint32_t value)
	{
		return (value >= 0x2E80 && value <= 0xA4CF) ||
			(value >= 0xAC00 && value <= 0xD7AF) ||
			(value >= 0xF900 && value <= 0xFAFF) ||
			(value >= 0xFE30 && value <= 0xFE4F) ||
			(value >= 0xFF66 && value <= 0xFF9F) ||
			(value >= 0x20000 && value <= 0x323AF);
	}

	bool cjk_boundary(const litehtml::string& text, std::size_t offset)
	{
		return offset > 0 && offset < text.size() &&
			is_cjk_word(utf8_codepoint_at(text, utf8_previous(text, offset))) &&
			is_cjk_word(utf8_codepoint_at(text, offset));
	}

	bool is_cjk_justification_unit(std::uint32_t value)
	{
		return is_cjk_word(value) || (value >= 0x3000 && value <= 0x303f) ||
			(value >= 0xfe30 && value <= 0xfe4f) ||
			(value >= 0xff00 && value <= 0xffef) ||
			value == 0x00b7 || value == 0x2025 || value == 0x2026 ||
			value == 0x2018 || value == 0x2019 || value == 0x201c || value == 0x201d;
	}

	bool cjk_justification_boundary(const litehtml::string& text, std::size_t offset)
	{
		if (offset == 0 || offset >= text.size()) return false;
		const auto before = utf8_codepoint_at(text, utf8_previous(text, offset));
		const auto after = utf8_codepoint_at(text, offset);
		const auto text_unit = [](std::uint32_t value) {
			return value > 0x20 && value != 0xfffc;
		};
		return text_unit(before) && text_unit(after) &&
			(is_cjk_justification_unit(before) || is_cjk_justification_unit(after));
	}

	bool relocated_cjk_closing_boundary(const litehtml::string& text, std::size_t offset)
	{
		if (offset == 0 || offset >= text.size()) return false;
		const auto before = utf8_codepoint_at(text, utf8_previous(text, offset));
		const auto after = utf8_codepoint_at(text, offset);
		const bool closing = after == 0x2019 || after == 0x201d || after == 0x232a ||
			after == 0x3001 || after == 0x3002 || (after >= 0x3009 && after <= 0x301f) ||
			(after >= 0xfe36 && after <= 0xfe48 && (after & 1) == 0) ||
			after == 0xff01 || after == 0xff09 || after == 0xff0c || after == 0xff0e ||
			after == 0xff1a || after == 0xff1b || after == 0xff1f ||
			after == 0xff3d || after == 0xff5d;
		return closing && before > 0x20 && before != 0xfffc &&
			!is_cjk_justification_unit(before);
	}

	const char* bidi_control_start(litehtml::unicode_bidi bidi, litehtml::css_direction direction)
	{
		switch (bidi)
		{
		case litehtml::unicode_bidi_embed: return direction == litehtml::direction_rtl ? "\xE2\x80\xAB" : "\xE2\x80\xAA";
		case litehtml::unicode_bidi_isolate: return direction == litehtml::direction_rtl ? "\xE2\x81\xA7" : "\xE2\x81\xA6";
		case litehtml::unicode_bidi_override: return direction == litehtml::direction_rtl ? "\xE2\x80\xAE" : "\xE2\x80\xAD";
		case litehtml::unicode_bidi_isolate_override: return direction == litehtml::direction_rtl ? "\xE2\x81\xA8\xE2\x80\xAE" : "\xE2\x81\xA8\xE2\x80\xAD";
		case litehtml::unicode_bidi_plaintext: return "\xE2\x81\xA8";
		default: return "";
		}
	}

	const char* bidi_control_end(litehtml::unicode_bidi bidi)
	{
		switch (bidi)
		{
		case litehtml::unicode_bidi_embed:
		case litehtml::unicode_bidi_override: return "\xE2\x80\xAC";
		case litehtml::unicode_bidi_isolate:
		case litehtml::unicode_bidi_plaintext: return "\xE2\x81\xA9";
		case litehtml::unicode_bidi_isolate_override: return "\xE2\x80\xAC\xE2\x81\xA9";
		default: return "";
		}
	}

	bool transparent_shaping_boundary_node(const litehtml::element::ptr& node)
	{
		if (!node) return true;
		const auto& css = node->css();
		const auto& margin = css.get_margins();
		const auto& padding = css.get_padding();
		return css.get_vertical_align() == litehtml::va_baseline &&
			css.get_vertical_align_shift() == 0 &&
			css.get_unicode_bidi() == litehtml::unicode_bidi_normal &&
			margin.left.val() == 0 && margin.right.val() == 0 &&
			padding.left.val() == 0 && padding.right.val() == 0 &&
			!css.get_borders().is_visible();
	}

	bool transparent_shaping_boundary(const std::shared_ptr<litehtml::el_text>& before,
		const std::shared_ptr<litehtml::el_text>& after)
	{
		if (!before || !after || before->painted_text().empty() || after->painted_text().empty() ||
			before->language() != after->language() ||
			before->css().get_font() != after->css().get_font() ||
			before->css().get_direction() != after->css().get_direction()) return false;
		std::vector<litehtml::element::ptr> left;
		for (auto node = before->parent(); node; node = node->parent()) left.push_back(node);
		auto common = after->parent();
		while (common && std::none_of(left.begin(), left.end(), [&](const auto& node) {
			return node.get() == common.get();
		})) common = common->parent();
		if (!common) return false;
		for (auto node = before->parent(); node && node.get() != common.get(); node = node->parent())
			if (!transparent_shaping_boundary_node(node)) return false;
		for (auto node = after->parent(); node && node.get() != common.get(); node = node->parent())
			if (!transparent_shaping_boundary_node(node)) return false;
		return true;
	}

	litehtml::element::ptr shaping_bidi_scope(const std::shared_ptr<litehtml::el_text>& text)
	{
		for (auto node = text ? text->parent() : nullptr; node; node = node->parent())
			if (node->css().get_unicode_bidi() != litehtml::unicode_bidi_normal) return node;
		return {};
	}

	std::size_t context_suffix_begin(const litehtml::string& text, std::size_t end)
	{
		constexpr std::size_t limit = 128;
		auto begin = end > limit ? end - limit : 0;
		while (begin < end && (static_cast<unsigned char>(text[begin]) & 0xc0) == 0x80) ++begin;
		return begin;
	}

	std::size_t context_prefix_end(const litehtml::string& text, std::size_t begin)
	{
		constexpr std::size_t limit = 128;
		auto end = std::min(text.size(), begin + limit);
		while (end < text.size() && end > begin &&
			(static_cast<unsigned char>(text[end]) & 0xc0) == 0x80) --end;
		return end;
	}
}

litehtml::rendered_width litehtml::render_item_inline_context::_render_content(
	pixel_t /*x*/, pixel_t /*y*/, bool /*second_pass*/, const containing_block_context& self_size,
	formatting_context* fmt_ctx)
{
	auto container = src_el()->get_document()->container();
	text_language_scope paragraph_language(container, src_el()->language());
    m_line_boxes.clear();
	m_vertical_shift = 0;
	m_rendered_width.reset();

	white_space ws			= src_el()->css().get_white_space();
	bool		skip_spaces = false;
	if(ws == white_space_normal || ws == white_space_nowrap || ws == white_space_pre_line)
    {
        skip_spaces = true;
    }

    bool was_space = false;

    go_inside_inline go_inside_inlines_selector;
    inline_selector select_inlines;
    elements_iterator inlines_iter(true, &go_inside_inlines_selector, &select_inlines);

    // BookCore: evaluate Unicode opportunities over the logical text across
    // adjacent spans/links, without rewriting the DOM or losing author styles.
	m_inline_item_metadata.clear();
    string logical_text;
	string bidi_source;
	m_bidi_tokens.clear();
    bool previous_space = false;
	struct logical_inline_start
	{
		render_item* item;
		size_t text_offset;
		size_t metadata_index;
	};
    std::vector<logical_inline_start> starts;
    std::vector<std::size_t> shaping_segments; // aligned with starts; linear traversal, no per-node lookup
    std::size_t shaping_segment = 0;
    std::size_t bidi_content_count = 0;
    std::vector<std::size_t> bidi_inline_content_counts;
    inlines_iter.process(shared_from_this(), [&](const std::shared_ptr<render_item>& el, iterator_item_type type)
    {
		const auto metadata_index = m_inline_item_metadata.size();
		m_inline_item_metadata.emplace_back();
		if (auto text = std::dynamic_pointer_cast<el_text>(el->src_el()))
			text->set_conditional_hyphen_visible(false);
		const auto bidi_begin = static_cast<std::uint32_t>(bidi_source.size());
		if (type == iterator_item_type_start_parent)
		{
            if (!transparent_shaping_boundary_node(el->src_el())) ++shaping_segment;
			bidi_source += bidi_control_start(el->css().get_unicode_bidi(), el->css().get_direction());
            bidi_inline_content_counts.push_back(bidi_content_count);
			m_bidi_tokens.emplace_back(bidi_begin, static_cast<std::uint32_t>(bidi_source.size()));
			return;
		}
		if (type == iterator_item_type_end_parent)
		{
            if (!transparent_shaping_boundary_node(el->src_el())) ++shaping_segment;
            // Empty in-flow content can include display:none or empty nested
            // children. Scope controls alone are not content. Anchor the edge
            // geometry in the bidi analysis without inventing selectable text.
            if (bidi_inline_content_counts.back() == bidi_content_count && el->content_offset_width() != 0) {
                bidi_source += "\xEF\xBF\xBC";
                ++bidi_content_count;
            }
            bidi_inline_content_counts.pop_back();
			bidi_source += bidi_control_end(el->css().get_unicode_bidi());
			m_bidi_tokens.emplace_back(bidi_begin, static_cast<std::uint32_t>(bidi_source.size()));
			return;
		}
		if (el->src_el()->is_float() || el->src_el()->css().get_display() == display_none)
		{
			m_bidi_tokens.emplace_back(bidi_begin, bidi_begin);
			return;
		}
		starts.push_back({el.get(), logical_text.size(), metadata_index});
		shaping_segments.push_back(shaping_segment);
		const bool collapsed = skip_spaces && el->src_el()->is_white_space() && previous_space;
		m_inline_item_metadata[metadata_index].collapsed_space = collapsed;
        if (skip_spaces && el->src_el()->is_white_space())
        {
            previous_space = true;
        }
        else previous_space = el->src_el()->is_break();
        if (el->src_el()->is_break()) logical_text += '\n';
        else if (el->src_el()->is_white_space()) logical_text += ' ';
        else if (el->src_el()->css().get_display() == display_inline_text) el->src_el()->get_text(logical_text);
        else if (!el->append_line_break_text(logical_text))
            logical_text += "\xEF\xBF\xBC"; // U+FFFC replaced inline object.
		if (!collapsed)
		{
            const auto content_begin = bidi_source.size();
			if (el->src_el()->is_break()) bidi_source += '\n';
			else if (el->src_el()->is_white_space()) bidi_source += ' ';
			else if (el->src_el()->css().get_display() == display_inline_text) el->src_el()->get_text(bidi_source);
			else if (!el->append_line_break_text(bidi_source)) bidi_source += "\xEF\xBF\xBC";
            if (bidi_source.size() != content_begin) ++bidi_content_count;
		}
		m_bidi_tokens.emplace_back(bidi_begin, static_cast<std::uint32_t>(bidi_source.size()));
    });
	// CSS Text shaping ignores paint-only inline boundaries. Give every text
	// fragment bounded logical context while retaining independent boxes/colors.
	// Font, direction, inline spacing, vertical-align and bidi isolation changes
	// end a run; atomic/replaced items already appear as non-text entries here.
	// document::prepare_text_layout covers sibling text nodes only. Carry the
	// same punctuation spacing across transparent span/link boundaries before
	// shaping requests their widths; never cross atomic or decorated inline boxes.
	for (std::size_t i = 1; i < starts.size(); ++i)
	{
		auto before = std::dynamic_pointer_cast<el_text>(starts[i - 1].item->src_el());
		auto after = std::dynamic_pointer_cast<el_text>(starts[i].item->src_el());
		if (!before || !after || before->parent() == after->parent() ||
			before->is_space() || after->is_space() ||
			shaping_segments[i - 1] != shaping_segments[i] ||
			!transparent_shaping_boundary(before, after)) continue;
		before->set_spacing_after(after->layout_text());
		after->set_spacing_before(before->layout_text());
	}
	for (const auto& entry : starts)
		if (auto text = std::dynamic_pointer_cast<el_text>(entry.item->src_el()))
			text->set_shape_context(string{}, string{});
	for (std::size_t run_begin = 0; run_begin < starts.size();)
	{
		auto first = std::dynamic_pointer_cast<el_text>(starts[run_begin].item->src_el());
		if (!first) { ++run_begin; continue; }
		auto run_end = run_begin + 1;
		auto previous = first;
		while (run_end < starts.size())
		{
			auto next = std::dynamic_pointer_cast<el_text>(starts[run_end].item->src_el());
			if (shaping_segments[run_end - 1] != shaping_segments[run_end] ||
                !transparent_shaping_boundary(previous, next)) break;
			previous = std::move(next);
			++run_end;
		}
		if (run_end - run_begin > 1)
		{
			string combined;
			std::vector<std::size_t> offsets;
			const auto bidi_scope = shaping_bidi_scope(first);
			const string bidi_prefix = bidi_scope ? bidi_control_start(
				bidi_scope->css().get_unicode_bidi(), bidi_scope->css().get_direction()) : "";
			const string bidi_suffix = bidi_scope ?
				bidi_control_end(bidi_scope->css().get_unicode_bidi()) : "";
			for (auto i = run_begin; i < run_end; ++i)
			{
				offsets.push_back(combined.size());
				auto text = std::dynamic_pointer_cast<el_text>(starts[i].item->src_el());
				combined += text->painted_text();
			}
			offsets.push_back(combined.size());
			// Shape ordinary reader paragraphs as one context. Every generated
			// grapheme then projects from the same HarfBuzz result instead of
			// reshaping overlapping 128-byte windows. Keep the bounded sliding
			// window for unusually long runs so hostile markup cannot create
			// quadratic retained strings on the split text nodes.
			constexpr std::size_t shared_context_limit = 512;
			const bool shared_context = combined.size() <= shared_context_limit;
			std::shared_ptr<const string> shared_source;
			if (shared_context)
				shared_source = std::make_shared<const string>(
					bidi_prefix + combined + bidi_suffix);
			for (auto i = run_begin; i < run_end; ++i)
			{
				const auto local = i - run_begin;
				const auto begin = offsets[local];
				const auto end = offsets[local + 1];
				auto text = std::dynamic_pointer_cast<el_text>(starts[i].item->src_el());
				if (shared_source)
				{
					const auto adjusted_begin = bidi_prefix.size() + begin;
					const auto adjusted_end = bidi_prefix.size() + end;
					text->set_shape_context(shared_source,
						static_cast<std::uint32_t>(adjusted_begin),
						static_cast<std::uint32_t>(adjusted_end));
					continue;
				}
				const auto suffix_begin = shared_context ? 0 : context_suffix_begin(combined, begin);
				const auto prefix_end = shared_context ? combined.size() : context_prefix_end(combined, end);
				text->set_shape_context(
					bidi_prefix + combined.substr(suffix_begin, begin - suffix_begin),
					combined.substr(end, prefix_end - end) + bidi_suffix);
			}
		}
		run_begin = run_end;
	}
	m_bidi_paragraph = container->prepare_bidi_paragraph(bidi_source, css().get_direction());
    const auto opportunities = container->line_breaks(logical_text);
    const auto break_all_opportunities = container->break_all_line_breaks(logical_text);
	const auto line_breaks_for = [&](line_break mode) {
		return container->line_breaks(logical_text, mode);
	};
	std::vector<unsigned char> loose_opportunities;
	std::vector<unsigned char> normal_opportunities;
	std::vector<unsigned char> strict_opportunities;
	std::vector<unsigned char> anywhere_opportunities;
	std::vector<unsigned char> automatic_hyphen_opportunities;
	for (const auto& entry : starts)
	{
		const auto line_mode = entry.item->src_el()->css().get_line_break();
		switch (line_mode)
		{
		case line_break_loose:
			if (loose_opportunities.empty()) loose_opportunities = line_breaks_for(line_break_loose);
			break;
		case line_break_normal:
			if (normal_opportunities.empty()) normal_opportunities = line_breaks_for(line_break_normal);
			break;
		case line_break_strict:
			if (strict_opportunities.empty()) strict_opportunities = line_breaks_for(line_break_strict);
			break;
		case line_break_anywhere:
			if (anywhere_opportunities.empty()) anywhere_opportunities = line_breaks_for(line_break_anywhere);
			break;
		default: break;
		}
		// break-all may add letter-unit boundaries, but it must not reopen a
		// punctuation boundary forbidden by line-break. Keep the more permissive
		// modes available to distinguish those two cases below.
		if (entry.item->src_el()->css().get_word_break() == word_break_break_all)
		{
			if ((line_mode == line_break_normal || line_mode == line_break_strict) &&
				loose_opportunities.empty())
				loose_opportunities = line_breaks_for(line_break_loose);
			if (line_mode == line_break_strict && normal_opportunities.empty())
				normal_opportunities = line_breaks_for(line_break_normal);
		}
	}
	// Evaluate whole words across paint-only markup in the same language.
	// Never carry an automatic break across a change of language or policy.
	for (std::size_t first = 0; first < starts.size(); )
	{
		const auto& node = starts[first].item->src_el();
		if (node->css().get_hyphens() != hyphens_auto) { ++first; continue; }
		std::size_t last = first + 1;
		while (last < starts.size())
		{
			const auto& next = starts[last].item->src_el();
			if (next->css().get_hyphens() != hyphens_auto || next->language() != node->language()) break;
			++last;
		}
		const auto begin = starts[first].text_offset;
		const auto end = last == starts.size() ? logical_text.size() : starts[last].text_offset;
		text_language_scope run_language(container, node->language());
		if (begin == 0 && end == logical_text.size())
			automatic_hyphen_opportunities = container->automatic_hyphen_breaks(logical_text);
		else if (end > begin)
		{
			const auto breaks = container->automatic_hyphen_breaks(logical_text.substr(begin, end - begin));
			if (breaks.size() == end - begin)
			{
				if (automatic_hyphen_opportunities.empty())
					automatic_hyphen_opportunities.resize(logical_text.size());
				std::copy(breaks.begin(), breaks.end() - 1, automatic_hyphen_opportunities.begin() + begin);
			}
		}
		first = last;
	}
    if (opportunities.size() == logical_text.size())
    {
		element* previous_nowrap_owner = nullptr;
		render_item* previous_entry = nullptr;
		std::size_t previous_metadata_index = 0;
		int relocated_justification = 0;
		for (const auto& entry : starts)
		{
			auto& metadata = m_inline_item_metadata[entry.metadata_index];
			auto mode = entry.item->src_el()->css().get_word_break();
			auto line_mode = entry.item->src_el()->css().get_line_break();
			auto wrap = entry.item->src_el()->css().get_overflow_wrap();
			const bool normal_break = entry.text_offset == 0 || opportunities[entry.text_offset - 1] != 0;
			const auto* tailored = line_mode == line_break_loose ? &loose_opportunities :
				line_mode == line_break_normal ? &normal_opportunities :
				line_mode == line_break_strict ? &strict_opportunities :
				line_mode == line_break_anywhere ? &anywhere_opportunities : &opportunities;
			bool can_break = entry.text_offset == 0 ||
				(tailored->size() == logical_text.size() && (*tailored)[entry.text_offset - 1] != 0);
			if (entry.text_offset > 0 && mode == word_break_break_all &&
				line_mode != line_break_anywhere &&
				break_all_opportunities.size() == logical_text.size())
			{
				const bool permissive_break =
					(loose_opportunities.size() == logical_text.size() &&
					 loose_opportunities[entry.text_offset - 1] != 0) ||
					(line_mode == line_break_strict && normal_opportunities.size() == logical_text.size() &&
					 normal_opportunities[entry.text_offset - 1] != 0);
				const bool strictness_prohibits = !can_break && permissive_break;
				if (!strictness_prohibits)
					can_break = break_all_opportunities[entry.text_offset - 1] != 0;
			}
			if (line_mode == line_break_anywhere) can_break = entry.text_offset > 0;
			if (line_mode != line_break_anywhere && mode == word_break_keep_all && can_break &&
				cjk_boundary(logical_text, entry.text_offset))
				can_break = false;
			const auto previous_text = previous_entry ?
				std::dynamic_pointer_cast<el_text>(previous_entry->src_el()) : nullptr;
			const bool conditional_hyphen = previous_text &&
				previous_text->has_conditional_hyphen();
			const auto hyphen_policy = previous_entry
				? previous_entry->src_el()->css().get_hyphens() : hyphens_manual;
			const bool automatic_hyphen = previous_text && hyphen_policy == hyphens_auto &&
				entry.text_offset > 0 && automatic_hyphen_opportunities.size() == logical_text.size() &&
				automatic_hyphen_opportunities[entry.text_offset - 1] != 0;
			if (conditional_hyphen)
			{
				if (hyphen_policy == hyphens_none) can_break = false;
				else can_break = entry.text_offset > 0;
			}
			else if (automatic_hyphen) can_break = true;
			metadata.break_before = can_break;
			const int carried_justification = relocated_justification;
			relocated_justification = 0;
			int justify_weight = normal_break ||
				(mode == word_break_break_all && cjk_justification_boundary(logical_text, entry.text_offset));
			if (mode == word_break_break_all &&
				relocated_cjk_closing_boundary(logical_text, entry.text_offset))
			{
				justify_weight = 0;
				relocated_justification = 1;
			}
			metadata.justify_weight_before = justify_weight + carried_justification;
			const auto white = entry.item->src_el()->css().get_white_space();
			const bool soft_wrap = white != white_space_nowrap && white != white_space_pre;
			const bool emergency = mode == word_break_break_word || wrap != overflow_wrap_normal;
			metadata.emergency_break_before = soft_wrap && emergency && entry.text_offset > 0 &&
				break_all_opportunities.size() == logical_text.size() &&
				break_all_opportunities[entry.text_offset - 1] != 0;
            element* owner = nullptr;
            for (auto el = entry.item->src_el(); el; el = el->parent())
            {
                const auto space = el->css().get_white_space();
                if (space != white_space_nowrap && space != white_space_pre) break;
                owner = el.get();
            }
            if (owner && owner == previous_nowrap_owner) metadata.break_before = false;
            previous_nowrap_owner = owner;
			metadata.conditional_hyphen_before = metadata.break_before
				? (conditional_hyphen && hyphen_policy != hyphens_none ? 1 : automatic_hyphen ? 2 : 0)
				: 0;
			if (previous_entry && metadata.conditional_hyphen_before != 0)
			{
				const bool automatic = metadata.conditional_hyphen_before == 2;
				m_inline_item_metadata[previous_metadata_index].conditional_hyphen_after_width =
					previous_text->conditional_hyphen_delta(automatic);
			}
			previous_entry = entry.item;
			previous_metadata_index = entry.metadata_index;
        }
        // Font metrics are already computed. Reserve the whole text group
        // before placing its first fragment beside a float or near a line end.
        pixel_t group_width = 0;
		pixel_t group_line_end_trim = 0;
        bool group_has_emergency_break = false;
		bool has_following_line_content = false;
        for (auto it = starts.rbegin(); it != starts.rend(); ++it)
        {
			auto& metadata = m_inline_item_metadata[it->metadata_index];
            auto el = it->item->src_el();
            if (el->is_break() || !el->is_inline())
            {
                group_width = 0;
				group_line_end_trim = 0;
                group_has_emergency_break = false;
				has_following_line_content = false;
                continue;
            }
			if (metadata.emergency_break_before)
                group_has_emergency_break = true;
            pixel_t item_width = 0;
            if (el->css().get_display() == display_inline_text)
            {
                size dimensions;
                el->get_content_size(dimensions, self_size.render_width);
                item_width = dimensions.width;
				string item_text;
				el->get_text(item_text);
				// Only reserve a conditional soft-line trim if there is content
				// to wrap before the next forced boundary. finish() deliberately
				// does not apply that trim at a paragraph end or <br>; accepting
				// it there would leave the final line wider than its container.
				// Collapsed trailing whitespace/empty inline markers do not turn
				// a forced end into a soft continuation.
				text_language_scope item_language(container, el->language());
				const auto trimmed = has_following_line_content
					? container->text_line_end_trim(item_text, el->css().get_font(), item_width)
					: item_width;
				metadata.line_end_trim = std::max(pixel_t(0), item_width - trimmed);
            }
            else
            {
				// An atomic inline can be wrapped onto the following line. Its
				// presence still matters when it needs no no-break reservation.
				has_following_line_content = true;
                // Ruby can be part of the same Unicode word/kinsoku group as
                // adjacent text. Measure it now so the first item reserves the
                // complete group before layout chooses a narrow gap by a float.
                string represented_text;
                if (!it->item->append_line_break_text(represented_text))
                {
                    group_width = 0;
                    continue;
                }
                // A standalone ruby's own width is already known before
                // can_hold(). Only pre-measure when it is joined to content on
                // either side and its width contributes to another item's
                // reservation. This keeps the common CJK ruby path single-pass.
				if (group_width == 0 && metadata.break_before) continue;
                it->item->render(0, 0, self_size, fmt_ctx);
                item_width = it->item->width();
            }
			if (!el->is_white_space() && item_width > 0)
				has_following_line_content = true;
            // Trailing collapsed spaces do not consume available line width.
            if (!metadata.collapsed_space && (group_width != 0 || !el->is_white_space()))
			{
				if (group_width == 0) group_line_end_trim = metadata.line_end_trim;
                group_width += item_width;
			}
            if (metadata.break_before)
            {
                // overflow-wrap/word-break:break-word may use a narrow float
                // side gap when the unbroken word cannot fit. It still prefers
                // an earlier normal boundary on an occupied line; place_inline
                // moves that complete tail before enabling these emergency
                // boundaries. Reserving the whole width here would instead
                // clear the float and diverge from browser layout.
                if (!group_has_emergency_break)
				{
					metadata.unbreakable_width = group_width;
					metadata.unbreakable_end_trim = group_line_end_trim;
				}
                group_width = 0;
				group_line_end_trim = 0;
                group_has_emergency_break = false;
            }
        }
    }

    m_bidi_token_index = 0;
    inlines_iter.process(shared_from_this(), [&](const std::shared_ptr<render_item>& el, iterator_item_type item_type)
        {
			const auto token_index = m_bidi_token_index++;
			const auto token = token_index < m_bidi_tokens.size()
				? m_bidi_tokens[token_index] : std::pair<std::uint32_t, std::uint32_t>{};
			auto place_bidi_inline = [&](std::unique_ptr<line_box_item> item)
			{
				item->bidi_begin = token.first;
				item->bidi_end = token.second;
				if (item->get_type() == line_box_item::type_text_part &&
					token_index < m_inline_item_metadata.size())
				{
					const auto& metadata = m_inline_item_metadata[token_index];
					item->break_before = metadata.break_before;
					item->justify_weight_before = metadata.justify_weight_before;
					item->emergency_break_before = metadata.emergency_break_before;
					item->conditional_hyphen_before = metadata.conditional_hyphen_before != 0;
					item->automatic_hyphen_before = metadata.conditional_hyphen_before == 2;
					item->conditional_hyphen_after_width = metadata.conditional_hyphen_after_width;
					item->unbreakable_width = metadata.unbreakable_width;
					item->unbreakable_end_trim = metadata.unbreakable_end_trim;
					item->line_end_trim = metadata.line_end_trim;
				}
				place_inline(std::move(item), self_size, fmt_ctx);
			};
			switch (item_type)
			{
				case iterator_item_type_child:
					{
						// skip spaces to make rendering a bit faster
						if (skip_spaces)
						{
							if (el->src_el()->is_white_space())
							{
								if (was_space)
								{
									el->skip(true);
									return;
								} else
								{
									was_space = true;
								}
							} else
							{
								// skip all spaces after line break
								was_space = el->src_el()->is_break();
							}
						}
						// place element into rendering flow
						place_bidi_inline(std::make_unique<line_box_item>(el));
					}
					break;

				case iterator_item_type_start_parent:
					{
						el->clear_inline_boxes();
						place_bidi_inline(std::make_unique<lbi_start>(el));
					}
					break;

				case iterator_item_type_end_parent:
				{
					place_bidi_inline(std::make_unique<lbi_end>(el));
				}
					break;
			}
        });

    finish_last_box(true, self_size);

    if (!m_line_boxes.empty())
    {
        if (collapse_top_margin())
        {
            pixel_t old_top = m_margins.top;
            m_margins.top = std::max(m_line_boxes.front()->top_margin(), m_margins.top);
            if (m_margins.top != old_top)
            {
                fmt_ctx->update_floats(m_margins.top - old_top, shared_from_this());
            }
        }
        if (collapse_bottom_margin())
        {
            m_margins.bottom = std::max(m_line_boxes.back()->bottom_margin(), m_margins.bottom);
            m_pos.height = m_line_boxes.back()->bottom() - m_line_boxes.back()->bottom_margin();
        }
        else
        {
            m_pos.height = m_line_boxes.back()->bottom();
        }
    }

	return m_rendered_width;
}

void litehtml::render_item_inline_context::fix_line_width(element_float flt,
														  const containing_block_context &self_size,
														  formatting_context* fmt_ctx)
{
    if(!m_line_boxes.empty())
    {
		auto el_front = m_line_boxes.back()->get_first_text_part();

        std::vector<std::shared_ptr<render_item>> els;
        bool was_cleared = false;
        if(el_front && el_front->src_el()->css().get_clear() != clear_none)
        {
            if(el_front->src_el()->css().get_clear() == clear_both)
            {
                was_cleared = true;
            } else
            {
                if(	(flt == float_left	&& el_front->src_el()->css().get_clear() == clear_left) ||
                       (flt == float_right	&& el_front->src_el()->css().get_clear() == clear_right) )
                {
                    was_cleared = true;
                }
            }
        }

        if(!was_cleared)
        {
			std::list<std::unique_ptr<line_box_item> > items = std::move(m_line_boxes.back()->items());
            m_line_boxes.pop_back();

            for(auto& item : items)
            {
                place_inline(std::move(item), self_size, fmt_ctx);
            }
        } else
        {
            pixel_t line_top = 0;
            line_top = m_line_boxes.back()->top();

            pixel_t line_left	= 0;
            pixel_t line_right	= self_size.render_width;
            fmt_ctx->get_line_left_right(line_top, self_size.render_width, line_left, line_right);

            if(m_line_boxes.size() == 1)
            {
                if (src_el()->css().get_list_style_type() != list_style_type_none && src_el()->css().get_list_style_position() == list_style_position_inside)
                {
                    pixel_t sz_font = src_el()->css().get_font_size();
                    line_left += sz_font;
                }

                if (src_el()->css().get_text_indent().val() != 0)
                {
                    line_left += src_el()->css().get_text_indent().calc_percent(self_size.width);
                }

            }

            auto items = m_line_boxes.back()->new_width(line_left, line_right);
            for(auto& item : items)
            {
                place_inline(std::move(item), self_size, fmt_ctx);
            }
        }
    }
}

std::list<std::unique_ptr<litehtml::line_box_item> > litehtml::render_item_inline_context::finish_last_box(bool end_of_render, const containing_block_context &self_size)
{
	std::list<std::unique_ptr<line_box_item> > ret;

    if(!m_line_boxes.empty())
    {
		ret = m_line_boxes.back()->finish(end_of_render, self_size);

        if(m_line_boxes.back()->is_empty() && end_of_render)
        {
			// remove the last empty line
            m_line_boxes.pop_back();
        } else
		{
			m_rendered_width.merge(m_line_boxes.back()->get_rendered_width());
		}
	}
	return ret;
}

litehtml::pixel_t litehtml::render_item_inline_context::new_box(const std::unique_ptr<line_box_item>& el,
																const containing_block_context&		  self_size,
																formatting_context*					  fmt_ctx)
{
	// Replacing an empty line (only inline markers/spaces) must not create
	// a phantom line above an oversized or float-displaced text group.
	const bool replace_empty = !m_line_boxes.empty() && m_line_boxes.back()->is_empty();
	const pixel_t empty_top = replace_empty ? m_line_boxes.back()->top() : 0;
	auto items = finish_last_box(false, self_size);
	if (replace_empty) m_line_boxes.pop_back();
	pixel_t line_top = empty_top;
	if(!m_line_boxes.empty())
	{
		line_top = m_line_boxes.back()->bottom();
	}
	line_top = fmt_ctx->get_cleared_top(el->get_el(), line_top);

	pixel_t first_line_margin = 0;
	pixel_t text_indent		  = 0;
	if(m_line_boxes.empty())
	{
		if(src_el()->css().get_list_style_type() != list_style_type_none &&
		   src_el()->css().get_list_style_position() == list_style_position_inside)
		{
			first_line_margin = src_el()->css().get_font_size();
		}
		if(src_el()->css().get_text_indent().val() != 0)
		{
			text_indent = src_el()->css().get_text_indent().calc_percent(self_size.width);
		}
	}

	formatting_context::el_position el_pos;
	el_pos.container_width	= self_size.render_width;
	el_pos.el_pos			= el->pos();
	el_pos.el_pos.y			= line_top;
	el_pos.el_pos.x			= 0;
	el_pos.el_pos.width	   += text_indent + first_line_margin;
	el_pos.el_pos.width = std::max(el_pos.el_pos.width,
		el->unbreakable_width + text_indent + first_line_margin);
	auto new_pos			= fmt_ctx->place_to_left(el_pos);

	m_line_boxes.emplace_back(std::make_unique<line_box>(new_pos.top, new_pos.left + first_line_margin + text_indent,
												 new_pos.left + new_pos.width, inline_line_height(),
											 css().get_font_metrics(), css().get_text_align(), css().get_text_justify(),
											 css().get_direction(), css().get_unicode_bidi(),
											 m_bidi_paragraph,
                                                 m_line_boxes.empty() ? padding_top() : m_line_boxes.back()->bottom_clearance(), &css()));

	// Add items returned by finish_last_box function into the new line
	for(auto& it : items)
	{
		m_line_boxes.back()->add_item(std::move(it));
	}

	return new_pos.top;
}

void litehtml::render_item_inline_context::place_inline(std::unique_ptr<line_box_item>	item,
														const containing_block_context& self_size,
														formatting_context*				fmt_ctx)
{
    if(item->get_el()->src_el()->css().get_display() == display_none) return;

    if(item->get_el()->src_el()->is_float())
    {
        pixel_t line_top = 0;
        if(!m_line_boxes.empty())
        {
            line_top = m_line_boxes.back()->top();
        }
		auto rw = place_float(item->get_el(), line_top, self_size, fmt_ctx);
		m_rendered_width.merge(rw);
		return;
	}

	if(item->get_type() == line_box_item::type_text_part)
	{
		if(item->get_el()->src_el()->is_inline_box())
		{
			pixel_t min_rendered_width = item->get_el()->render(0, 0, self_size, fmt_ctx).natural_width;
			if(min_rendered_width < item->get_el()->width() && item->get_el()->src_el()->css().get_width().is_predefined())
			{
				item->get_el()->render(0, 0, self_size.new_width(min_rendered_width), fmt_ctx);
			}
			item->set_rendered_min_width(min_rendered_width);
		} else if(item->get_el()->src_el()->css().get_display() == display_inline_text)
		{
			litehtml::size sz;
			item->get_el()->src_el()->get_content_size(sz, self_size.render_width);
			item->get_el()->pos() = sz;
			item->set_rendered_min_width(sz.width);
		}
	}

	bool add_box = true;

	if(!m_line_boxes.empty())
	{
		if(m_line_boxes.back()->can_hold(item, src_el()->css().get_white_space()))
		{
			add_box = false;
		}
	}
	if(add_box)
	{
		bool joined = false;
		if (!m_line_boxes.empty() && item->get_type() == line_box_item::type_text_part &&
			!item->break_before && !item->get_el()->src_el()->is_space() &&
			!item->get_el()->src_el()->is_break())
		{
			auto last = m_line_boxes.back()->get_last_text_part();
			if (last && !last->src_el()->is_break())
			{
				auto tail = m_line_boxes.back()->detach_unbreakable_tail();
				if (!tail.empty())
				{
					new_box(tail.front(), self_size, fmt_ctx);
					for (auto& moved : tail) m_line_boxes.back()->add_item(std::move(moved));
					joined = true;
				}
				else if (!item->emergency_break_before)
				{
					// Normal words remain indivisible and intentionally overflow. An
					// overflow-wrap boundary starts a new line only after the complete
					// group has already been retried on an otherwise empty line.
					joined = true;
				}
			}
		}
		if (!joined)
		{
			if (item->conditional_hyphen_before && !m_line_boxes.empty())
				m_line_boxes.back()->show_end_conditional_hyphen(item->automatic_hyphen_before);
			new_box(item, self_size, fmt_ctx);
		}
	}

	if(!item->get_el()->src_el()->is_inline())
	{
		if(m_line_boxes.size() == 1)
		{
			if(collapse_top_margin())
			{
				pixel_t shift = item->get_el()->margin_top();
				if(shift >= 0)
				{
					m_line_boxes.back()->y_shift(-shift);
				}
			}
		} else
		{
			pixel_t shift		= 0;
			pixel_t prev_margin = m_line_boxes[m_line_boxes.size() - 2]->bottom_margin();

			if(prev_margin > item->get_el()->margin_top())
			{
				shift = item->get_el()->margin_top();
			} else
			{
				shift = prev_margin;
			}
			if(shift >= 0)
			{
				m_line_boxes.back()->y_shift(-shift);
			}
		}
	}

	m_line_boxes.back()->add_item(std::move(item));
}

void litehtml::render_item_inline_context::apply_vertical_align(pixel_t baseline_shift)
{
	if(!m_line_boxes.empty())
	{
		pixel_t add			   = 0;
		pixel_t content_height = m_line_boxes.back()->bottom() - m_vertical_shift;

		if(m_pos.height > content_height)
		{
			switch(src_el()->css().get_vertical_align())
			{
                case va_middle:
                    add = (m_pos.height - content_height) / 2;
                    break;
                case va_bottom:
                    add = m_pos.height - content_height;
                    break;
                default:
                    add = src_el()->css().get_vertical_align() == va_top ? 0 : std::max(0.f, baseline_shift);
                    break;
            }
        }

        // A baseline can fall below the allocated box (e.g. a zero-height
        // overflow container). Do not clamp its alignment to free space.
        if(src_el()->css().get_vertical_align() != va_top &&
           src_el()->css().get_vertical_align() != va_middle &&
           src_el()->css().get_vertical_align() != va_bottom)
            add = std::max(0.f, baseline_shift);
        const auto delta = add - m_vertical_shift;
        if(delta != 0)
        {
            for(auto & box : m_line_boxes)
            {
                box->y_shift(delta);
            }
        }
        m_vertical_shift = add;
    }
}

std::optional<litehtml::pixel_t> litehtml::render_item_inline_context::get_in_flow_baseline()
{
	for(const auto& line : m_line_boxes)
		if(!line->is_empty()) return line->bottom() - line->baseline() + content_offset_top();
	return std::nullopt;
}

litehtml::pixel_t litehtml::render_item_inline_context::get_first_baseline()
{
	pixel_t bl;
	if(!m_line_boxes.empty())
	{
		const auto &line = m_line_boxes.front();
		bl = line->bottom() - line->baseline() + content_offset_top();
	} else
	{
		bl = height() - margin_bottom();
	}
	return bl;
}

litehtml::pixel_t litehtml::render_item_inline_context::get_last_baseline()
{
	pixel_t bl;
	if(!m_line_boxes.empty())
	{
		const auto &line = m_line_boxes.back();
		bl = line->bottom() - line->baseline() + content_offset_top();
	} else
	{
		bl = height();
	}
	return bl;
}

void litehtml::render_item_inline_context::get_fragmentation_breaks(
	std::vector<fragmentation_boundary>& breaks, pixel_t content_offset,
	bool avoid_inside) const
{
	if (m_line_boxes.size() < 2) return;
	const bool keep_together = avoid_inside ||
		src_el()->css().get_break_inside() == fragmentation_break_avoid;
	const auto orphans = static_cast<std::size_t>(src_el()->css().get_orphans());
	const auto widows = static_cast<std::size_t>(src_el()->css().get_widows());
	auto line = m_line_boxes.begin();
	for (std::size_t before = 1; before < m_line_boxes.size(); ++before, ++line)
	{
		const auto after = m_line_boxes.size() - before;
		const auto rule = keep_together || before < orphans || after < widows
			? fragmentation_break_avoid : fragmentation_break_auto;
		breaks.push_back({content_offset + (*line)->bottom(), rule});
	}
}
