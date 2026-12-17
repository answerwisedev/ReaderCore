#include "html.h"
#include "line_box.h"
#include "element.h"
#include "render_item.h"
#include "document.h"
#include "document_container.h"
#include "el_text.h"
#include "types.h"
#include <algorithm>
#include <functional>
#include <limits>
#include <map>
#include <vector>

namespace {
bool fits_inline_width(litehtml::pixel_t needed, litehtml::pixel_t available)
{
	// Intrinsic measurements are reused after padding/border subtraction.
	// Cancelled float low bits must not turn an exact fit into a new line.
	// This is a relative arithmetic tolerance, not an extra CSS pixel allowance.
	const auto tolerance = 8 * std::numeric_limits<litehtml::pixel_t>::epsilon() *
		std::max(std::abs(needed), std::abs(available));
	return needed <= available || needed - available <= tolerance;
}

litehtml::pixel_t soft_end_width(const litehtml::line_box_item& item)
{
	return std::max(litehtml::pixel_t(0), item.width() - item.line_end_trim);
}

std::uint32_t utf8_edge_codepoint(const litehtml::string& text, bool first)
{
	if (text.empty()) return 0;
	std::size_t offset = 0;
	if (!first)
	{
		offset = text.size() - 1;
		while (offset && (static_cast<unsigned char>(text[offset]) & 0xc0) == 0x80) --offset;
	}
	const auto lead = static_cast<unsigned char>(text[offset]);
	const int count = lead < 0x80 ? 1 : (lead & 0xe0) == 0xc0 ? 2 :
		(lead & 0xf0) == 0xe0 ? 3 : 4;
	std::uint32_t value = lead & (count == 1 ? 0x7f : count == 2 ? 0x1f :
		count == 3 ? 0x0f : 0x07);
	for (int i = 1; i < count && offset + static_cast<std::size_t>(i) < text.size(); ++i)
		value = (value << 6) | (static_cast<unsigned char>(text[offset + i]) & 0x3f);
	return value;
}

bool accepts_ruby_overhang(std::uint32_t value)
{
	// A deliberately conservative JIS-style neighbour set. Punctuation and
	// Latin text keep their full separation; ordinary Han, kana and Hangul can
	// sit under an annotation because their base ink is on another line axis.
	return (value >= 0x2e80 && value <= 0xa4cf) ||
		(value >= 0xac00 && value <= 0xd7af) ||
		(value >= 0xf900 && value <= 0xfaff) ||
		(value >= 0xff66 && value <= 0xff9d) ||
		(value >= 0x20000 && value <= 0x323af);
}

bool text_accepts_ruby_overhang(const std::shared_ptr<litehtml::render_item>& item, bool first)
{
	if (item->src_el()->css().get_display() != litehtml::display_inline_text ||
		item->src_el()->is_white_space() || item->src_el()->is_break()) return false;
	litehtml::string text;
	item->src_el()->get_text(text);
	return accepts_ruby_overhang(utf8_edge_codepoint(text, first));
}

const char* bidi_control_start(litehtml::unicode_bidi bidi, litehtml::css_direction direction)
{
	switch (bidi)
	{
	case litehtml::unicode_bidi_embed:
		return direction == litehtml::direction_rtl ? "\xE2\x80\xAB" : "\xE2\x80\xAA"; // RLE/LRE
	case litehtml::unicode_bidi_isolate:
		return direction == litehtml::direction_rtl ? "\xE2\x81\xA7" : "\xE2\x81\xA6"; // RLI/LRI
	case litehtml::unicode_bidi_override:
		return direction == litehtml::direction_rtl ? "\xE2\x80\xAE" : "\xE2\x80\xAD"; // RLO/LRO
	case litehtml::unicode_bidi_isolate_override:
		return direction == litehtml::direction_rtl
			? "\xE2\x81\xA8\xE2\x80\xAE" : "\xE2\x81\xA8\xE2\x80\xAD"; // FSI + RLO/LRO
	case litehtml::unicode_bidi_plaintext:
		return "\xE2\x81\xA8"; // FSI
	default:
		return "";
	}
}

const char* bidi_control_end(litehtml::unicode_bidi bidi)
{
	switch (bidi)
	{
	case litehtml::unicode_bidi_embed:
	case litehtml::unicode_bidi_override:
		return "\xE2\x80\xAC"; // PDF
	case litehtml::unicode_bidi_isolate:
	case litehtml::unicode_bidi_plaintext:
		return "\xE2\x81\xA9"; // PDI
	case litehtml::unicode_bidi_isolate_override:
		return "\xE2\x80\xAC\xE2\x81\xA9"; // PDF + PDI
	default:
		return "";
	}
}
}

//////////////////////////////////////////////////////////////////////////////////////////

litehtml::line_box_item::~line_box_item() = default;

void litehtml::line_box_item::place_to(pixel_t x, pixel_t y)
{
	m_element->pos().x = x + m_element->content_offset_left();
	m_element->pos().y = y + m_element->content_offset_top();
}

litehtml::position& litehtml::line_box_item::pos()
{
	return m_element->pos();
}


litehtml::pixel_t litehtml::line_box_item::width() const
{
	return m_element->width();
}

litehtml::pixel_t litehtml::line_box_item::top() const
{
	return m_element->top();
}

litehtml::pixel_t litehtml::line_box_item::bottom() const
{
	return m_element->bottom();
}

litehtml::pixel_t litehtml::line_box_item::right() const
{
	return m_element->right();
}

litehtml::pixel_t litehtml::line_box_item::left() const
{
	return m_element->left();
}

litehtml::pixel_t litehtml::line_box_item::height() const
{
	return m_element->height();
}

void litehtml::line_box_item::y_shift(pixel_t shift)
{
	m_element->y_shift(shift);
}

//////////////////////////////////////////////////////////////////////////////////////////

litehtml::lbi_start::lbi_start(const std::shared_ptr<render_item>& element) : line_box_item(element)
{
	m_pos.height = m_element->src_el()->css().get_font_metrics().height;
	m_pos.width = m_element->content_offset_left();
}

litehtml::lbi_start::~lbi_start() = default;

void litehtml::lbi_start::place_to(pixel_t x, pixel_t y)
{
	m_pos.x = x + m_element->content_offset_left();
	m_pos.y = y;
}

litehtml::pixel_t litehtml::lbi_start::width() const
{
	return m_pos.width;
}

litehtml::pixel_t litehtml::lbi_start::top() const
{
	return m_pos.y;
}

litehtml::pixel_t litehtml::lbi_start::bottom() const
{
	return m_pos.y + m_pos.height;
}

litehtml::pixel_t litehtml::lbi_start::right() const
{
	return m_pos.x;
}

litehtml::pixel_t litehtml::lbi_start::left() const
{
	return m_pos.x - m_element->content_offset_left();
}

litehtml::pixel_t litehtml::lbi_start::height() const
{
	return m_pos.height;
}

//////////////////////////////////////////////////////////////////////////////////////////

