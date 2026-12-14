#include "render_block.h"
#include "formatting_context.h"
#include "render_inline_context.h"
#include "render_block_context.h"
#include "render_multicol.h"
#include "document.h"
#include "document_container.h"
#include "html_tag.h"
#include "types.h"
#include <charconv>
#include <cstring>
#include <optional>

namespace {
std::optional<int> integer_attribute(const litehtml::element::ptr& element, const char* name)
{
	const char* raw = element->get_attr(name);
	if(!raw || !*raw) return std::nullopt;
	int value = 0;
	const char* end = raw + std::strlen(raw);
	auto parsed = std::from_chars(raw, end, value);
	if(parsed.ec != std::errc() || parsed.ptr != end) return std::nullopt;
	return value;
}
}

litehtml::rendered_width litehtml::render_item_block::place_float(const std::shared_ptr<render_item>& el, pixel_t top,
																  const containing_block_context& self_size,
																  formatting_context*			  fmt_ctx)
{
	pixel_t line_top		   = fmt_ctx->get_cleared_top(el, top);
	pixel_t line_left = 0;

	auto nv = el->render(line_left, line_top, self_size.new_width(self_size.render_width), fmt_ctx);
	if(nv.natural_width < el->width() && el->src_el()->css().get_width().is_predefined())
	{
		el->render(line_left, line_top, self_size.new_width(nv.natural_width), fmt_ctx);
	}

	formatting_context::new_position new_pos;
	formatting_context::el_position	 el_pos;
	el_pos.el_pos			= el->pos();
	el_pos.el_pos		   += el->get_margins();
	el_pos.el_pos		   += el->get_paddings();
	el_pos.el_pos		   += el->get_borders();
	el_pos.container_width	= self_size.render_width;
	if(el->src_el()->css().get_float() == float_left)
	{
		new_pos = fmt_ctx->place_to_left(el_pos);
	} else if(el->src_el()->css().get_float() == float_right)
	{
		el->pos().x		= self_size.render_width - el_pos.el_pos.width + el->content_offset_left();
		el_pos.el_pos.x = self_size.render_width - el_pos.el_pos.width;
		new_pos			= fmt_ctx->place_to_right(el_pos);
	}
	nv.min_width = nv.natural_width;
	if(new_pos.found)
	{
		el->pos().x = new_pos.left + el->content_offset_left();
		el->pos().y = new_pos.top + el->content_offset_top();
	}
	nv.natural_width = self_size.render_width - new_pos.width + nv.natural_width;
	fmt_ctx->add_float(el, nv.min_width, self_size.context_idx);
	fix_line_width(el->src_el()->css().get_float(), self_size, fmt_ctx);

	return nv;
}

