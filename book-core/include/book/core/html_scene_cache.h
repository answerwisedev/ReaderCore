#pragma once

#include "book/core/html_document.h"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace bookcore::html {

// Stable only within this explicitly versioned BookCore cache format. It is
// not an EPUB artifact and must never be synchronized as author content.
// Version 37 drops the table replay data of the former page slicer.
// Version 36 appends a chapter reading order after the MathML section.
// A scene without a reading order retains the entire version 35 payload.
inline constexpr std::uint32_t scene_cache_version = 38;

std::vector<std::uint8_t> serialize_scene(const Scene& scene);
Scene deserialize_scene(std::span<const std::uint8_t> bytes);

// Reusable spatial index for a retained scene. It records ordinary paint
// commands in bounded vertical tiles and keeps paint-state ancestry separately,
// so a scrolling host does not linearly rescan the whole chapter for every
// projected window. The source Scene must outlive this object and remain
// structurally unchanged.
class SceneWindowIndex final {
public:
    explicit SceneWindowIndex(const Scene& scene);
    ~SceneWindowIndex();
    SceneWindowIndex(const SceneWindowIndex&) = delete;
    SceneWindowIndex& operator=(const SceneWindowIndex&) = delete;
    SceneWindowIndex(SceneWindowIndex&&) = delete;
    SceneWindowIndex& operator=(SceneWindowIndex&&) = delete;

    Scene project(float top, float bottom) const;
    // Number of non-state commands retained after spatial lookup. Paint-state
    // ancestors are not counted because they are recovered from the ancestry
    // table.
    std::size_t candidate_command_count(float top, float bottom) const;
    // Actual tile/long/fixed entries inspected by a query, including entries in
    // the same tile that do not intersect the exact window.
    std::size_t inspected_command_count(float top, float bottom) const;

private:
    struct Impl;
    const Scene& scene_;
    std::unique_ptr<Impl> impl_;
};

// Produces an immutable paint/interaction projection for one vertical window.
// Geometry remains in full-document coordinates and width/height are unchanged,
// so a native host can present the first viewport without inventing a second
// layout model. Paint-state pairs (clip/opacity) are retained only when they
// contain selected ink. Column fragments retain their original page and column
// numbers, with ranges remapped to surviving commands. Empty ranges disappear.
// Intersecting any command of a formula retains the entire expression.
// A projection with a reading order shares the immutable tree and retains all
// source text nodes. Otherwise it keeps only text nodes used by the window.
// The source scene is never modified.
Scene project_scene_window(const Scene& scene, float top, float bottom);

// Recreates process-local platform handles after deserialization. Exact glyph
// faces remain resource paths in ShapedText; command font ids are scene-local.
void rebind_scene_fonts(Scene& scene, Platform& platform);

} // namespace bookcore::html
