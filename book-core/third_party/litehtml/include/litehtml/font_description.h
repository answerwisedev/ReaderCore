#ifndef LITEHTML_FONT_DESCRIPTION
#define LITEHTML_FONT_DESCRIPTION

#include <string>
#include <cstdint>
#include <cstring>
#include <vector>
#include "types.h"
#include "css_length.h"
#include "web_color.h"

namespace litehtml
{
	struct font_feature
	{
		std::uint32_t tag = 0;
		std::uint32_t value = 0;

		bool operator==(const font_feature& other) const
		{
			return tag == other.tag && value == other.value;
		}
	};

	struct font_description
	{
		pixel_t letter_spacing = 0;
		pixel_t word_spacing = 0;
		std::string				family;	// Font Family
		pixel_t					size = 0;	// Font size
		font_style				style = font_style_normal;	// Font stype, see the enum font_style
		float oblique_angle = 0;
		// weight / italic fallback / oblique / small-caps / position permissions.
		unsigned synthesis = 31;
		int						weight;	// Font weight.
		int						decoration_line = text_decoration_line_none;	// Decoration line. A bitset of flags of the enum text_decoration_line
		css_length				decoration_thickness;	// Decoration line thickness in pixels. See predefined values in enumtext_decoration_thickness
		text_decoration_style	decoration_style = text_decoration_style_solid;	// Decoration line style. See enum text_decoration_style
		web_color				decoration_color = web_color::current_color;	// Decoration line color
		int						decoration_skip_ink = text_decoration_skip_ink_auto;
		int						underline_position = text_underline_position_auto;
		css_length				underline_offset = css_length::predef_value();
		std::string				emphasis_style;	// Text emphasis style
		web_color				emphasis_color = web_color::current_color;	// Text emphasis color
		int						emphasis_position = text_emphasis_position_over;	// Text emphasis position
		// Fully resolved OpenType feature order. Later duplicate tags win, as
		// required by CSS Fonts and HarfBuzz. Features apply to the whole run.
		std::vector<font_feature> features;
		// font-variant: small-caps, as opposed to a bare smcp feature.
		bool small_caps = false;

		std::string	hash() const
		{
			std::string out;
			out += family;
			out += ":sz=" + std::to_string(size);
			out += ":ls=" + std::to_string(letter_spacing);
			out += ":ws=" + std::to_string(word_spacing);
			out += ":st=" + std::to_string(style);
			std::uint32_t angle_bits;
			std::memcpy(&angle_bits, &oblique_angle, sizeof(angle_bits));
			out += ":oa=" + std::to_string(angle_bits);
			out += ":sy=" + std::to_string(synthesis);
			out += ":w=" + std::to_string(weight);
			if (small_caps) out += ":sc";
			out += ":dl=" + std::to_string(decoration_line);
			out += ":dt=" + decoration_thickness.to_string();
			out += ":ds=" + std::to_string(decoration_style);
			out += ":dc=" + decoration_color.to_string();
			out += ":dsi=" + std::to_string(decoration_skip_ink);
			out += ":up=" + std::to_string(underline_position);
			out += ":uo=" + underline_offset.to_string();
			out += ":ephs=" + emphasis_style;
			out += ":ephc=" + emphasis_color.to_string();
			out += ":ephp=" + std::to_string(emphasis_position);
			for (const auto& feature : features)
			{
				out += ":ft=" + std::to_string(feature.tag);
				out += "=" + std::to_string(feature.value);
			}

			return out;
		}
	};
}

#endif