std::shared_ptr<litehtml::render_item> litehtml::render_item_block::init()
{
    std::shared_ptr<render_item> ret;

    // Initialize indexes for list items
    if(src_el()->css().get_display() == display_list_item && src_el()->css().get_list_style_type() >= list_style_type_armenian)
    {
        if (auto p = src_el()->parent())
        {
			const bool reversed = p->get_attr("reversed") != nullptr;
			const int step = reversed ? -1 : 1;
			int val = integer_attribute(p, "start").value_or(1);
			if(reversed && !integer_attribute(p, "start"))
			{
				val = 0;
				for(const auto& child : p->children())
					if(child->css().get_display() == display_list_item) ++val;
			}
			for(const auto &child : p->children())
			{
				if(child->css().get_display() != display_list_item) continue;
				if(auto explicit_value = integer_attribute(child, "value")) val = *explicit_value;
				if (child == src_el())
				{
					src_el()->set_attr("list_index", std::to_string(val).c_str());
					break;
				}
				val += step;
			}
        }
    }
    // Split inline blocks with box blocks inside
    auto iter = m_children.begin();
    while (iter != m_children.end())
    {
        const auto& el = *iter;
        if(el->src_el()->css().get_display() == display_inline && !el->children().empty())
        {
            auto split_el = el->split_inlines();
            if(std::get<0>(split_el))
            {
                iter = m_children.erase(iter);
                iter = m_children.insert(iter, std::get<2>(split_el));
                iter = m_children.insert(iter, std::get<1>(split_el));
                iter = m_children.insert(iter, std::get<0>(split_el));

                std::get<0>(split_el)->parent(shared_from_this());
                std::get<1>(split_el)->parent(shared_from_this());
                std::get<2>(split_el)->parent(shared_from_this());
                continue;
            }
        }
        ++iter;
    }

    bool has_block_level = false;
	bool has_inlines = false;
    for (const auto& el : m_children)
    {
		if(!el->src_el()->is_float())
		{
			if (el->src_el()->is_block_box())
			{
				has_block_level = true;
			} else if (el->src_el()->is_inline())
			{
				has_inlines = true;
			}
		}
        if(has_block_level && has_inlines)
            break;
    }
	const bool multicol = src_el()->css().has_columns();
	if(multicol) has_block_level = true;
    if(has_block_level)
    {
		ret = multicol ? std::static_pointer_cast<render_item>(std::make_shared<render_item_multicol>(src_el())) :
			std::static_pointer_cast<render_item>(std::make_shared<render_item_block_context>(src_el()));
        ret->parent(parent());

        auto doc = src_el()->get_document();
        decltype(m_children) new_children;
        decltype(m_children) inlines;
        bool not_ws_added = false;
        for (const auto& el : m_children)
        {
            if(el->src_el()->is_inline())
            {
                inlines.push_back(el);
                if(!el->src_el()->is_white_space())
                    not_ws_added = true;
            } else
            {
                if(not_ws_added)
                {
                    auto anon_el = std::make_shared<html_tag>(src_el());
                    auto anon_ri = std::make_shared<render_item_block>(anon_el);
                    for(const auto& inl : inlines)
                    {
                        anon_ri->add_child(inl);
                    }

                    not_ws_added = false;
                    new_children.push_back(anon_ri);
                    anon_ri->parent(ret);
                }
                new_children.push_back(el);
                el->parent(ret);
                inlines.clear();
            }
        }
        if(!inlines.empty() && not_ws_added)
        {
            auto anon_el = std::make_shared<html_tag>(src_el());
            auto anon_ri = std::make_shared<render_item_block>(anon_el);
            for(const auto& inl : inlines)
            {
                anon_ri->add_child(inl);
            }

            new_children.push_back(anon_ri);
            anon_ri->parent(ret);
        }
        ret->children() = new_children;
    }

    if(!ret)
    {
        ret = std::make_shared<render_item_inline_context>(src_el());
        ret->parent(parent());
        ret->children() = children();
        for (const auto &el: ret->children())
        {
            el->parent(ret);
        }
    }

    ret->src_el()->add_render(ret);

    for(auto& el : ret->children())
    {
        el = el->init();
	}

	return ret;
}

