#pragma once

#include "book/core/html_document.h"
#include <functional>
#include <memory>
#include <string>
#include <unordered_set>
#include <vector>

namespace litehtml { class element; struct css_shadow; }

namespace bookcore::html::typeset {

// CSS background image and gradient layers of one box (M3 A). Opaque here:
// it holds a copy of litehtml's computed background, which is independent
// of the document, plus the resolved resources. Each layer's geometry is
// resolved when a box fragment is painted. The background color stays the
// box's existing solid fill.
struct BackgroundPaint;
using BackgroundRef = std::shared_ptr<const BackgroundPaint>;

// Null when the element has no painted image or gradient layer and no
// border image. Images whose resource or dimensions are unavailable are
// skipped with `warn`. `width` is the containing block's, for the padding and
// border that background-origin and -clip leave out; a canvas has neither.
BackgroundRef read_background(const litehtml::element& element, Platform& platform,
                              const std::string& chapter_path,
                              const std::function<void(const std::string&)>& warn, bool layers = true,
                              float width = -1);

// Paint every image and gradient layer, back to front, inside `clip` with
// `area` as the background positioning area. Each layer is one Clip, its
// tiles and a Restore. Returns the index of every emitted Clip command.
// Layers with `background-attachment: fixed` are positioned in `view`: the
// page they are on, or the screen when `scrolls` (then they stay in place).
struct BackgroundView { Box box; bool scrolls = false; };
// An inline box split across lines keeps the left side of its first fragment
// and the right side of its last (box-decoration-break: slice).
struct SplitSides { bool left = true, right = true, top = true, bottom = true; };
std::vector<std::size_t> paint_background(const BackgroundPaint& paint, Box clip, Box area,
                                          std::vector<Command>& out, const BackgroundView* view = nullptr,
                                          SplitSides sides = {},
                                          const std::function<void(const std::string&)>& warn = {});

// Every resource the paint can reference, for checkpoint validation.
void background_sources(const BackgroundPaint& paint, std::unordered_set<std::string>& out);

// The resolved border-image, which replaces the box's border styles.
bool has_border_image(const BackgroundPaint& paint);
bool has_layers(const BackgroundPaint& paint);
// Paint it over `border_box`, clipped to the fragment `clip`. A fragment
// that does not open or close the box passes a border box extended past
// that edge, so the edge is sliced away (box-decoration-break: slice).
void paint_background_border(const BackgroundPaint& paint, Box clip, Box border_box, std::vector<Command>& out);

// Outer box shadows of a replaced box, such as an image (M3 A), painted
// with `paint::shadow`. Null when the element has none
// or has an inset shadow, which stays diagnosed.
struct ShadowPaint;
using ShadowRef = std::shared_ptr<const ShadowPaint>;
// Outer or Inset picks one kind out of a mixed list, for boxes that paint
// both (M3 D).
enum class ShadowKind { OnlyOuter, Outer, Inset };
bool reasonable_shadow(const litehtml::css_shadow& shadow);
ShadowRef read_shadows(const litehtml::element& element, ShadowKind kind = ShadowKind::OnlyOuter);
// Each shadow is a ClipPath, a BoxShadow and a Restore, painted beneath the
// box whose border box is `box`.
void paint_shadows(const ShadowPaint& paint, Box box, std::vector<Command>& out);
// Rounded corners of an atomic box, borders included.
// Null for square corners.
struct RoundedPaint;
using RoundedRef = std::shared_ptr<const RoundedPaint>;
RoundedRef read_rounded(const litehtml::element& element);
// The padding or content box its background color stops at, a padding box
// for rounded_clip. Null when it fills the border box.
RoundedRef read_ground(const litehtml::element& element, float width);
// The border or padding box as a clip; the caller restores it.
// The rounded corners of a picture, to its content box: null without any.
RoundedRef read_picture_shape(const litehtml::element& element, float width);
// A picture (or what stands for it) cut to that shape.
void paint_picture(Command picture, const RoundedRef& shape, std::vector<Command>& out);
Command rounded_clip(const RoundedPaint& paint, Box border_box, bool padding_box, SplitSides sides = {});
// The outline of a box with rounded corners, drawn `reach` outside of it.
RoundedRef read_outline(const litehtml::element& element);
void paint_rounded_outline(const RoundedPaint& paint, Box border_box, Box frame, float reach, std::vector<Command>& out,
                           SplitSides sides);
void paint_rounded_borders(const RoundedPaint& paint, Box border_box, std::vector<Command>& out,
                           SplitSides sides = {});
// How far beyond its box any shadow can paint, at least 1.
float shadow_reach(const ShadowPaint& paint);

} // namespace bookcore::html::typeset