litehtml::lbi_end::lbi_end(const std::shared_ptr<render_item>& element) : lbi_start(element)
{
	m_pos.height = m_element->src_el()->css().get_font_metrics().height;
	m_pos.width = m_element->content_offset_right();
}

litehtml::lbi_end::~lbi_end() = default;

void litehtml::lbi_end::place_to(pixel_t x, pixel_t y)
{
	m_pos.x = x;
	m_pos.y = y;
}

litehtml::pixel_t litehtml::lbi_end::right() const
{
	return m_pos.x + m_pos.width;
}

litehtml::pixel_t litehtml::lbi_end::left() const
{
	return m_pos.x;
}

//////////////////////////////////////////////////////////////////////////////////////////

litehtml::lbi_continue::lbi_continue(const std::shared_ptr<render_item>& element) : lbi_start(element)
{
	m_pos.height = m_element->src_el()->css().get_font_metrics().height;
	m_pos.width = 0;
}

litehtml::lbi_continue::~lbi_continue() = default;

void litehtml::lbi_continue::place_to(pixel_t x, pixel_t y)
{
	m_pos.x = x;
	m_pos.y = y;
}

litehtml::pixel_t litehtml::lbi_continue::right() const
{
	return m_pos.x;
}

litehtml::pixel_t litehtml::lbi_continue::left() const
{
	return m_pos.x;
}

litehtml::pixel_t litehtml::lbi_continue::width() const
{
	return 0;
}

//////////////////////////////////////////////////////////////////////////////////////////

void litehtml::line_box::add_item(std::unique_ptr<line_box_item> item)
{
    item->get_el()->skip(false);
    bool add	= true;
	switch (item->get_type())
	{
		case line_box_item::type_text_part:
			if(item->get_el()->src_el()->is_white_space())
			{
				add = !is_empty() && !have_last_space();
			}
			break;
		case line_box_item::type_inline_start:
		case line_box_item::type_inline_end:
		case line_box_item::type_inline_continue:
			add = true;
			break;
	}
	if(add)
	{
		item->ruby_overlap_before = ruby_overlap_for(*item);
		item->place_to(m_left + m_width - item->ruby_overlap_before, m_top);
		m_width += std::max(pixel_t(0), item->width() - item->ruby_overlap_before);
		m_height = std::max(m_height, item->get_el()->height());
		m_items.emplace_back(std::move(item));
	} else
	{
		item->get_el()->skip(true);
	}
}

litehtml::pixel_t litehtml::line_box::ruby_overlap_for(const line_box_item& item) const
{
	if (m_direction != direction_ltr || item.get_type() != line_box_item::type_text_part ||
		item.get_el()->src_el()->is_white_space() || item.get_el()->src_el()->is_break()) return 0;
	const auto current_before = item.get_el()->ruby_overhang_before();
	const auto current_is_text = text_accepts_ruby_overhang(item.get_el(), true);
	for (auto previous = m_items.rbegin(); previous != m_items.rend(); ++previous)
	{
		if ((*previous)->get_type() != line_box_item::type_text_part)
		{
			// A real inline border/padding edge is not safe annotation space;
			// zero-width style markers may be crossed.
			if ((*previous)->width() > .01f) return 0;
			continue;
		}
		const auto& preceding = (*previous)->get_el();
		if (preceding->src_el()->is_white_space() || preceding->src_el()->is_break()) return 0;
		if (current_before > 0 && text_accepts_ruby_overhang(preceding, false))
			return current_before;
		if (preceding->ruby_overhang_after() > 0 && current_is_text)
			return preceding->ruby_overhang_after();
		return 0;
	}
	return 0;
}

bool litehtml::line_box::show_end_conditional_hyphen(bool automatic)
{
	for (auto it = m_items.rbegin(); it != m_items.rend(); ++it)
	{
		if ((*it)->get_type() != line_box_item::type_text_part) continue;
		auto text = std::dynamic_pointer_cast<el_text>((*it)->get_el()->src_el());
		if (!text || (!automatic && !text->has_conditional_hyphen())) return false;
		const auto old_width = (*it)->width();
		if (!text->set_conditional_hyphen_visible(true, automatic)) return false;
		const auto new_width = text->layout_width();
		const auto delta = new_width - old_width;
		(*it)->get_el()->pos().width = new_width;
		(*it)->set_rendered_min_width(new_width);
		m_width += delta;
		// Inline end markers and decorations after the text remain attached to
		// the visual end of the line.
		for (auto following = it.base(); following != m_items.end(); ++following)
			(*following)->pos().x += delta;
		return true;
	}
	return false;
}

litehtml::pixel_t litehtml::line_box::calc_va_baseline(const va_context& current, vertical_align va, const font_metrics& new_font, pixel_t top, pixel_t bottom)
{
	switch(va)
	{
		case va_super:
			return current.baseline - current.fm.super_shift;
		case va_sub:
			return current.baseline + current.fm.sub_shift;
		case va_middle:
			return current.baseline - current.fm.x_height / 2 + (new_font.ascent - new_font.descent) / 2;
		case va_text_top:
			return current.baseline - (current.fm.height - current.fm.base_line()) +
										new_font.height - new_font.base_line();
		case va_text_bottom:
			return current.baseline + current.fm.base_line() - new_font.base_line();
		case va_bottom:
			return bottom - new_font.base_line();
		case va_top:
			return top + new_font.height - new_font.base_line();
		default:
			return current.baseline;
	}
}

