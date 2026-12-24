#pragma once
#include "book/core/epub_publication.h"

namespace bookcore::epub::detail {
struct SvgPart {
    std::string id, label;
    std::uint32_t parent = 0; // One-based part, or zero for the whole image.
};
struct SvgAlternative {
    std::string id, label, language;
    bool hidden = false;
    std::vector<SvgPart> parts;
};
SvgAlternative svg_alternative(std::string_view source);
// What a page without a usable size still tells: the reference of its only picture.
struct FixedHint {
    std::string image;
};
// Optional parser input for HTML/SVG engines that recognize unprefixed
// element names. Retains every original text byte and source offset.
// With a hint, a missing or unusable dimension is returned as 0 instead of
// rejecting the page.
FixedViewport fixed_input(std::string_view source, FixedDocumentType type,
                          const PublicationLimits& limits, std::string* normalized,
                          SvgAlternative* alternative = nullptr, FixedHint* hint = nullptr);
}
