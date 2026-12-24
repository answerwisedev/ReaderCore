#ifndef LH_EL_TEXT_H
#define LH_EL_TEXT_H

#include "element.h"
#include "document.h"

namespace litehtml
{
	// A run of characters and where it is in its DOM Text node.
	class el_text : public element
	{
	protected:
		string			m_text;
		std::uint32_t m_source_node = 0;
		std::uint32_t m_source_begin = 0;
		std::uint32_t m_source_end = 0;
	public:
		el_text(const char* text, const document::ptr& doc, std::uint32_t source_node = 0,
			std::uint32_t source_begin = 0, std::uint32_t source_end = 0);

		void				get_text(string& text) const override;
		std::uint32_t source_node() const { return m_source_node; }
		std::uint32_t source_begin() const { return m_source_begin; }
		std::uint32_t source_end() const { return m_source_end; }
		void				compute_styles(bool recursive) override;
		bool				is_text() const override { return true; }
		string				dump_get_name() override;
		std::vector<std::tuple<string, string>> dump_get_attrs() override;
	};
}

#endif  // LH_EL_TEXT_H