std::list< std::unique_ptr<litehtml::line_box_item> > litehtml::line_box::finish(bool last_box, const containing_block_context &containing_block_size)
{
	std::list< std::unique_ptr<line_box_item> > ret_items;
	bool									  finished_with_break = false;

	if(!last_box)
	{
		if(!is_empty())
		{
			finished_with_break = m_items.back()->get_el()->src_el()->is_break();
		}
		while(!m_items.empty())
		{
			if (m_items.back()->get_type() == line_box_item::type_text_part)
			{
				// remove trailing spaces
				if (m_items.back()->get_el()->src_el()->is_break() ||
					m_items.back()->get_el()->src_el()->is_white_space())
				{
					m_width -= m_items.back()->width();
					m_items.back()->get_el()->skip(true);
					m_items.pop_back();
				} else
				{
					break;
				}
			} else if (m_items.back()->get_type() == line_box_item::type_inline_start)
			{
				// remove trailing empty inline_start markers
				// these markers will be added at the beginning of the next line box
				m_width -= m_items.back()->width();
				ret_items.emplace_back(std::move(m_items.back()));
				m_items.pop_back();
			} else
			{
				break;
			}
		}
	} else
	{
		// remove trailing spaces
		auto iter = m_items.rbegin();
		while(iter != m_items.rend())
		{
			if ((*iter)->get_type() == line_box_item::type_text_part)
			{
				if((*iter)->get_el()->src_el()->is_white_space())
				{
					(*iter)->get_el()->skip(true);
					m_width -= (*iter)->width();
					// Space can be between text and inline_end marker
					// We have to shift all items on the right side
					if(iter != m_items.rbegin())
					{
						auto r_iter = iter;
						r_iter--;
						while (true)
						{
							(*r_iter)->pos().x -= (*iter)->width();
							if (r_iter == m_items.rbegin())
							{
								break;
							}
							r_iter--;
						}
					}
					// erase white space element
					iter = decltype(iter) (m_items.erase( std::next(iter).base() ));
				} else
				{
					break;
				}
			} else
			{
				iter++;
			}
		}
	}

	// CSS Text contextual punctuation spacing is conditional on an actual soft
	// wrap. Keep the normal advance inside a line and trim only its final text
	// fragment after the line boundary is known.
	if (m_conditional_end_trim && !last_box && !finished_with_break)
	{
		for (auto it = m_items.rbegin(); it != m_items.rend(); ++it)
		{
			if ((*it)->get_type() != line_box_item::type_text_part) continue;
			if ((*it)->get_el()->src_el()->is_white_space() || (*it)->get_el()->src_el()->is_break()) continue;
			const auto trim = std::min((*it)->line_end_trim, (*it)->width());
			if (trim > 0)
			{
				(*it)->pos().width -= trim;
				m_width -= trim;
			}
			break;
		}
	}

    if( is_empty() || (!is_empty() && last_box && is_break_only()) )
    {
        m_height = m_default_line_height.computed_value;
		// Empty/break-only lines still expose the strut's baseline to an
		// enclosing inline-block. Omitting half-leading moves its neighbors.
		m_baseline = m_font_metrics.descent + (m_height - m_font_metrics.height) / 2;
        return ret_items;
    }

	// Reorder already line-broken inline fragments with UAX #9 while keeping the
	// list in DOM order for selection, nesting and style traversal. Inline scopes
	// form a tree: reorder their children first, then expose each complete scope
	// as one atomic unit to its parent. This is necessary when a decorated isolate
	// wraps across lines and itself contains another bidi scope.
	struct bidi_unit
	{
		std::vector<line_box_item*> items;
		string text;
		pixel_t left = 0;
		pixel_t right = 0;
		std::uint32_t begin = 0;
		std::uint32_t end = 0;
	};
	auto item_text = [](line_box_item* item)
	{
		string text;
		if (item->get_type() == line_box_item::type_text_part)
		{
			const auto& source = item->get_el()->src_el();
			if (!source->is_break() && source->css().get_display() == display_inline_text)
				source->get_text(text);
			else if (!source->is_break())
				text = "\xEF\xBF\xBC"; // U+FFFC object replacement character.
		}
		return text;
	};
	auto sequence_text = [&](const std::vector<line_box_item*>& items)
	{
		string text;
		for (auto* item : items)
		{
			const auto type = item->get_type();
			if (is_one_of(type, line_box_item::type_inline_start, line_box_item::type_inline_continue))
			{
				const auto& css = item->get_el()->css();
				text += bidi_control_start(css.get_unicode_bidi(), css.get_direction());
			}
			else if (type == line_box_item::type_inline_end)
			{
				text += bidi_control_end(item->get_el()->css().get_unicode_bidi());
			}
			else
			{
				text += item_text(item);
			}
		}
		return text;
	};

	auto* container = m_items.front()->get_el()->src_el()->get_document()->container();
	std::uint32_t bidi_line_begin = std::numeric_limits<std::uint32_t>::max();
	std::uint32_t bidi_line_end = 0;
	for (const auto& item : m_items)
	{
		if (item->bidi_begin >= item->bidi_end) continue;
		bidi_line_begin = std::min(bidi_line_begin, item->bidi_begin);
		bidi_line_end = std::max(bidi_line_end, item->bidi_end);
	}
	std::function<void(const std::vector<line_box_item*>&, css_direction, unicode_bidi)> reorder_sequence;
	reorder_sequence = [&](const std::vector<line_box_item*>& items,
		css_direction base_direction, unicode_bidi scope_bidi)
	{
		std::vector<bidi_unit> units;
		for (std::size_t i = 0; i < items.size();)
		{
			auto* item = items[i];
			const auto type = item->get_type();
			if (is_one_of(type, line_box_item::type_inline_start, line_box_item::type_inline_continue))
			{
				int depth = 1;
				std::size_t end = i + 1;
				for (; end < items.size(); ++end)
				{
					const auto nested_type = items[end]->get_type();
					if (is_one_of(nested_type, line_box_item::type_inline_start,
						line_box_item::type_inline_continue)) ++depth;
					else if (nested_type == line_box_item::type_inline_end && --depth == 0) break;
				}
				const bool has_end = end < items.size();
				const auto group_end = has_end ? end + 1 : items.size();
				std::vector<line_box_item*> children(items.begin() + i + 1,
					has_end ? items.begin() + end : items.end());
				const auto& css = item->get_el()->css();
				const auto child_direction = css.get_unicode_bidi() == unicode_bidi_normal
					? base_direction : css.get_direction();
				reorder_sequence(children, child_direction, css.get_unicode_bidi());

				bidi_unit unit;
				unit.items.assign(items.begin() + i, items.begin() + group_end);
				unit.text = sequence_text(unit.items);
				units.emplace_back(std::move(unit));
				i = group_end;
			}
			else
			{
				bidi_unit unit;
				unit.items.push_back(item);
				unit.text = item_text(item);
				units.emplace_back(std::move(unit));
				++i;
			}
		}

		std::vector<string> bidi_text;
		bidi_text.reserve(units.size());
		for (auto& unit : units)
		{
			if (unit.text.empty()) unit.text = "\xEF\xBF\xBC";
			unit.left = std::numeric_limits<pixel_t>::max();
			unit.right = -std::numeric_limits<pixel_t>::max();
			unit.begin = std::numeric_limits<std::uint32_t>::max();
			for (const auto* child : unit.items)
			{
				unit.left = std::min(unit.left, child->left());
				unit.right = std::max(unit.right, child->right());
				if (child->bidi_begin < child->bidi_end)
				{
					unit.begin = std::min(unit.begin, child->bidi_begin);
					unit.end = std::max(unit.end, child->bidi_end);
				}
			}
			if (unit.begin == std::numeric_limits<std::uint32_t>::max()) unit.begin = unit.end = 0;
			bidi_text.push_back(unit.text);
		}
		if (!bidi_text.empty() && scope_bidi != unicode_bidi_normal)
		{
			bidi_text.front().insert(0, bidi_control_start(scope_bidi, base_direction));
			bidi_text.back() += bidi_control_end(scope_bidi);
		}
		if (units.size() < 2) return;

		std::vector<std::size_t> order;
		if (m_bidi_paragraph != 0 && bidi_line_begin < bidi_line_end)
		{
			std::vector<std::pair<std::uint32_t, std::uint32_t>> ranges;
			ranges.reserve(units.size());
			for (const auto& unit : units) ranges.emplace_back(unit.begin, unit.end);
			order = container->bidi_visual_order(m_bidi_paragraph, ranges,
				bidi_line_begin, bidi_line_end);
		}
		else order = container->bidi_visual_order(bidi_text, base_direction);
		if (order.size() != units.size()) return;
		std::vector<bool> seen(units.size(), false);
		for (const auto index : order)
		{
			if (index >= units.size() || seen[index]) return;
			seen[index] = true;
		}
		bool identity = true;
		for (std::size_t i = 0; i < order.size(); ++i)
			if (order[i] != i) { identity = false; break; }
		// Preserve deliberate same-line ruby overlap in the overwhelmingly common
		// LTR identity order. Without this fast path the bidi normalization pass
		// would expand every unit back to its full annotation ink width.
		if (identity) return;
		pixel_t x = units.front().left;
		for (const auto index : order)
		{
			auto& unit = units[index];
			const auto shift = x - unit.left;
			for (auto* child : unit.items) child->pos().x += shift;
			x += unit.right - unit.left;
		}
	};

	std::vector<line_box_item*> bidi_items;
	bidi_items.reserve(m_items.size());
	for (const auto& item : m_items) bidi_items.push_back(item.get());
	reorder_sequence(bidi_items, m_direction, m_unicode_bidi);

    pixel_t spacing_x = 0;	// Number of pixels to distribute between elements
    pixel_t shift_x = 0;	// Shift elements by X to apply the text-align
	const auto resolved_align = m_text_align == text_align_start
		? (m_direction == direction_rtl ? text_align_right : text_align_left)
		: m_text_align == text_align_end
			? (m_direction == direction_rtl ? text_align_left : text_align_right)
			: m_text_align;

    switch(resolved_align)
    {
        case text_align_right:
            if(m_width < (m_right - m_left))
            {
				shift_x = (m_right - m_left) - m_width;
            }
            break;
        case text_align_center:
            if(m_width < (m_right - m_left))
            {
				shift_x = ((m_right - m_left) - m_width) / 2;
            }
            break;
        case text_align_justify:
			if(!last_box && !finished_with_break && m_width < (m_right - m_left))
			{
				shift_x	  = 0;
				spacing_x = (m_right - m_left) - m_width;
			}
			break;
		default:
			shift_x = 0;
    }

    // A text item may represent one extended grapheme rather than one word.
    // That happens for overflow-wrap/break-word, where prepare_text_layout()
    // creates emergency fragments so an overlong word can eventually wrap.
    // Distributing justification between every line-box item therefore pulls
    // Latin words apart and also counts zero-width inline start/end markers.
    //
    // Build justification groups from the normal Unicode line-break decisions
    // already computed by render_item_inline_context. Emergency-only boundaries
    // have break_before == false and remain in the same group. Spaces stay with
    // the preceding group and the following normal boundary receives the extra
    // width, while ordinary CJK boundaries form distinct groups.
    std::vector<std::pair<line_box_item*, int>> justification_groups;
    justification_groups.reserve(m_items.size());
    std::vector<std::size_t> pending_inline_starts;
    int justification_group = 0;
    bool has_visible_item = false;
    bool previous_visible_was_space = false;
    for (const auto& item : m_items)
    {
        const auto type = item->get_type();
        if (is_one_of(type, line_box_item::type_inline_start, line_box_item::type_inline_continue))
        {
            justification_groups.emplace_back(item.get(), -1);
            pending_inline_starts.push_back(justification_groups.size() - 1);
            continue;
        }

        if (type == line_box_item::type_inline_end)
        {
            // A start immediately closed without visible content belongs to the
            // preceding group. Keep an outer pending start for later text.
            auto matching = std::find_if(pending_inline_starts.rbegin(), pending_inline_starts.rend(),
                [&](std::size_t index) {
                    return justification_groups[index].first->get_el() == item->get_el();
                });
            if (matching != pending_inline_starts.rend())
            {
                const auto first = std::next(matching).base();
                for (auto it = first; it != pending_inline_starts.end(); ++it)
                    justification_groups[*it].second = justification_group;
                pending_inline_starts.erase(first, pending_inline_starts.end());
            }
            justification_groups.emplace_back(item.get(), justification_group);
            continue;
        }

        const bool visible = !item->get_el()->src_el()->is_break() && item->width() > 0;
        const bool is_space = visible && item->get_el()->src_el()->is_white_space();
        if (visible && has_visible_item)
        {
            // `auto` follows the Unicode line-break opportunities prepared by
            // render_inline_context. A break-all source run has an independent
            // justification opportunity at every grapheme boundary even where
            // CJK punctuation rules still forbid an actual line break.
            // `inter-word` restricts expansion to a
            // boundary following collapsible whitespace. `inter-character`
            // deliberately also admits boundaries inside Latin words; text
            // fragments are extended grapheme clusters, so combining marks and
            // emoji sequences remain indivisible. `none` disables expansion
            // even when text-align is justify.
            const bool opportunity =
                (m_text_justify == text_justify_auto && item->justify_weight_before > 0) ||
                (m_text_justify == text_justify_inter_word && item->break_before && previous_visible_was_space) ||
                (m_text_justify == text_justify_inter_character);
            if (opportunity) justification_group +=
                m_text_justify == text_justify_auto ? item->justify_weight_before : 1;
        }
        if (visible)
        {
            has_visible_item = true;
            previous_visible_was_space = is_space;
        }

        // Inline starts belong to their first visible descendant, so a span at
        // a legal word boundary moves together with its text instead of growing
        // a decorated box across the inserted justification gap.
        for (const auto index : pending_inline_starts)
            justification_groups[index].second = justification_group;
        pending_inline_starts.clear();
        justification_groups.emplace_back(item.get(), justification_group);
    }
    for (const auto index : pending_inline_starts)
        justification_groups[index].second = justification_group;

    const int justification_opportunities =
        has_visible_item && m_text_justify != text_justify_none ? justification_group : 0;
    if (spacing_x != 0 && justification_opportunities == 0)
        spacing_x = 0;
    const pixel_t justification_step = justification_opportunities > 0
        ? spacing_x / justification_opportunities : 0;
    std::size_t justification_index = 0;

	va_context current_context;
	std::list<va_context> contexts;

	current_context.baseline = 0;
	current_context.fm = m_font_metrics;
	current_context.start_lbi = nullptr;
	current_context.line_height = m_default_line_height.computed_value;

	m_rendered_width.reset();

	// Every line starts with the block's strut, even when it contains only an
	// image or smaller text. Leading belongs to each inline box separately, not
	// to the union of glyph ink. Negative leading is valid and may let ink bleed.
	const pixel_t strut_leading = (m_default_line_height.computed_value - m_font_metrics.height) / 2;
	pixel_t line_top = -m_font_metrics.ascent - strut_leading;
	pixel_t line_bottom = m_font_metrics.descent + strut_leading;
    pixel_t annotation_top=std::numeric_limits<pixel_t>::max();
    pixel_t annotation_bottom=-annotation_top;
    pixel_t occupied_bottom=-std::numeric_limits<pixel_t>::max();
	std::vector<line_box_item*> top_aligned_groups;
	std::vector<line_box_item*> bottom_aligned_groups;
	auto register_aligned_group = [&](line_box_item* item) {
		item->reset_items_height();
		(item->get_el()->css().get_vertical_align() == va_top ? top_aligned_groups : bottom_aligned_groups).push_back(item);
	};

	// First pass
	// 1. Apply text-align-justify
	// 2. Align ordinary items by baseline, top/bottom subtrees around local zero.
	// 3. Union each inline's line-height box or replaced element's margin box.
    for (const auto& lbi : m_items)
	{
		// Apply text-align-justify
		m_rendered_width.natural_width += lbi->get_rendered_min_width();
		m_rendered_width.min_width		= std::max(m_rendered_width.min_width, lbi->get_rendered_min_width());
		if (spacing_x != 0)
		{
			const auto group = justification_groups[justification_index].second;
			lbi->pos().x += justification_step * group;
		}
		++justification_index;
		if (shift_x != 0)
		{
			lbi->pos().x += shift_x;
		}

		// Calculate new baseline for inline start/continue
		// Inline start/continue elements are inline containers like <span>
		if (lbi->get_type() == line_box_item::type_inline_start || lbi->get_type() == line_box_item::type_inline_continue)
		{
			contexts.push_back(current_context);
			if(is_one_of(lbi->get_el()->css().get_vertical_align(), va_top, va_bottom))
			{
				// top/bottom aligned inline boxes are aligned by baseline == 0
				current_context.baseline = 0;
				current_context.start_lbi = lbi.get();
				register_aligned_group(current_context.start_lbi);
			} else if(current_context.start_lbi)
			{
				current_context.baseline = calc_va_baseline(current_context,
					lbi->get_el()->css().get_vertical_align(),
					lbi->get_el()->css().get_font_metrics(),
					current_context.start_lbi->top(), current_context.start_lbi->bottom());
			} else
			{
				current_context.start_lbi = nullptr;
				current_context.baseline = calc_va_baseline(current_context,
															lbi->get_el()->css().get_vertical_align(),
															lbi->get_el()->css().get_font_metrics(),
															line_top, line_bottom);
			}
			// Positive lengths raise the inline subtree; its children do not
			// implicitly inherit the property and must not apply this twice.
			current_context.baseline -= lbi->get_el()->css().get_vertical_align_shift();
			current_context.fm = lbi->get_el()->css().get_font_metrics();
			current_context.line_height = lbi->get_el()->inline_line_height().computed_value;
		}

		pixel_t bl = current_context.baseline;
		pixel_t content_offset = 0;
		bool is_top_bottom_box = false;
		bool ignore = false;

		// Align element by baseline
		if(!is_one_of(lbi->get_el()->src_el()->css().get_display(), display_inline_text, display_inline))
		{
			// Apply margins, paddings and border for inline boxes
			content_offset = lbi->get_el()->content_offset_top();
			switch (lbi->get_el()->css().get_vertical_align())
			{
			case va_bottom:
			case va_top:
				// Align by base line 0 all inline boxes with top and bottom vertical align
				bl = 0;
				is_top_bottom_box = true;
				break;

			case va_text_bottom:
				lbi->pos().y = bl + current_context.fm.base_line() - lbi->get_el()->height() + content_offset;
				ignore = true;
				break;

			case va_text_top:
				lbi->pos().y = bl - current_context.fm.ascent + content_offset;
				ignore = true;
				break;

			case va_middle:
				lbi->pos().y = bl - current_context.fm.x_height / 2 - lbi->get_el()->height() / 2 + content_offset;
				ignore = true;
				break;

			default:
				bl = calc_va_baseline(current_context,
									  lbi->get_el()->css().get_vertical_align(),
									  lbi->get_el()->css().get_font_metrics(),
									  line_top, line_bottom);
				bl -= lbi->get_el()->css().get_vertical_align_shift();
				break;
			}
		}
		if(!ignore)
		{
			const auto& element = lbi->get_el();
			// Inline replaced elements synthesize their baseline at the bottom
			// margin edge. An inline-block with non-visible overflow does likewise,
			// even when it contains text. Keep this inline-flow rule out of flex
			// baseline synthesis, which has its own box-edge requirements.
			const bool margin_baseline = element->src_el()->is_replaced() ||
				(element->css().get_display() == display_inline_block && element->css().get_overflow() != overflow_visible);
			const pixel_t baseline = margin_baseline ? element->height() : element->get_last_baseline();
			lbi->pos().y = bl - baseline + content_offset;
		}

		pixel_t item_top = lbi->top();
		pixel_t item_bottom = lbi->bottom();
        pixel_t ruby_top=0, ruby_bottom=0;
        if(lbi->get_el()->annotation_extent(ruby_top,ruby_bottom)) {
            // Non-baseline aligned groups need their own clearance resolution.
            // Keep them conservative rather than borrowing another group's space.
            if(is_top_bottom_box || current_context.start_lbi) {
                item_top=std::min(item_top,lbi->pos().y+ruby_top);
                item_bottom=std::max(item_bottom,lbi->pos().y+ruby_bottom);
            } else {
                annotation_top=std::min(annotation_top,lbi->pos().y+ruby_top);
                annotation_bottom=std::max(annotation_bottom,lbi->pos().y+ruby_bottom);
            }
        }
        const auto display=lbi->get_el()->css().get_display();
		const auto& css_fm=lbi->get_el()->css().get_font_metrics();
		pixel_t run_ascent=css_fm.ascent;
		pixel_t run_descent=css_fm.descent;
		const auto inline_height=lbi->get_el()->inline_line_height();
		// `normal` is derived from the face which actually supplies the glyphs.
		// Android commonly shapes CJK with a fallback whose vertical metrics are
		// taller than the requested Latin/default face. Explicit author line
		// heights keep their specified leading, including negative leading.
		if(display==display_inline_text && inline_height.css_value.is_predefined())
		{
			const auto text=item_text(lbi.get());
			if(!text.empty())
			{
				text_language_scope scope(container, lbi->get_el()->src_el()->language());
				const auto metrics=container->text_line_metrics(
					text,lbi->get_el()->css().get_font(),css_fm);
				if(metrics.first+metrics.second>0)
				{
					run_ascent=metrics.first;
					run_descent=metrics.second;
				}
			}
		}
        const auto ink_bottom=is_one_of(display,display_inline_text,display_inline,display_ruby)
            ? bl+run_descent : item_bottom;
        // Aligned subtrees have their own local baseline and are conservative.
        if(!is_top_bottom_box && !current_context.start_lbi)
            occupied_bottom=std::max(occupied_bottom,ink_bottom);
		if (is_one_of(lbi->get_el()->css().get_display(), display_inline_text, display_inline))
		{
			const auto& fm = lbi->get_el()->css().get_font_metrics();
			const pixel_t used_height=inline_height.css_value.is_predefined()
				? std::max(inline_height.computed_value,run_ascent+run_descent)
				: inline_height.computed_value;
			const pixel_t leading = (used_height-run_ascent-run_descent)/2;
			item_top = bl-run_ascent-leading;
			item_bottom = bl+run_descent+leading;
			// Use author leading first; extend only a tight line whose emphasis
			// ink would otherwise collide with its neighbor.
			if (fm.emphasis_height > 0)
			{
				if (fm.emphasis_under)
					item_bottom = std::max(item_bottom, bl + fm.descent + fm.emphasis_height);
				else
					item_top = std::min(item_top, bl - fm.ascent - fm.emphasis_height);
			}
		}
		if (is_top_bottom_box)
		{
			register_aligned_group(lbi.get());
			lbi->add_item_height(item_top, item_bottom);
		} else if (current_context.start_lbi)
		{
			current_context.start_lbi->add_item_height(item_top, item_bottom);
		} else
		{
			line_top = std::min(line_top, item_top);
			line_bottom = std::max(line_bottom, item_bottom);
		}

		if (lbi->get_type() == line_box_item::type_inline_end)
		{
			if(!contexts.empty())
			{
				current_context = contexts.back();
				contexts.pop_back();
			}
		}
	}

	// Top/bottom groups are independent aligned subtrees. Their individual
	// heights matter, not the union of unrelated local baselines.
	auto max_group_height = [](const std::vector<line_box_item*>& groups) {
		pixel_t height = 0;
		for (const auto* group : groups)
			height = std::max(height, group->get_items_bottom() - group->get_items_top());
		return height;
	};
    // Existing top padding can contain first-line annotations. Do not bake
    // extra leading into the atomic ruby box and then count it a second time.
    line_top=std::min(line_top,annotation_top+m_annotation_over_space);
    line_bottom=std::max(line_bottom,annotation_bottom);
	const pixel_t ordinary_height = line_bottom - line_top;
	const pixel_t bottom_height = max_group_height(bottom_aligned_groups);
	m_height = std::max({ordinary_height, max_group_height(top_aligned_groups), bottom_height});
	// If both top and bottom groups exceed the strut, CSS 2.2 permits multiple
	// baseline solutions. Grow upward for bottom groups and downward for top.
	line_top -= std::max(pixel_t(0), bottom_height - ordinary_height);
	const pixel_t top_shift = -line_top;
	m_baseline = m_height + line_top;
    m_bottom_clearance=top_aligned_groups.empty() && bottom_aligned_groups.empty()
        ? std::max(pixel_t(0),m_height+line_top-std::max(occupied_bottom,annotation_bottom)) : 0;

	struct inline_item_box
	{
		std::shared_ptr<render_item> element;
		position box;
		pixel_t right = 0;

		inline_item_box() = default;
		explicit inline_item_box(const std::shared_ptr<render_item>& el) : element(el) {}
	};

	std::list<inline_item_box> inlines;

	contexts.clear();

	current_context.baseline = 0;
	current_context.fm = m_font_metrics;
	current_context.start_lbi = nullptr;
	//int va_top_bottom = 0;

	// Second pass:
	// 1. Vertical align top/bottom
	// 2. Apply relative shift
	// 3. Calculate inline boxes
    // Decoration origins follow inline fragments, not the leaf font. Keep
    // their initial baselines before descendant vertical-align is applied.
    // Each text box receives relative offsets, so later placement is free to
    // move the entire formatting context without adjusting this metadata.
    std::vector<text_decoration_fragment> decoration_context;
    std::vector<std::vector<text_decoration_fragment>> decoration_stack;
    std::map<uint_ptr, std::pair<pixel_t, pixel_t>> decoration_metrics;
    std::vector<std::pair<std::shared_ptr<render_item>, std::size_t>> decoration_spans;
    auto origin_fragment = [](const css_properties* origin, pixel_t baseline) {
        text_decoration_fragment fragment;
        fragment.origin = reinterpret_cast<uint_ptr>(origin);
        fragment.font = fragment.strike_font = origin->get_font();
        fragment.color = origin->get_color();
        fragment.baseline_offset = baseline; // absolute within this line until attached
        fragment.ascent = origin->get_font_metrics().ascent;
        fragment.descent = origin->get_font_metrics().descent;
        return fragment;
    };
    if (m_owner_css) for (const auto* origin : m_owner_css->decoration_origins())
        decoration_context.push_back(origin_fragment(origin, m_top + top_shift));
    auto append_decoration_edge = [&](const line_box_item& item) {
        if (item.get_el()->css().get_display() != display_inline || item.width() <= 0) return;
        text_decoration_span span;
        span.box = position(item.left(), item.top(), item.width(), item.height());
        const auto& edge_css = item.get_el()->css();
        const auto own_origin = reinterpret_cast<uint_ptr>(&edge_css);
        const auto edge_baseline = item.top() + item.height() - edge_css.get_font_metrics().descent;
        for (auto fragment : decoration_context)
        {
            // Its own margin/border/padding is outside the decorating box's
            // content. Ancestor decorations do cross this descendant's edges.
            if (fragment.origin == own_origin) continue;
            auto& metrics = decoration_metrics[fragment.origin];
            metrics.first = std::max(metrics.first, fragment.ascent);
            metrics.second = std::max(metrics.second, fragment.descent);
            if (std::abs(edge_baseline - fragment.baseline_offset) < .01f)
            {
                metrics.first = std::max(metrics.first, edge_css.get_font_metrics().ascent);
                metrics.second = std::max(metrics.second, edge_css.get_font_metrics().descent);
            }
            fragment.baseline_offset -= span.box.y;
            fragment.skip_ink = edge_css.get_text_decoration_skip_ink();
            span.fragments.push_back(fragment);
        }
        if (span.fragments.empty()) return;
        auto& spans = item.get_el()->decoration_spans();
        decoration_spans.emplace_back(item.get_el(), spans.size());
        spans.push_back(std::move(span));
    };
    for (const auto& lbi : m_items)
    {
		if(is_one_of(lbi->get_type(), line_box_item::type_inline_start, line_box_item::type_inline_continue))
		{
			contexts.push_back(current_context);
			current_context.fm = lbi->get_el()->css().get_font_metrics();

			if(lbi->get_el()->css().get_vertical_align() == va_top)
			{
				current_context.baseline = m_top - lbi->get_items_top();
				current_context.start_lbi = lbi.get();
			} else if(lbi->get_el()->css().get_vertical_align() == va_bottom)
			{
				current_context.baseline = m_top + m_height - lbi->get_items_bottom();
				current_context.start_lbi = lbi.get();
			}
		}

		if(is_one_of(lbi->get_el()->css().get_vertical_align(), va_top, va_bottom) && lbi->get_type() == line_box_item::type_text_part)
		{
			if(lbi->get_el()->css().get_vertical_align() == va_top)
			{
				lbi->pos().y = m_top + lbi->get_el()->content_offset_top();
			} else
			{
				lbi->pos().y = m_top + m_height - (lbi->bottom() - lbi->top()) + lbi->get_el()->content_offset_top();
			}
		} else if(current_context.start_lbi)
		{
			// First pass already aligned each descendant inside this subtree.
			lbi->pos().y += current_context.baseline;
		} else
		{
			// move element to the correct position
			lbi->pos().y += m_top + top_shift;
		}

        const auto& item_css = lbi->get_el()->css();
        if (lbi->get_type() == line_box_item::type_inline_start)
            lbi->get_el()->clear_inline_boxes();
        if (is_one_of(lbi->get_type(), line_box_item::type_inline_start, line_box_item::type_inline_continue))
        {
            decoration_stack.push_back(decoration_context);
            const auto inline_baseline = lbi->pos().y + lbi->height() - item_css.get_font_metrics().descent;
            // Strike-through may adapt to baseline-aligned descendant sizes.
            // Sup/sub/text-top etc. must retain their parent's strike metrics.
            for (auto& fragment : decoration_context)
                if (item_css.get_vertical_align() == va_baseline && item_css.get_vertical_align_shift() == 0 &&
                    std::abs(inline_baseline - fragment.baseline_offset) < .01f)
                    fragment.strike_font = item_css.get_font();
            const auto& origins = item_css.decoration_origins();
            if (std::find(origins.begin(), origins.end(), &item_css) != origins.end() &&
                std::none_of(decoration_context.begin(), decoration_context.end(), [&](const auto& fragment) {
                    return fragment.origin == reinterpret_cast<uint_ptr>(&item_css);
                }))
                decoration_context.push_back(origin_fragment(&item_css, inline_baseline));
        }
        if (is_one_of(lbi->get_type(), line_box_item::type_inline_start, line_box_item::type_inline_end))
            append_decoration_edge(*lbi);
        if (lbi->get_type() == line_box_item::type_text_part && item_css.get_display() == display_inline_text)
        {
            auto fragments = decoration_context;
            const auto text_parent = lbi->get_el()->src_el()->parent();
            for (auto& fragment : fragments)
            {
                auto& metrics = decoration_metrics[fragment.origin];
                metrics.first = std::max(metrics.first, fragment.ascent);
                metrics.second = std::max(metrics.second, fragment.descent);
                const auto baseline = lbi->pos().y + item_css.get_font_metrics().height -
                    item_css.get_font_metrics().descent;
                // Keep the whole line clear of baseline-aligned larger faces,
                // without letting raised/lowered descendants distort it.
                if (std::abs(baseline - fragment.baseline_offset) < .01f)
                {
                    metrics.first = std::max(metrics.first, item_css.get_font_metrics().ascent);
                    metrics.second = std::max(metrics.second, item_css.get_font_metrics().descent);
                }
                fragment.baseline_offset -= lbi->pos().y;
                if (text_parent) fragment.skip_ink = text_parent->css().get_text_decoration_skip_ink();
            }
            lbi->get_el()->text_decorations(std::move(fragments));
        }

        // Inline start/continue/end share one render item. Applying at every
        // endpoint (and every wrapped continuation) accumulates the same CSS
        // relative offset repeatedly. Its subtree needs exactly one offset.
        if (lbi->get_type() == line_box_item::type_inline_start && item_css.get_display() == display_inline &&
            item_css.get_position() == element_position_relative)
        {
            // Flattened inline coordinates live in its children and m_boxes.
            // m_pos carries only this subtree's relative translation. Reset
            // it when intrinsic/table/ruby layout repeats the same flow.
            lbi->get_el()->pos().x = lbi->get_el()->pos().y = 0;
        }
        if (is_one_of(lbi->get_type(), line_box_item::type_text_part, line_box_item::type_inline_start))
            lbi->get_el()->apply_relative_shift(containing_block_size);

		// Calculate and push inline box into the render item element. Bidi can
		// move a logically later descendant away from the visual right edge, so
		// retain the maximum painted edge for open fragments instead of relying
		// on m_items.back().
		if(lbi->get_type() == line_box_item::type_inline_start || lbi->get_type() == line_box_item::type_inline_continue)
		{
			inlines.emplace_back(lbi->get_el());
			// Decoration fragments are border boxes, not margin boxes. Horizontal
			// margins exist only at actual inline endpoints, never continuations.
			const auto& margins = lbi->get_el()->get_margins();
			inlines.back().box.x = lbi->left() +
				(lbi->get_type() == line_box_item::type_inline_start ? margins.left : 0);
			inlines.back().box.y = lbi->top() - lbi->get_el()->content_offset_top() + margins.top;
			inlines.back().box.height = lbi->bottom() - lbi->top() + lbi->get_el()->content_offset_height() -
				margins.top - margins.bottom;
			inlines.back().right = lbi->right();
		}
		for (auto& inline_box : inlines)
			inline_box.right = std::max(inline_box.right, lbi->right());

		if(lbi->get_type() == line_box_item::type_inline_end)
		{
			if (!decoration_stack.empty())
			{
				decoration_context = std::move(decoration_stack.back());
				decoration_stack.pop_back();
			}
			if(!inlines.empty())
			{
				inlines.back().box.width = inlines.back().right - inlines.back().box.x -
					lbi->get_el()->get_margins().right;
				inlines.back().element->add_inline_box(inlines.back().box);
				inlines.pop_back();
			}
			if(!contexts.empty())
			{
				current_context = contexts.back();
				contexts.pop_back();
			}
		}
    }

	if (!decoration_metrics.empty()) for (const auto& lbi : m_items)
		if (lbi->get_type() == line_box_item::type_text_part && lbi->get_el()->css().get_display() == display_inline_text)
			for (auto& fragment : lbi->get_el()->text_decorations())
			{
				const auto& metrics = decoration_metrics.at(fragment.origin);
				fragment.ascent = metrics.first;
				fragment.descent = metrics.second;
			}

    for (const auto& span : decoration_spans)
    {
        for (auto& fragment : span.first->decoration_spans()[span.second].fragments)
        {
            const auto& metrics = decoration_metrics.at(fragment.origin);
            fragment.ascent = metrics.first;
            fragment.descent = metrics.second;
        }
    }

	for(auto iter = inlines.rbegin(); iter != inlines.rend(); ++iter)
	{
		iter->box.width = iter->right - iter->box.x;
		iter->element->add_inline_box(iter->box);

		ret_items.emplace_front(std::unique_ptr<line_box_item>(new lbi_continue(iter->element)));
	}

	return ret_items;
}

