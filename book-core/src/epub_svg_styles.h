#pragma once

#include "book/core/epub_publication.h"
#include "book/core/html_document.h"

namespace bookcore::epub::detail {
std::string svg_styles(const std::string& source, const std::string& href, html::Platform& platform,
                       const PublicationLimits& limits, std::vector<std::string>& warnings);
}
