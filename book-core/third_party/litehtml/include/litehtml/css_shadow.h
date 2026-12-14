#ifndef LITEHTML_CSS_SHADOW_H
#define LITEHTML_CSS_SHADOW_H
#include "css_length.h"
#include "web_color.h"

namespace litehtml {
// Specified lengths become absolute during computation. Keep currentColor
// unresolved until painting, so inheriting shadows follows the child's color.
struct css_shadow {
    css_length x{0}, y{0}, blur{0}, spread{0};
    web_color color = web_color::current_color;
    bool inset = false; // Only box-shadow grammar permits spread and inset.
};
using text_shadow_list = std::vector<css_shadow>;
using box_shadow_list = std::vector<css_shadow>;
}
#endif
