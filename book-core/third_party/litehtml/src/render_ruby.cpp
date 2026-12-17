#include "render_ruby.h"
#include "render_block.h"
#include "render_inline.h"
#include "html_tag.h"
#include "document.h"
#include "document_container.h"
#include <algorithm>
#include <cmath>
#include <limits>

using namespace litehtml;

namespace {
std::uint32_t utf8_codepoint_at(const string& text, std::size_t offset)
{
    if(offset>=text.size()) return 0;
    const auto first=static_cast<unsigned char>(text[offset]);
    if(first<0x80) return first;
    const int count=(first&0xe0)==0xc0 ? 2 : (first&0xf0)==0xe0 ? 3 : 4;
    std::uint32_t value=first&(count==2 ? 0x1f : count==3 ? 0x0f : 0x07);
    for(int i=1;i<count && offset+static_cast<std::size_t>(i)<text.size();i++)
        value=(value<<6)|(static_cast<unsigned char>(text[offset+i])&0x3f);
    return value;
}

std::size_t utf8_previous(const string& text,std::size_t offset)
{
    if(!offset) return 0;
    --offset;
    while(offset && (static_cast<unsigned char>(text[offset])&0xc0)==0x80) --offset;
    return offset;
}

bool cjk_character(std::uint32_t value)
{
    return (value>=0x2e80 && value<=0xa4cf) ||
        (value>=0xac00 && value<=0xd7af) ||
        (value>=0xf900 && value<=0xfaff) ||
        (value>=0xfe30 && value<=0xfe4f) ||
        (value>=0xff66 && value<=0xff9f) ||
        (value>=0x20000 && value<=0x323af);
}

struct alignment_unit {
    std::shared_ptr<render_item> item;
    string text;
    std::size_t start=0;
};

void collect_alignment_units(const std::shared_ptr<render_item>& item,
    std::vector<alignment_unit>& units,string& logical)
{
    if(!item->is_visible()) return;
    if(item->css().get_display()==display_inline_text &&
        !item->src_el()->is_white_space()) {
        string text; item->src_el()->get_text(text);
        if(!text.empty()) {
            units.push_back({item,text,logical.size()});
            logical+=text;
        }
        return;
    }
    for(const auto& child:item->children()) collect_alignment_units(child,units,logical);
}

// CSS Ruby 1 section 4.3. Distribution uses ruby justification opportunities,
// not ordinary paragraph text-align. The default UA `text-justify:ruby` permits
// adjacent CJK units and centers Latin/Bopomofo when no opportunity exists.
bool distribute_row(const std::shared_ptr<render_item>& row,pixel_t available,int align)
{
    const pixel_t slack=available-row->width();
    if(slack<=.01f || align<2) return false;
    std::vector<alignment_unit> units;
    string logical;
    collect_alignment_units(row,units,logical);
    if(units.empty()) return false;
	const auto breaks=row->src_el()->get_document()->container()->line_breaks(
		logical, row->src_el()->css().get_line_break());
    std::vector<bool> opportunity(units.size(),false);
    std::size_t count=0;
    for(std::size_t i=1;i<units.size();i++) {
        const auto offset=units[i].start;
        const bool allowed=offset>0 && offset<logical.size() && breaks.size()==logical.size() &&
            breaks[offset-1] && cjk_character(utf8_codepoint_at(logical,utf8_previous(logical,offset))) &&
            cjk_character(utf8_codepoint_at(logical,offset));
        opportunity[i]=allowed;
        if(allowed) ++count;
    }
    // space-between with no ruby justification opportunity is center.
    if(align==2 && !count) return false;
    // CSS Ruby `space-around` uses half a character at each edge, then sends
    // the remaining expansion to normal CJK justification opportunities.
    // This is text justification, not flexbox distribution.
    const pixel_t inset=align==3
        ? (count ? std::min(slack/2,row->css().get_font_size()/2) : slack/2)
        : 0;
    const pixel_t step=count ? (slack-2*inset)/static_cast<pixel_t>(count) : 0;
    std::size_t passed=0;
    for(std::size_t i=0;i<units.size();i++) {
        if(opportunity[i]) ++passed;
        units[i].item->pos().x+=inset+step*static_cast<pixel_t>(passed);
    }
    // The anonymous row now occupies the complete ruby column. Its text can be
    // wider than the old natural content box after distribution, but is not an
    // overflow and must participate in painting/hit bounds as column content.
    row->pos().width+=slack;
    return true;
}

// Text font boxes include internal leading. Ruby touches the normalized em
// extents of the fonts actually used by each run, including fallback fonts.
std::pair<pixel_t,pixel_t> row_em(const std::shared_ptr<render_item>& row)
{
    pixel_t top=std::numeric_limits<pixel_t>::max(), bottom=-top;
    auto* container=row->src_el()->get_document()->container();
    const auto scale=container->device_pixel_ratio();
    std::function<void(const std::shared_ptr<render_item>&,pixel_t)> visit;
    visit=[&](const auto& item,pixel_t offset) {
        if(!item->is_visible()) return;
        const auto y=offset+item->pos().y;
        if(item->css().get_display()==display_inline_text && !item->src_el()->is_white_space()) {
            string text; item->src_el()->get_text(text);
            const auto& fm=item->css().get_font_metrics();
            text_language_scope scope(container, item->src_el()->language());
            const auto em=container->text_em(text,item->css().get_font(),fm);
            const auto baseline=y+item->pos().height-fm.descent;
            const auto ascent=std::min(fm.ascent,std::ceil(em.first*scale)/scale);
            const auto descent=std::min(fm.descent,std::ceil(em.second*scale)/scale);
            top=std::min(top,baseline-ascent); bottom=std::max(bottom,baseline+descent);
        } else if(item->src_el()->is_replaced()) {
            top=std::min(top,y-item->content_offset_top());
            bottom=std::max(bottom,y+item->height()-item->content_offset_top());
        } else for(const auto& child:item->children()) visit(child,y);
    };
    // Exclude the row's own position: these extents are row-local.
    for(const auto& child:row->children()) visit(child,0);
    if(top>bottom) return {0,row->height()};
    return {top,bottom};
}
}

