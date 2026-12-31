#include "book/core/html_plate.h"
#include "book/core/svg.h"
#include "embedded_images.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace bookcore::html {
namespace {

using Kind = CommandKind;

float right(const Box& b) { return b.x + b.width; }
float bottom(const Box& b) { return b.y + b.height; }

bool valid(const Box& b) {
	return b.width > 0 && b.height > 0 && std::isfinite(b.x) && std::isfinite(b.y) &&
		std::isfinite(right(b)) && std::isfinite(bottom(b));
}

bool contains(const Box& outer, const Box& inner) {
	return outer.x <= inner.x + .01f && outer.y <= inner.y + .01f &&
		right(outer) >= right(inner) - .01f && bottom(outer) >= bottom(inner) - .01f;
}

// The image paint command can be rounded by the HTML backend. Use its DOM
// anchor for author-space measurements, including the gap before the caption.
bool matches_image(const Box& a, const Box& b) {
	return std::abs(a.x - b.x) <= 1 && std::abs(a.y - b.y) <= 1 &&
		std::abs(right(a) - right(b)) <= 1 && std::abs(bottom(a) - bottom(b)) <= 1;
}

Box intrinsic_size(const Scene& scene, const Command& image, Platform& platform) {
	for (const auto& svg : scene.svgs) {
		if (svg.key != image.text) continue;
		if (const auto size = detail::embedded_picture_size(svg.source)) return *size;
		const auto size = bookcore::svg::size(svg.source);
		return {0, 0, size.width, size.height};
	}
	return image.kind == Kind::Image ? platform.image_size(image.text) : Box{};
}

} // namespace

std::optional<Scene> fit_standalone_plate(const Scene& scene, float height, Platform& platform) {
	if (!std::isfinite(height) || height <= 0 || !std::isfinite(scene.width) || scene.width <= 0)
		throw std::invalid_argument("Invalid plate viewport");
	if (!scene.horizontal_scroll_regions.empty() ||
		!scene.media_regions.empty()) return std::nullopt;
	for (const auto& point : scene.fragmentation_breaks)
		if (point.rule == FragmentationRule::Force) return std::nullopt;

	const Command* image = nullptr;
	const Box* clip = nullptr;
	bool clipped = false;
	std::optional<Box> text;
	for (const auto& command : scene.commands) {
		if (command.viewport_fixed || command.scroll_region) return std::nullopt;
		const auto& box = command.box;
		if (command.kind != Kind::Restore && !valid(box)) return std::nullopt;
		switch (command.kind) {
		case Kind::Clip:
			if (clip || image) return std::nullopt;
			clip = &box;
			clipped = true;
			break;
		case Kind::Restore:
			if (!clipped || !image) return std::nullopt;
			clipped = false;
			break;
		case Kind::Image:
		case Kind::Svg:
			if (image || (clip && !matches_image(*clip, box))) return std::nullopt;
			image = &command;
			break;
		case Kind::Text:
			if (clipped || command.text_axis != TextAxis::Horizontal) return std::nullopt;
			if (!text) text = box;
			else {
				const auto x = std::min(text->x, box.x), y = std::min(text->y, box.y);
				text = Box{x, y, std::max(right(*text), right(box)) - x,
					std::max(bottom(*text), bottom(box)) - y};
			}
			break;
		default:
			return std::nullopt;
		}
	}
	if (!image || clipped) return std::nullopt;
	Box original = image->box;
	for (const auto& anchor : scene.anchors) {
		if (anchor.footnote || !valid(anchor.bounds)) return std::nullopt;
		if (matches_image(anchor.bounds, image->box)) original = anchor.bounds;
	}

	// Identify a caption block and its enclosing figure from geometry. IDs
	// belong to the publication and are never matched by name.
	const Box* caption = nullptr;
	const Box* figure = nullptr;
	if (text) {
		for (const auto& anchor : scene.anchors) {
			const auto& b = anchor.bounds;
			if (b.y >= bottom(original) - .01f && contains(b, *text) &&
				(!caption || b.height < caption->height)) caption = &b;
		}
		if (!caption) return std::nullopt;
		for (const auto& anchor : scene.anchors) {
			const auto& b = anchor.bounds;
			if (contains(b, original) && contains(b, *caption) &&
				std::abs(b.y - original.y) < .01f && std::abs(bottom(b) - bottom(*caption)) < .01f &&
				(!figure || b.width < figure->width)) figure = &b;
		}
		if (!figure || figure->x < 0 || figure->y < 0 || right(*figure) > scene.width + .01f)
			return std::nullopt;
	}

	const float gap = caption ? std::max(0.f, caption->y - bottom(original)) : 0;
	const float reserved = caption ? gap + caption->height : 0;
	const float available_width = figure ? figure->width : scene.width;
	const float available_height = height - reserved - (figure ? 2 * figure->y : 0);
	if (available_height < 1) return std::nullopt;
	const auto natural = intrinsic_size(scene, *image, platform);
	if (!valid(natural)) return std::nullopt;
	const float scale = std::min(available_width / natural.width, available_height / natural.height);
	const float w = natural.width * scale, h = natural.height * scale;
	const Box fitted{(figure ? figure->x : 0) + (available_width - w) / 2,
		(height - h - reserved) / 2, w, h};
	if (!valid(fitted) || w < 1 || h < 1) return std::nullopt;
	const float dy = caption ? bottom(fitted) + gap - caption->y : 0;

	Scene result = scene;
	result.height = height;
	result.fragmentation_breaks = {{0, FragmentationRule::Allow}, {height, FragmentationRule::Allow}};
	for (auto& command : result.commands) {
		if (command.kind == Kind::Text) {
			command.box.y += dy;
			command.text_baseline += dy;
		} else if (command.kind != Kind::Restore) {
			command.box = fitted;
		}
	}
	const auto project = [&](Box& box) {
		if (matches_image(box, original)) box = fitted;
		else if (caption && contains(*caption, box)) box.y += dy;
		else if (figure && box == *figure) {
			box.y = fitted.y;
			box.height = h + reserved;
		} else if (contains(original, box)) {
			const auto sx = w / original.width, sy = h / original.height;
			box = {fitted.x + (box.x - original.x) * sx, fitted.y + (box.y - original.y) * sy,
				box.width * sx, box.height * sy};
		} else return false;
		return true;
	};
	for (auto& anchor : result.anchors)
		if (!project(anchor.bounds)) return std::nullopt;
	for (auto& link : result.links)
		if (link.footnote || link.scroll_region || !valid(link.bounds) || !project(link.bounds))
			return std::nullopt;
	return result;
}

} // namespace bookcore::html
