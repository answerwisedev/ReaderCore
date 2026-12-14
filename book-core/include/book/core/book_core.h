#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace bookcore {

// BookCore deliberately models a book independently from EPUB, Android, or a
// particular renderer. Format adapters will populate this model later.
enum class BookFormat {
    Unknown,
    Epub,
    Pdf,
    Cbz,
    PlainText,
    Mobi,
    Azw,
    Azw3,
};

// Logical reading order is independent from the physical coordinate system.
// EPUB spine metadata may request right-to-left page progression (common for
// Japanese books), while writing mode controls the inline/block axes.
enum class PageProgression {
    LeftToRight,
    RightToLeft,
};

enum class WritingMode {
    HorizontalTb,
    VerticalRl,
    VerticalLr,
};

struct BookMetadata {
    std::string title;
    std::string language;
    std::string identifier;
    std::string author;
};

// Resource access is deliberately callback-based: a platform adapter can
// stream a ZIP entry, file range, or remote blob without forcing BookCore to
// know about files, sockets, or a particular archive implementation.
enum class ResourceType {
    Unknown,
    Text,
    StyleSheet,
    Image,
    Font,
    Audio,
    Video,
    Document,
};

struct ResourceId {
    std::string href;
    std::string media_type;

    friend bool operator==(const ResourceId&, const ResourceId&) = default;
};

struct ResourceInfo {
    ResourceId id;
    ResourceType type = ResourceType::Unknown;
    std::uint64_t byte_size = 0;
    bool seekable = false;
};

using ResourceChunk = std::span<const std::uint8_t>;
using ResourceReadCallback = std::function<bool(ResourceChunk)>;

class ResourceProvider {
public:
    virtual ~ResourceProvider() = default;

    [[nodiscard]] virtual std::optional<ResourceInfo> describe(
        std::string_view href) const = 0;

    // Returns false when the resource is unavailable or the callback stops
    // consumption. Implementations must not retain the callback or chunk.
    virtual bool read(std::string_view href,
                      const ResourceReadCallback& callback) = 0;
};

struct TextStyle {
    float font_size = 16.0F;
    std::uint32_t foreground = 0xFF202124U;
    bool bold = false;
    bool italic = false;
    // These fields are intentionally part of the core model rather than a
    // platform text type. They allow a future CSS cascade and shaper to carry
    // style information without re-parsing the source document.
    std::string font_family;
    float letter_spacing = 0.0F;
    bool underline = false;
    bool strike = false;
};

// A node carries only properties it explicitly declares. The resolver merges
// these overrides with the inherited computed style, which is the same shape
// needed by a future CSS cascade and reader-level style overrides.
struct StyleOverrides {
    std::optional<float> font_size;
    std::optional<std::uint32_t> foreground;
    std::optional<bool> bold;
    std::optional<bool> italic;
    std::optional<std::string> font_family;
    std::optional<float> letter_spacing;
    std::optional<bool> underline;
    std::optional<bool> strike;
    std::optional<float> line_height;
    std::optional<float> paragraph_spacing;
};

struct ComputedStyle {
    TextStyle text;
    float line_height = 1.55F;
    float paragraph_spacing = 12.0F;
};

[[nodiscard]] ComputedStyle resolve_style(
    const ComputedStyle& inherited,
    const StyleOverrides& overrides);

struct TextRun {
    std::string text;
    TextStyle style;
};

struct ImageBlock {
    std::string resource_id;
    float width = 0.0F;
    float height = 0.0F;
    bool float_left = false;
    bool float_right = false;
};

struct Paragraph {
    std::vector<TextRun> runs;
    float spacing_before = 0.0F;
    float spacing_after = 8.0F;
    float first_line_indent = 0.0F;
};

struct Block {
    enum class Kind {
        Paragraph,
        Image,
        Heading,
        Rule,
        PageBreak,
    };

    Kind kind = Kind::Paragraph;
    Paragraph paragraph;
    ImageBlock image;
    int heading_level = 0;
};

struct Chapter {
    std::string id;
    std::string title;
    std::vector<Block> blocks;
};

struct BookDocument {
    BookFormat format = BookFormat::Unknown;
    BookMetadata metadata;
    std::vector<Chapter> chapters;
};

struct Viewport {
    float width = 360.0F;
    float height = 640.0F;
    float margin_left = 24.0F;
    float margin_top = 24.0F;
    float margin_right = 24.0F;
    float margin_bottom = 24.0F;
};

struct Typography {
    float font_size = 18.0F;
    float line_height = 1.55F;
    float paragraph_spacing = 12.0F;
    float letter_spacing = 0.0F;
};