std::shared_ptr<litehtml::render_item> litehtml::line_box::get_first_text_part() const
{
	for(const auto & item : m_items)
	{
		if(item->get_type() == line_box_item::type_text_part)
		{
			return item->get_el();
		}
	}
	return nullptr;
}


std::shared_ptr<litehtml::render_item> litehtml::line_box::get_last_text_part() const
{
	for(auto iter = m_items.rbegin(); iter != m_items.rend(); iter++)
	{
		if((*iter)->get_type() == line_box_item::type_text_part)
		{
			return (*iter)->get_el();
		}
	}
	return nullptr;
}


// BookCore: move the complete trailing no-break group, not just punctuation.
std::list<std::unique_ptr<litehtml::line_box_item>> litehtml::line_box::detach_unbreakable_tail()
{
	std::list<std::unique_ptr<line_box_item>> result;
	auto boundary = m_items.end();
	for (auto it = m_items.end(); it != m_items.begin(); )
	{
		--it;
		if ((*it)->get_type() == line_box_item::type_text_part && (*it)->break_before)
		{
			boundary = it;
			break;
		}
	}
	if (boundary == m_items.end()) return result;
	bool preceding_text = false;
	for (auto it = m_items.begin(); it != boundary; ++it)
		if ((*it)->get_type() == line_box_item::type_text_part &&
			!(*it)->get_el()->src_el()->is_space()) preceding_text = true;
	if (!preceding_text) return result; // Entire line is an indivisible run.
	for (auto it = boundary; it != m_items.end(); ++it)
		m_width -= std::max(pixel_t(0), (*it)->width() - (*it)->ruby_overlap_before);
	result.splice(result.end(), m_items, boundary, m_items.end());
	return result;
}

