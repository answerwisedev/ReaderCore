#ifndef LH_EL_BEFORE_AFTER_H
#define LH_EL_BEFORE_AFTER_H

#include "html_tag.h"

namespace litehtml
{
	// What generated content depends on, in document order.
	struct content_state
	{
		struct counter { const element* scope; int value; };
		std::map<string_id, std::vector<counter>> counters;
		// Counters end with the children of the element they were created in.
		std::vector<std::pair<const element*, string_id>> scopes;
		const string_vector* quotes = nullptr;  // null: those of the language
		int depth = 0;

		void reset(const element* scope, string_id name, int value);
		void increment(const element* scope, string_id name, int by);
		void leave(const element* scope);
		string quote(bool open, const string& language);
	};

	class el_before_after_base : public html_tag
	{
	public:
		el_before_after_base(const std::shared_ptr<document>& doc, bool before);

		// Builds the children from the content property.
		void	expand(const css_token_vector& content, content_state& state);
		bool	generates() const;
	private:
		void	add_text(const string& txt);
		void	add_image(const string& url);
	};

	class el_before : public el_before_after_base
	{
	public:
		explicit el_before(const std::shared_ptr<document>& doc) : el_before_after_base(doc, true)
		{

		}
	};

	class el_after : public el_before_after_base
	{
	public:
		explicit el_after(const std::shared_ptr<document>& doc) : el_before_after_base(doc, false)
		{

		}
	};
}

#endif  // LH_EL_BEFORE_AFTER_H