struct LayoutConfig {
    Viewport viewport;
    Typography typography;
    std::size_t approximate_characters_per_line = 32;
    // Zero means paginate the complete source. A positive value asks the core
    // to stop after publishing that many complete pages, which allows a
    // renderer to show a prefix while later chapters are still loading.
    std::size_t max_pages = 0;
};

struct Rect {
    float left = 0.0F;
    float top = 0.0F;
    float right = 0.0F;
    float bottom = 0.0F;

    [[nodiscard]] float width() const { return right - left; }
    [[nodiscard]] float height() const { return bottom - top; }
};

struct TextPosition {
    std::size_t chapter_index = 0;
    std::size_t block_index = 0;
    std::size_t text_offset = 0;
    // Inline index is zero for legacy block/paragraph positions. Keeping it
    // in the position makes selection and annotation anchors unambiguous once
    // a paragraph contains multiple styled inline nodes.
    std::size_t inline_index = 0;

    friend bool operator==(const TextPosition&, const TextPosition&) = default;
};

struct DocumentRange {
    // Half-open [start, end): a boundary shared by two fragments does not make
    // them overlap. Collapsed/reversed ranges contain no selected content.
    TextPosition start;
    TextPosition end;

    [[nodiscard]] bool empty() const { return start == end; }
};

struct Page {
    std::size_t chapter_index = 0;
    TextPosition start;
    TextPosition end;
    std::size_t block_count = 0;
};

struct LayoutResult {
    std::vector<Page> pages;
    std::size_t total_characters = 0;
};

// A LayoutSnapshot is the immutable hand-off between BookCore and a native
// reader surface. Continuous scrolling, snap paging, and page-curl animation
// must all consume this same snapshot instead of producing separate layouts.
using LayoutRevision = std::uint64_t;

enum class FragmentKind {
    Text,
    Image,
    Rule,
    Placeholder,
};

struct LayoutFragment {
    FragmentKind kind = FragmentKind::Text;
    DocumentRange range;
    Rect bounds;
    std::size_t page_index = 0;
    std::string resource_id;
    std::string text;
    TextStyle text_style;
};

struct LayoutPage {
    Page document_page;
    Rect viewport_bounds;
    std::size_t first_fragment = 0;
    std::size_t fragment_count = 0;
};

struct LayoutSnapshot {
    LayoutRevision revision = 0;
    LayoutConfig config;
    PageProgression page_progression = PageProgression::LeftToRight;
    WritingMode writing_mode = WritingMode::HorizontalTb;
    LayoutResult pagination;
    std::vector<LayoutPage> pages;
    std::vector<LayoutFragment> fragments;

    [[nodiscard]] bool empty() const { return pages.empty(); }
};

enum class NavigationMode {
    ContinuousScroll,
    SnapPage,
    CurlPage,
};

enum class InteractionAction {
    None,
    PreviousPage,
    NextPage,
    Scroll,
    ToggleControls,
    BeginSelection,
};

struct InteractionPolicy {
    NavigationMode navigation_mode = NavigationMode::ContinuousScroll;
    PageProgression page_progression = PageProgression::LeftToRight;
    // Edge zones are expressed as a fraction of the viewport width so the
    // same policy behaves consistently on phones, tablets, and foldables.
    float edge_zone_fraction = 0.18F;
    float horizontal_swipe_threshold = 48.0F;
    float vertical_swipe_threshold = 32.0F;
    std::uint32_t long_press_millis = 450U;
    bool allow_horizontal_swipe = true;
    bool allow_vertical_scroll = true;
    bool edge_tap_turns_pages = true;
    bool tap_center_toggles_controls = true;
};

struct InteractionEvent {
    float x = 0.0F;
    float y = 0.0F;
    float delta_x = 0.0F;
    float delta_y = 0.0F;
    std::uint32_t duration_millis = 0U;
    bool is_release = true;
};

struct InteractionResult {
    InteractionAction action = InteractionAction::None;
    float scroll_delta = 0.0F;
};

struct SelectionRect {
    Rect bounds;
    std::size_t page_index = 0;
};

struct SelectionHandle {
    Rect bounds;
    bool is_start = false;
};

struct SelectionOverlayState {
    bool visible = false;
    DocumentRange range;
    std::vector<SelectionRect> rects;
    std::vector<SelectionHandle> handles;
    Rect toolbar_bounds;
};

// ---------------------------------------------------------------------------
// Rich source model
// ---------------------------------------------------------------------------
// The original Block/Paragraph model remains available for compatibility with
// the first paginator. New format adapters should populate DocumentTree. It
// preserves inline structure and source anchors so CSS, annotations, and
// reflow can be implemented without losing information at the EPUB boundary.