bool litehtml::line_box::can_hold(const std::unique_ptr<line_box_item>& item, white_space ws)
{
    if(!item->get_el()->src_el()->is_inline()) return false;

	if(item->get_type() == line_box_item::type_text_part)
	{
		// force new line on floats clearing
		if (item->get_el()->src_el()->is_break() && item->get_el()->css().get_clear() != clear_none)
		{
			return false;
		}

		auto last_el = get_last_text_part();
		// If a following conditional boundary is eventually selected, its hyphen
		// must fit on this line too. Reserving it while considering this fragment
		// makes the greedy breaker fall back to the preceding valid opportunity
		// instead of appending a glyph after the line is already full.
		const auto hyphen_reserve = item->conditional_hyphen_after_width;
		const auto full_item_width = std::max(item->width(), item->unbreakable_width) + hyphen_reserve;
		const auto trimmed_item_width = std::max(soft_end_width(*item),
			std::max(pixel_t(0), item->unbreakable_width - item->unbreakable_end_trim)) + hyphen_reserve;

		// the first word is always can be hold
		if(!last_el)
		{
			// An inline-start marker may have opened this line beside a
			// float before the first text group's width was known.
			const auto available = m_right - m_left;
			if (fits_inline_width(full_item_width, available)) return true;
			if (trimmed_item_width < full_item_width && fits_inline_width(trimmed_item_width, available))
			{
				m_conditional_end_trim = true;
				return true;
			}
			return false;
		}

		// force new line if the last placed element was line break
		// Skip If the break item is float clearing
		if (last_el && last_el->src_el()->is_break() && last_el->css().get_clear() == clear_none)
		{
			return false;
		}

		// line break should stay in current line box
		if (item->get_el()->src_el()->is_break())
		{
			return true;
		}

		if (ws == white_space_nowrap || ws == white_space_pre ||
			(ws == white_space_pre_wrap && item->get_el()->src_el()->is_space()))
		{
			return true;
		}
		// BookCore: trailing collapsible spaces are trimmed by finish(). Do
		// not split a nowrap span prematurely just because its space overflows.
		if (item->get_el()->src_el()->is_white_space()) return true;

		const auto ruby_overlap = ruby_overlap_for(*item);
		const auto needed = m_width + std::max(pixel_t(0), full_item_width - ruby_overlap);
		const auto trimmed_needed = m_width + std::max(pixel_t(0), trimmed_item_width - ruby_overlap);
		const auto available = m_right - m_left;
		if (!fits_inline_width(needed, available) &&
			trimmed_item_width < full_item_width && fits_inline_width(trimmed_needed, available))
		{
			m_conditional_end_trim = true;
			return true;
		}
		if (!fits_inline_width(needed, available))
		{
			return false;
		}
	}

    return true;
}