std::shared_ptr<render_item> render_item_ruby::row(const element::ptr& owner,
    const std::list<std::shared_ptr<render_item>>& children)
{
    auto anonymous = std::make_shared<html_tag>(owner,
        "display:block;white-space:nowrap;text-indent:0;text-align:left");
    auto flow = std::make_shared<render_item_block>(anonymous);
    flow->parent(shared_from_this());
    for(const auto& child : children) { flow->add_child(child); child->parent(flow); }
    return flow->init();
}

std::shared_ptr<render_item> render_item_ruby::init()
{
    // Multi-segment ruby containers are represented by an anonymous inline
    // wrapper whose children are atomic base/annotation fragments. Those
    // fragments are already initialized while parsing the original container.
    if(m_fragment) {
        src_el()->add_render(shared_from_this());
        return shared_from_this();
    }
    auto warn = [&](const char* message) { src_el()->get_document()->container()->report_layout_warning(message); };
    std::list<std::shared_ptr<render_item>> bases;
    const auto original = m_children;
    // Preserve one ordinary collapsed source space at two touching ruby edges
    // for the parent flow; whitespace wholly inside a ruby column is ignored.
    // Moving the existing anonymous render item preserves its inherited font,
    // normal line breaking and line-edge trimming without changing the DOM.
    std::shared_ptr<render_item> trailing_boundary_space;
    if(!original.empty() && original.back()->src_el()->is_white_space())
        trailing_boundary_space = original.back();
    m_children.clear();
    m_segments.clear();
    m_line_break_text.clear();
    auto base_text = [&](const std::list<std::shared_ptr<render_item>>& items) {
        string text;
        for(const auto& item : items) item->src_el()->get_text(text);
        return text;
    };
    for(const auto& child : original)
    {
        const auto& el = child->src_el();
        if(el->css().get_display() == display_none) continue;
        // Ruby fixup ignores inter-element whitespace, including formatted XHTML
        // newlines around rb/rt. Whitespace inside an explicit base is preserved.
        if(el->is_white_space()) { if(!bases.empty()) bases.push_back(child); continue; }
        if(el->tag() == _id("rt"))
        {
            while(!bases.empty() && bases.back()->src_el()->is_white_space()) bases.pop_back();
            if(bases.empty()) warn("Ruby: annotation without a preceding base uses an empty base");
            segment pair;
            pair.line_break_text = base_text(bases);
            m_line_break_text += pair.line_break_text;
            pair.base = row(src_el(), bases);
            pair.annotation = row(el, {child});
            pair.annotation->set_ruby_annotation_context();
            m_segments.push_back(pair);
            bases.clear();
        }
        else
        {
            if(el->tag() == _id("rtc") || el->tag() == _id("rbc"))
                warn("Ruby: explicit level containers and spanning annotations pending");
            bases.push_back(child);
        }
    }
    while(!bases.empty() && bases.back()->src_el()->is_white_space()) bases.pop_back();
    if(!bases.empty()) {
        segment pair;
        pair.line_break_text = base_text(bases);
        m_line_break_text += pair.line_break_text;
        pair.base = row(src_el(), bases);
        m_segments.push_back(std::move(pair));
    }
    if(trailing_boundary_space) {
        auto outer=parent();
        if(outer) {
            auto& siblings=outer->children();
            auto here=std::find(siblings.begin(),siblings.end(),shared_from_this());
            if(here!=siblings.end()) {
                auto next=std::next(here);
                if(next!=siblings.end() && (*next)->src_el()->css().get_display()==display_ruby) {
                    const auto& next_source=(*next)->src_el()->children();
                    if(!next_source.empty() && next_source.front()->is_white_space()) {
                        m_boundary_space_after=true;
                        trailing_boundary_space->parent(outer);
                        siblings.insert(next,trailing_boundary_space);
                    }
                }
            }
        }
    }
    if(m_segments.size() > 1) {
        // CSS Ruby permits a break between adjacent ruby bases wherever their
        // base text permits one, but never between a base and its annotation.
        // An anonymous inline wrapper exposes each pair to the parent's normal
        // Unicode line-breaking pass without modifying the source DOM.
        auto anonymous = std::make_shared<html_tag>(src_el(), "display:inline");
        auto wrapper = std::make_shared<render_item_inline>(anonymous);
        wrapper->parent(parent());
        for(auto& pair : m_segments) {
            auto fragment = std::make_shared<render_item_ruby>(src_el());
            fragment->m_fragment = true;
            fragment->m_line_break_text = pair.line_break_text;
            fragment->m_segments.push_back(std::move(pair));
            const auto& owned = fragment->m_segments.front();
            fragment->m_children.push_back(owned.base);
            owned.base->parent(fragment);
            if(owned.annotation) {
                fragment->m_children.push_back(owned.annotation);
                owned.annotation->parent(fragment);
            }
            wrapper->add_child(fragment);
        }
        m_segments.clear();
        return wrapper->init();
    }
    for(const auto& pair : m_segments)
    {
        m_children.push_back(pair.base);
        if(pair.annotation) m_children.push_back(pair.annotation);
    }
    src_el()->add_render(shared_from_this());
    return shared_from_this();
}

