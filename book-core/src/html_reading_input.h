#pragma once

#include "book/core/html_reading.h"

namespace litehtml { class element; }

namespace bookcore::html::detail {
std::string reading_language(const std::string& value);
void collect_reading_order(const std::shared_ptr<litehtml::element>& root, Scene& scene,
                           Platform& platform, const std::string& path);
} // namespace bookcore::html::detail
