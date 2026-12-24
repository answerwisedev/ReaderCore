#ifndef LH_EL_IMAGE_H
#define LH_EL_IMAGE_H

#include "html_tag.h"
#include "document.h"
#include "types.h"

namespace litehtml
{

	class el_image : public html_tag
	{
		string	m_src;
	public:
		el_image(const document::ptr& doc);

		bool	is_replaced() const override;
		void	parse_attributes() override;
		string	dump_get_name() override;


	private:
//		pixel_t calc_max_height(pixel_t image_height);
	};
}

#endif  // LH_EL_IMAGE_H