bool litehtml::render_item_block::pending_normal_flow_position(position& out) const
{
	if(!m_preview_active || css().get_display() != display_block || css().has_columns() ||
	   css().get_position() != element_position_static || css().get_float() != float_none ||
	   css().get_clear() != clear_none || css().get_overflow() != overflow_visible ||
	   (!is_root() && !src_el()->is_body() && src_el()->is_block_formatting_context())) return false;
	// Decorations with an unfinished extent (including solid backgrounds with
	// bottom corners) must wait for this block to return to its parent's frontier.
	const auto& bg = css().get_bg();
	if((!is_root() && !src_el()->is_body() && bg.m_color.alpha != 0) ||
	   std::any_of(bg.m_image.begin(), bg.m_image.end(), [](const auto& i) { return !i.is_empty(); }) ||
	   !css().get_box_shadows().empty() || css().get_outline().width.val() != 0 ||
	   m_borders.left != 0 || m_borders.right != 0 || m_borders.top != 0 || m_borders.bottom != 0)
		return false;
	// The existing normal-flow loop has already determined the input origin.
	// First-child margins, however, propagate only as the nested calls return.
	const auto pending_margin = [](const auto& self, const render_item& item) -> pixel_t {
		pixel_t value = item.get_margins().top;
		if(!item.collapse_top_margin()) return value;
		for(const auto& child : item.children()) {
			const auto position = child->css().get_position();
			if(child->css().get_display() == display_none ||
			   position == element_position_absolute || position == element_position_fixed ||
			   child->css().get_float() != float_none) continue;
			if(child->src_el()->is_block_box() && child->css().get_clear() == clear_none)
				value = std::max(value, self(self, *child));
			break;
		}
		return value;
	};
	out = m_preview_origin;
	out.x += content_offset_left();
	out.y += pending_margin(pending_margin, *this) + m_padding.top + m_borders.top;
	// Parent auto-margin placement also happens after this block returns. Use
	// the exact same available-width arithmetic, without modifying the margins.
	if(!is_root()) {
		const auto& margins = css().get_margins();
		const pixel_t available = m_preview_parent_width - out.width -
			m_padding.left - m_padding.right - m_borders.left - m_borders.right;
		if(margins.left.is_predefined()) {
			out.x -= m_margins.left;
			out.x += margins.right.is_predefined() ? std::max(0.f, available / 2) :
				std::max(0.f, available - m_margins.right);
		}
	}
	return true;
}

