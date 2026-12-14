#ifndef LH_BORDER_IMAGE_H
#define LH_BORDER_IMAGE_H

#include "css_length.h"
#include "types.h"
#include <array>

namespace litehtml
{
	enum border_image_repeat
	{
		border_image_stretch,
		border_image_repeat_tile,
		border_image_round,
		border_image_space,
	};

	// Computed border-image values. Slice numbers deliberately retain their
	// unitless/percentage form until the image's intrinsic dimensions are known.
	struct border_image
	{
		string source;
		string baseurl;
		std::array<css_length, 4> slice { css_length(100, css_units_percentage),
			css_length(100, css_units_percentage), css_length(100, css_units_percentage),
			css_length(100, css_units_percentage) };
		// top, right, bottom, left. Unitless widths multiply the corresponding
		// computed border width; percentages resolve against the border-image area.
		std::array<css_length, 4> width { css_length(1, css_units_none),
			css_length(1, css_units_none), css_length(1, css_units_none),
			css_length(1, css_units_none) };
		// Unitless outsets multiply the corresponding computed border width.
		std::array<css_length, 4> outset { css_length(0, css_units_none),
			css_length(0, css_units_none), css_length(0, css_units_none),
			css_length(0, css_units_none) };
		border_image_repeat repeat_x = border_image_stretch;
		border_image_repeat repeat_y = border_image_stretch;
		bool fill = false;

		bool empty() const { return source.empty(); }
	};
}

#endif
