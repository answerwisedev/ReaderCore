#pragma once

#include "book/core/html_document.h"

#include <optional>

namespace bookcore::html {

// Fit a standalone image, optionally followed by a caption, into a single
// viewport. Lay out the chapter at its target width first. Pass only a spine
// item intended as a plate. Caption lines retain their authored typography,
// original UTF-8 ranges and spacing. The continuous scene remains untouched.
//
// Returns nullopt for mixed content, ambiguous geometry, missing intrinsic
// dimensions or insufficient space. In that case paginate the original scene.
[[nodiscard]] std::optional<Scene> fit_standalone_plate(
	const Scene& scene, float viewport_height, Platform& platform);

} // namespace bookcore::html