litehtml::rendered_width litehtml::render_item_block::_render(pixel_t x, pixel_t y,
															  const containing_block_context& containing_block_size,
															  formatting_context* fmt_ctx, bool second_pass)
{
	containing_block_context self_size = calculate_containing_block_context(containing_block_size);
	// Request-local active-call state, never retained by a scene/cache. The
	// guard also clears it when preview cancellation unwinds the render stack.
	m_preview_origin = position(x, y, self_size.render_width, 0);
	m_preview_parent_width = containing_block_size.float_available_width.value_or(containing_block_size.width.value);
	m_preview_active = !second_pass &&
		!(containing_block_size.size_mode & containing_block_context::size_mode_content) &&
		self_size.height.type == containing_block_context::cbc_value_type_auto &&
		self_size.min_height.type == containing_block_context::cbc_value_type_none &&
		self_size.max_height.type == containing_block_context::cbc_value_type_none &&
		(self_size.min_width.type == containing_block_context::cbc_value_type_none ||
		 self_size.render_width >= self_size.min_width) &&
		(self_size.max_width.type == containing_block_context::cbc_value_type_none ||
		 self_size.render_width <= self_size.max_width);
	struct preview_guard { bool& active; ~preview_guard() { active = false; } } guard{m_preview_active};

    //*****************************************
    // Render content
    //*****************************************
	auto [ret_width, ret_min_width] = _render_content(x, y, second_pass, self_size, fmt_ctx);
	//*****************************************

	if (src_el()->css().get_display() == display_list_item)
	{
		if(m_pos.height == 0)
		{
			m_pos.height = css().line_height().computed_value;
		}
	}

	bool requires_rerender = false;		// when true, the second pass for content rendering is required

	// Set block width
	if(!(containing_block_size.size_mode & containing_block_context::size_mode_content))
	{
		if(self_size.width.type == containing_block_context::cbc_value_type_absolute)
		{
			ret_width = m_pos.width = self_size.render_width;
		} else
		{
			m_pos.width = self_size.render_width;
		}
	} else
	{
		m_pos.width = ret_width;
		if(self_size.width.type == containing_block_context::cbc_value_type_absolute && ret_width > self_size.width)
		{
			ret_width = self_size.width;
		}
	}

	// Fix width with max-width attribute
	if(self_size.max_width.type != containing_block_context::cbc_value_type_none)
	{
		if(m_pos.width > self_size.max_width)
		{
			m_pos.width = self_size.max_width;
			requires_rerender = true;
		}
	}

	// Fix width with min-width attribute
	if(self_size.min_width.type != containing_block_context::cbc_value_type_none)
	{
		if(m_pos.width < self_size.min_width)
		{
			m_pos.width = self_size.min_width;
			requires_rerender = true;
		}
	} else if(m_pos.width < 0)
	{
		m_pos.width = 0;
	}

	// re-render content with new width if required
	if (requires_rerender && !second_pass && !is_root())
	{
		if(src_el()->is_block_formatting_context())
		{
			fmt_ctx->clear_floats(-1);
		} else
		{
			fmt_ctx->clear_floats(self_size.context_idx);
		}

		_render_content(x, y, true, self_size.new_width(m_pos.width), fmt_ctx);
	}

	// Set block height
	if (self_size.height.type != containing_block_context::cbc_value_type_auto &&
	    !(containing_block_size.size_mode & containing_block_context::size_mode_content))
	{
		// TODO: Something wrong here
		// Percentage height from undefined containing block height is usually <= 0
		if(self_size.height.type == containing_block_context::cbc_value_type_percentage)
		{
			if (self_size.height > 0)
			{
				m_pos.height = self_size.height;
			}
		} else
		{
			m_pos.height = self_size.height;
		}
		m_pos.height -= box_sizing_height();
	} else if (src_el()->is_block_formatting_context())
	{
		// add the floats' height to the block height
		pixel_t floats_height = fmt_ctx->get_floats_height();
		if (floats_height > m_pos.height)
		{
			m_pos.height = floats_height;
		}
	}
	if(containing_block_size.size_mode & containing_block_context::size_mode_content)
	{
		if(self_size.height.type == containing_block_context::cbc_value_type_absolute)
		{
			if(m_pos.height > self_size.height)
			{
				m_pos.height = self_size.height;
			}
		}
	}

	// Fix height with min-height attribute
	if(self_size.min_height.type != containing_block_context::cbc_value_type_none)
	{
		if(m_pos.height < self_size.min_height)
		{
			m_pos.height = self_size.min_height;
		}
	} else if(m_pos.height < 0)
	{
		m_pos.height = 0;
	}

	// Fix width with max-width attribute
	if(self_size.max_height.type != containing_block_context::cbc_value_type_none)
	{
		if(m_pos.height > self_size.max_height)
		{
			m_pos.height = self_size.max_height;
		}
	}

    // calculate the final position
    m_pos.move_to(x, y);
    m_pos.x += content_offset_left();
    m_pos.y += content_offset_top();

    if (src_el()->css().get_display() == display_list_item)
    {
        string list_image = src_el()->css().get_list_style_image();
        if (!list_image.empty())
        {
            size sz;
            string list_image_baseurl = src_el()->css().get_list_style_image_baseurl();
            src_el()->get_document()->container()->get_image_size(list_image.c_str(), list_image_baseurl.c_str(), sz);
            if (m_pos.height < sz.height)
            {
				m_pos.height = sz.height;
			}
		}
	}

	rendered_width ret;
	ret.natural_width = ret_width + content_offset_width();
	if(css().get_overflow() > overflow_visible && css().get_width().is_predefined() &&
	   css().get_display() != display_table_cell)
	{
		ret.min_width = content_offset_left() + content_offset_right();
	} else
	{
		if(css().get_width().is_predefined())
		{
			ret.min_width = ret_min_width + content_offset_width();
		} else
		{
			ret.min_width = width();
		}
	}

	// Float placement uses the returned minimum width before a narrowed pass.
	// An overflow BFC can clip its text, but not shrink below author min-width.
	if(self_size.min_width.type != containing_block_context::cbc_value_type_none)
		ret.min_width = std::max(ret.min_width, self_size.min_width.value + content_offset_width());
	return ret;
}
