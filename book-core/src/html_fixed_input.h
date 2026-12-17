#pragma once

#include "book/core/html_document.h"

namespace bookcore::html::detail {
Scene layout_fixed_xhtml(const std::string& source, const std::string& path, float width,
                         float height, Platform& platform, const std::string& language);
}
