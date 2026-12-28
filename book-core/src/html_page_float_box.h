#pragma once

#include "book/core/html_document.h"
#include "html_page_stack.h"
#include <functional>
#include <string>
#include <vector>

namespace bookcore::html::typeset {

struct FloatLine {
    std::size_t atom;
    float height;
};

struct FloatPart {
    std::size_t atom, begin, end;
    float height;
    bool picture;
};

std::vector<FloatPart> split_float_lines(
    const std::vector<FloatLine>& lines, float room, std::size_t orphans, std::size_t widows,
    bool picture, bool leading, float image_margins, double image_height,
    bool continuous, Platform& platform, float first_room = 0);

// The stack in pieces of at most max_height, with their pictures scaled to
// the room that the text leaves. An automatic width shrinks to one line.
std::vector<BlockStack> measure_float_children(const Block& container, float available_width, float max_height,
                                               bool auto_width, const StackHost& host);

void paint_float_children(
    const BlockStack& stack, const Axes& axes, float x, float y, float slot,
    Scene& scene,
    const std::function<void(const std::string&, const Box&)>& anchor,
    const std::function<void(const Block&, const Box&)>& opening_targets,
    const PublishTargets& publish,
    const std::function<void(const detail::InlineImage&, const Box&)>& image_targets, const BoxNotes& note);

} // namespace bookcore::html::typeset