struct SourceSpan {
    std::string resource_id;
    std::size_t start_offset = 0;
    std::size_t end_offset = 0;

    [[nodiscard]] bool empty() const { return start_offset == end_offset; }
};

enum class InlineKind {
    Text,
    Image,
    Link,
    Ruby,
    FootnoteReference,
    HardBreak,
    Container,
};

struct InlineNode {
    InlineKind kind = InlineKind::Text;
    std::string text;
    std::string resource_id;
    TextStyle style;
    SourceSpan source;
    std::vector<InlineNode> children;
};

struct BlockNode {
    enum class Kind {
        Paragraph,
        Heading,
        Quote,
        List,
        ListItem,
        Table,
        Image,
        Rule,
        PageBreak,
    };

    Kind kind = Kind::Paragraph;
    int heading_level = 0;
    std::string resource_id;
    float width = 0.0F;
    float height = 0.0F;
    bool float_left = false;
    bool float_right = false;
    SourceSpan source;
    std::vector<InlineNode> inlines;
    std::vector<BlockNode> children;
};

struct DocumentSection {
    std::string id;
    std::string title;
    std::string source_resource_id;
    std::vector<BlockNode> blocks;
};

struct DocumentTree {
    BookFormat format = BookFormat::Unknown;
    BookMetadata metadata;
    PageProgression page_progression = PageProgression::LeftToRight;
    WritingMode writing_mode = WritingMode::HorizontalTb;
    std::vector<ResourceInfo> resources;
    std::vector<DocumentSection> sections;
};

// Temporary compatibility bridge. It intentionally flattens only the subset
// understood by the prototype paginator; the rich source tree itself remains
// available for the upcoming CSS/layout pipeline.
[[nodiscard]] BookDocument flatten_document_tree(const DocumentTree& document);

[[nodiscard]] LayoutResult paginate(const DocumentTree& document,
                                    const LayoutConfig& config = {});

[[nodiscard]] LayoutSnapshot make_layout_snapshot(
    const DocumentTree& document,
    const LayoutConfig& config = {},
    LayoutRevision revision = 1);

// A layout session owns one document and its most recent immutable snapshot.
// Platform bridges can keep this object behind an opaque handle instead of
// copying the entire document through JNI for every page request. The current
// implementation caches the complete snapshot; chapter/range caches can be
// added behind this contract without changing callers.
class LayoutSession {
public:
    explicit LayoutSession(BookDocument document = {});
    explicit LayoutSession(DocumentTree document);

    void replace_document(BookDocument document);
    void replace_document_tree(DocumentTree document);

    [[nodiscard]] const BookDocument& document() const { return document_; }
    [[nodiscard]] const DocumentTree* source_document() const {
        return source_document_ ? &*source_document_ : nullptr;
    }

    [[nodiscard]] const LayoutSnapshot& reflow(
        const LayoutConfig& config = {},
        LayoutRevision revision = 1);

    // Convenience contract for first-frame/nearby-page loading. The limited
    // snapshot remains cached independently because max_pages is part of the
    // layout configuration.
    [[nodiscard]] const LayoutSnapshot& reflow_prefix(
        const LayoutConfig& config,
        std::size_t max_pages,
        LayoutRevision revision = 1);

    [[nodiscard]] const LayoutSnapshot* snapshot() const {
        return snapshot_ ? &*snapshot_ : nullptr;
    }

    void invalidate() { snapshot_.reset(); }

private:
    BookDocument document_;
    std::optional<DocumentTree> source_document_;
    std::optional<LayoutSnapshot> snapshot_;
};

// This first paginator intentionally uses deterministic text metrics. It is a
// contract prototype, not the final shaping/layout implementation. HarfBuzz,
// ICU, images, tables, and CSS will be added behind the same public model.
[[nodiscard]] LayoutResult paginate(const BookDocument& document,
                                    const LayoutConfig& config = {});

[[nodiscard]] LayoutSnapshot make_layout_snapshot(
    const BookDocument& document,
    const LayoutConfig& config = {},
    LayoutRevision revision = 1);

[[nodiscard]] InteractionResult resolve_interaction(
    const InteractionPolicy& policy,
    const Viewport& viewport,
    const InteractionEvent& event);

[[nodiscard]] SelectionOverlayState make_selection_overlay(
    const LayoutSnapshot& snapshot,
    const DocumentRange& range,
    const Rect& safe_area = {});

[[nodiscard]] std::string to_string(BookFormat format);

[[nodiscard]] ResourceType resource_type_from_media_type(
    std::string_view media_type);

}  // namespace bookcore