rendered_width render_item_ruby::_render(pixel_t, pixel_t,
    const containing_block_context& containing, formatting_context*, bool)
{
    auto self = calculate_containing_block_context(containing);
    auto warn = [&](const char* message) { src_el()->get_document()->container()->report_layout_warning(message); };
    pixel_t ascent = 0, descent = 0, total_width = 0;
    m_has_annotation=false;
    m_overhang_before=m_overhang_after=0;
    m_annotation_top=std::numeric_limits<pixel_t>::max();
    m_annotation_bottom=-m_annotation_top;
    for(size_t pair_index=0; pair_index<m_segments.size(); pair_index++)
    {
        auto& pair=m_segments[pair_index];
        auto measure = [&](const std::shared_ptr<render_item>& item) {
            auto measured = item->render(0, 0, self, nullptr);
            item->render(0, 0, self.new_width(measured.natural_width), nullptr);
        };
        measure(pair.base);
        if(pair.annotation) measure(pair.annotation);
        text_language_scope base_language(src_el()->get_document()->container(), pair.base->src_el()->language());
        pair.base_trailing_space = m_boundary_space_after && pair_index+1==m_segments.size()
            ? src_el()->get_document()->container()->text_width(
                " ", pair.base->css().get_font(), pair.base->css().get_direction()) : 0;
        pair.width = std::max(pair.base->width()+pair.base_trailing_space,
            pair.annotation ? pair.annotation->width() : 0);
		if(pair.annotation && pair.annotation->css().get_ruby_overhang()==0 &&
			css().get_direction()==direction_ltr) {
			const auto base_width=pair.base->width()+pair.base_trailing_space;
			const auto surplus=std::max(pixel_t(0),pair.annotation->width()-base_width);
			if(surplus>0) {
				const auto per_side=std::min(surplus/2,pair.annotation->css().get_font_size()/2);
				if(pair.base->css().get_ruby_align()==0) {
					m_overhang_after=std::max(m_overhang_after,std::min(surplus,per_side));
				} else {
					m_overhang_before=std::max(m_overhang_before,per_side);
					m_overhang_after=std::max(m_overhang_after,per_side);
				}
			}
		}
        ascent = std::max(ascent, pair.base->get_last_baseline());
        descent = std::max(descent, pair.base->height() - pair.base->get_last_baseline());
        if(pair.annotation) {
            const int side = pair.annotation->css().get_ruby_position();
            if(side == 2) warn("Ruby: inter-character positioning pending; using over");
            const auto base_em=row_em(pair.base), note_em=row_em(pair.annotation);
            pair.annotation_top=side==1 ? base_em.second-note_em.first : base_em.first-note_em.second;
        }
        total_width += pair.width;
    }
    // The base participates like ordinary inline content. Only its containing
    // line knows whether annotations can use leading or block-edge padding.
    m_baseline = ascent;
    m_pos.width = total_width;
    m_pos.height = ascent + descent;
    pixel_t cursor = 0;
    for(const auto& pair : m_segments)
    {
        auto place = [&](const std::shared_ptr<render_item>& item, pixel_t top, pixel_t trailing_space=0) {
            const auto slack = std::max(pixel_t(0), pair.width - item->width()-trailing_space);
            const auto align=item->css().get_ruby_align();
            const auto distributed=distribute_row(item,pair.width-trailing_space,align);
            item->pos().x = cursor + (align == 0 || distributed ? 0 : slack/2) + item->content_offset_left();
            item->pos().y = top + item->content_offset_top();
        };
        const pixel_t base_top = m_baseline - pair.base->get_last_baseline();
        place(pair.base, base_top, pair.base_trailing_space);
        if(pair.annotation) {
            place(pair.annotation, base_top + pair.annotation_top);
            const auto note_em=row_em(pair.annotation);
            const auto top=base_top+pair.annotation_top;
            m_annotation_top=std::min(m_annotation_top,top+note_em.first);
            m_annotation_bottom=std::max(m_annotation_bottom,top+pair.annotation->height());
            m_has_annotation=true;
        }
        cursor += pair.width;
    }
    return {total_width + content_offset_width(), total_width + content_offset_width()};
}
