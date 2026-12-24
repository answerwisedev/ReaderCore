#ifndef LH_HTML_TAG_H
#define LH_HTML_TAG_H

#include <functional>
#include "element.h"
#include "style.h"
#include "background.h"
#include "css_selector.h"
#include "stylesheet.h"

namespace litehtml
{

	class html_tag : public element
	{
		friend class el_table;
	public:
		typedef shared_ptr<html_tag>	ptr;
	protected:
		string_id				m_tag;
		string_id				m_id;
		string_vector			m_str_classes;
		vector<string_id>		m_classes;
		style					m_style;
		style					m_first_letter_style;
		bool					m_has_first_letter_style = false;
		style					m_first_line_style;
		bool					m_has_first_line_style = false;
		string_map				m_attrs;
		vector<string_id>		m_pseudo_classes;

		void			select_all(const css_selector& selector, elements_list& res) override;

	public:
		explicit html_tag(const shared_ptr<document>& doc);
		// constructor for anonymous wrapper boxes
		explicit html_tag(const element::ptr& parent, const string& style = "display: block");

		bool				appendChild(const element::ptr& el) override;
		bool				removeChild(const element::ptr& el) override;
		void				clearRecursive() override;
		string_id			tag() const override;
		string_id			id() const override;
		const char*			get_tagName() const override;
		void				set_tagName(const char* tag) override;
		void				set_data(const char* data) override;
		const vector<string_id>& classes() const { return m_classes; }
		const string_vector& str_classes() const { return m_str_classes; }

		void				set_attr(const char* name, const char* val) override;
		const char*			get_attr(const char* name, const char* def = nullptr) const override;
		void				apply_stylesheet(const litehtml::css& stylesheet) override;
		void				refresh_styles() override;

		bool				is_white_space() const override;
		bool				is_body() const override;
		bool				is_break() const override;

		bool				set_pseudo_class(string_id cls, bool add) override;
		bool				set_class(const char* pclass, bool add) override;
		bool				is_replaced() const override;
		void				compute_styles(bool recursive = true) override;

		template<class Type>
		const Type&			get_property(string_id name, bool inherited, const Type& default_value, uint_ptr css_properties_member_offset) const;
        // Read a cascaded keyword without inheriting from an unrelated
        // computed-style field. The DOM reader resolves inheritance.
        string keyword(string_id name) const {
            const auto& value = m_style.get_property(name);
            return value.is<string>() ? value.get<string>() : string{};
        }
		void resolve_logical(css_direction direction, writing_mode mode) { m_style.resolve_logical(direction, mode); }
		bool has_property(string_id name) const { return !m_style.get_property(name).is<invalid>(); }
        // Lets a reader reject unsupported presentation attributes without
        // exposing mutation of the computed DOM to its math visitor.
        const string_map& attributes() const { return m_attrs; }
		bool				get_custom_property(string_id name, css_token_vector& result) const;

		elements_list&	children();

		int					select(const css_selector::vector& selector_list, bool apply_pseudo = true) override;
		int					select(const string& selector) override;
		int					select(const css_selector& selector, bool apply_pseudo = true) override;
		int					select(const css_element_selector& selector, bool apply_pseudo = true) override;
		int					select_pseudoclass(const css_attribute_selector& sel);
		int					select_attribute(const css_attribute_selector& sel);

		elements_list		select_all(const string& selector) override;
		elements_list		select_all(const css_selector& selector) override;

		element::ptr		select_one(const string& selector) override;
		element::ptr		select_one(const css_selector& selector) override;

		element::ptr		find_ancestor(const css_selector& selector, bool apply_pseudo = true, bool* is_pseudo = nullptr) override;
		element::ptr		find_adjacent_sibling(const element::ptr& el, const css_selector& selector, bool apply_pseudo = true, bool* is_pseudo = nullptr) override;
		element::ptr		find_sibling(const element::ptr& el, const css_selector& selector, bool apply_pseudo = true, bool* is_pseudo = nullptr) override;
		void				get_text(string& text) const override;
		void				parse_attributes() override;

		void				add_style(const style& style) override;
		void				add_first_letter_style(const style& value);
		void				materialize_first_letters();
		bool has_initial_pseudo_style() const { return m_has_first_letter_style || m_has_first_line_style; }
		bool has_first_line_style() const { return m_has_first_line_style; }
		void				add_first_line_style(const style& value);
		// Runs fn while this element and its content are styled as on its first line.
		void				with_first_line_style(const std::function<void()>& fn);
		bool				has_first_line_styles() const;

		bool				is_nth_child(const element::ptr& el, int num, int off, bool of_type, const css_selector::vector& selector_list) const override;
		bool				is_nth_last_child(const element::ptr& el, int num, int off, bool of_type, const css_selector::vector& selector_list) const override;
		bool				is_only_child(const element::ptr& el, bool of_type) const override;
		const background*	get_background(bool own_only = false) override;

		string				dump_get_name() override;

	protected:
		element::ptr		get_element_before(const style& style, bool create);
		element::ptr		get_element_after(const style& style, bool create);

		void map_align();
		void map_to_pixel_length_property(string_id prop_name, string attr_value);
		void map_to_pixel_length_property_with_default_value(string_id prop_name, string attr_value, int default_value);
		void map_to_dimension_property(string_id prop_name, string attr_value);
		void map_to_dimension_property_ignoring_zero(string_id prop_name, string attr_value);

	private:
		void apply_local_stylesheet(const litehtml::css& stylesheet);
		void				generate_content(content_state& state) override;
		void				map_legacy_attributes();

	};

	/************************************************************************/
	/*                        Inline Functions                              */
	/************************************************************************/

	inline elements_list& html_tag::children()
	{
		return m_children;
	}

	template<class Type>
	const Type& html_tag::get_property(string_id name, bool inherited, const Type& default_value, uint_ptr css_properties_member_offset) const
	{
		const property_value& value = m_style.get_property(name);

		if (value.is<Type>())
		{
			return value.get<Type>();
		}
		else if (inherited || value.is<inherit>())
		{
			if (auto _parent = parent())
			{
				return *(Type*)((byte*)&_parent->css() + css_properties_member_offset);
			}
			return default_value;
		}
		return default_value;
	}

}

#endif  // LH_HTML_TAG_H