bool litehtml::line_box::have_last_space()  const
{
	auto last_el = get_last_text_part();
	if(last_el)
	{
		return last_el->src_el()->is_white_space() || last_el->src_el()->is_break();
	}
	return false;
}

bool litehtml::line_box::is_empty() const
{
    if(m_items.empty()) return true;
	if(m_items.size() == 1 &&
		m_items.front()->get_el()->src_el()->is_break() &&
		m_items.front()->get_el()->src_el()->css().get_clear() != clear_none)
	{
		return true;
	}
    for (const auto& el : m_items)
    {
		if(el->get_type() == line_box_item::type_text_part)
		{
			if (!el->get_el()->skip() || el->get_el()->src_el()->is_break())
			{
				return false;
			}
		}
    }
    return true;
}

litehtml::pixel_t litehtml::line_box::baseline() const
{
    return m_baseline;
}

litehtml::pixel_t litehtml::line_box::top_margin() const
{
    return 0;
}

litehtml::pixel_t litehtml::line_box::bottom_margin() const
{
    return 0;
}

void litehtml::line_box::y_shift( pixel_t shift )
{
	m_top += shift;
	for (auto& el : m_items)
	{
		el->y_shift(shift);
	}
}

bool litehtml::line_box::is_break_only() const
{
    if(m_items.empty()) return false;

	bool break_found = false;

	for (auto iter = m_items.rbegin(); iter != m_items.rend(); iter++)
	{
		if((*iter)->get_type() == line_box_item::type_text_part)
		{
			if((*iter)->get_el()->src_el()->is_break())
			{
				break_found = true;
			} else if(!(*iter)->get_el()->skip())
			{
				return false;
			}
		}
	}
	return break_found;
}

std::list< std::unique_ptr<litehtml::line_box_item> > litehtml::line_box::new_width( pixel_t left, pixel_t right)
{
	std::list< std::unique_ptr<line_box_item> > ret_items;
    pixel_t add = left - m_left;
    if(add != 0)
    {
		m_left	= left;
		m_right	= right;
        m_width = 0;
        auto remove_begin = m_items.end();
		auto i = m_items.begin();
		i++;
		while (i != m_items.end())
        {
            if(!(*i)->get_el()->skip())
            {
				const auto contribution = std::max(pixel_t(0),
					(*i)->width() - (*i)->ruby_overlap_before);
                if(!fits_inline_width(m_width + contribution, m_right - m_left))
                {
                    remove_begin = i;
                    break;
                }
				(*i)->pos().x += add;
				m_width += contribution;
            }
			i++;
        }
        if(remove_begin != m_items.end())
        {
			while(remove_begin != m_items.end())
			{
				ret_items.emplace_back(std::move(*remove_begin));
			}
            m_items.erase(remove_begin, m_items.end());
        }
    }
	return ret_items;
}
