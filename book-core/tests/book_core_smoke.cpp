#if defined(NDEBUG)
#error "BookCore smoke tests require active assertions in optimized builds"
#endif

#include "book/core/book_core.h"

#include <cassert>
#include <iostream>

int main() {
    using namespace bookcore;

    BookDocument document;
    document.format = BookFormat::Epub;
    document.metadata.title = "BookCore smoke document";

    Chapter chapter;
    chapter.id = "chapter-1";
    chapter.title = "First chapter";

    Paragraph paragraph;
    paragraph.runs.push_back(TextRun{
        "BookCore owns the document model and pagination contract. "
        "This deliberately long paragraph crosses a page boundary so the "
        "smoke test verifies that pagination produces multiple pages. "
        "The source model remains independent from Android and rendering.",
        TextStyle{},
    });
    Block block;
    block.kind = Block::Kind::Paragraph;
    block.paragraph = paragraph;
    chapter.blocks.push_back(block);
    document.chapters.push_back(chapter);

    LayoutConfig config;
    config.viewport.height = 120.0F;
    config.viewport.margin_top = 10.0F;
    config.viewport.margin_bottom = 10.0F;
    config.typography.font_size = 16.0F;
    config.typography.line_height = 1.0F;
    config.approximate_characters_per_line = 16;

    const LayoutResult result = paginate(document, config);
    if (document.format != BookFormat::Epub ||
        to_string(document.format) != "epub" ||
        result.total_characters == 0 ||
        result.pages.size() < 2) {
        std::cerr << "BookCore smoke failed\n";
        return 1;
    }

    const LayoutSnapshot snapshot = make_layout_snapshot(document, config, 7);
    assert(snapshot.revision == 7);
    assert(snapshot.pages.size() == result.pages.size());
    assert(snapshot.fragments.size() == snapshot.pages.size());

    LayoutConfig prefix_config = config;
    prefix_config.max_pages = 1;
    const LayoutSnapshot prefix = make_layout_snapshot(
        document, prefix_config, 8);
    assert(prefix.pages.size() == 1);
    assert(prefix.fragments.size() == 1);

    InteractionPolicy policy;
    const Viewport viewport = config.viewport;
    const InteractionResult left_tap = resolve_interaction(
        policy, viewport, InteractionEvent{10.0F, 100.0F, 0.0F, 0.0F, 0U, true});
    const InteractionResult right_swipe = resolve_interaction(
        policy, viewport, InteractionEvent{200.0F, 100.0F, -120.0F, 0.0F, 0U, true});
    const InteractionResult vertical_swipe = resolve_interaction(
        policy, viewport, InteractionEvent{200.0F, 100.0F, 0.0F, -80.0F, 0U, true});
    const InteractionResult long_press = resolve_interaction(
        policy, viewport, InteractionEvent{200.0F, 100.0F, 0.0F, 0.0F, 600U, true});
    assert(left_tap.action == InteractionAction::PreviousPage);
    assert(right_swipe.action == InteractionAction::NextPage);
    assert(vertical_swipe.action == InteractionAction::Scroll);
    assert(vertical_swipe.scroll_delta > 0.0F);
    assert(long_press.action == InteractionAction::BeginSelection);

    const LayoutPage& first_page = snapshot.pages.front();
    const SelectionOverlayState overlay = make_selection_overlay(
        snapshot,
        DocumentRange{first_page.document_page.start, first_page.document_page.end},
        Rect{0.0F, 0.0F, config.viewport.width, config.viewport.height});
    assert(overlay.visible);
    assert(overlay.rects.size() == 1);
    assert(overlay.handles.size() == 2);
    assert(overlay.toolbar_bounds.width() > 0.0F);

    const LayoutPage& second_page = snapshot.pages.at(1);
    const SelectionOverlayState cross_page_overlay = make_selection_overlay(
        snapshot,
        DocumentRange{first_page.document_page.start, second_page.document_page.end},
        Rect{0.0F, 0.0F, config.viewport.width, config.viewport.height});
    assert(cross_page_overlay.visible);
    assert(cross_page_overlay.rects.size() >= 2);
    assert(cross_page_overlay.handles.size() == 2);

    const auto second_page_only = make_selection_overlay(
        snapshot, DocumentRange{second_page.document_page.start, second_page.document_page.end},
        Rect{0.0F, 0.0F, config.viewport.width, config.viewport.height});
    assert(second_page_only.visible && second_page_only.rects.size() == 1);
    assert(second_page_only.rects.front().page_index == 1);
    const auto collapsed_boundary = make_selection_overlay(
        snapshot, DocumentRange{first_page.document_page.end, first_page.document_page.end},
        Rect{0.0F, 0.0F, config.viewport.width, config.viewport.height});
    assert(!collapsed_boundary.visible && collapsed_boundary.rects.empty());
    const auto reversed_selection = make_selection_overlay(
        snapshot, DocumentRange{second_page.document_page.end, first_page.document_page.start},
        Rect{0.0F, 0.0F, config.viewport.width, config.viewport.height});
    assert(!reversed_selection.visible && reversed_selection.rects.empty());

    assert(resource_type_from_media_type("image/png") == ResourceType::Image);
    assert(resource_type_from_media_type("font/woff2") == ResourceType::Font);
    assert(resource_type_from_media_type("video/mp4") == ResourceType::Video);
    assert(resource_type_from_media_type("text/css") == ResourceType::StyleSheet);

    DocumentTree rich_document;
    rich_document.format = BookFormat::Epub;
    rich_document.metadata.title = "Rich source model";
    DocumentSection rich_section;
    rich_section.id = "section-1";
    rich_section.source_resource_id = "text/chapter.xhtml";
    BlockNode rich_paragraph;
    rich_paragraph.kind = BlockNode::Kind::Paragraph;
    InlineNode normal_text;
    normal_text.kind = InlineKind::Text;
    normal_text.text = "normal ";
    normal_text.style.font_family = "Noto Serif CJK SC";
    InlineNode linked_text;
    linked_text.kind = InlineKind::Link;
    InlineNode linked_child;
    linked_child.kind = InlineKind::Text;
    linked_child.text = "linked";
    linked_child.style.bold = true;
    linked_text.children.push_back(linked_child);
    rich_paragraph.inlines.push_back(normal_text);
    rich_paragraph.inlines.push_back(linked_text);
    rich_section.blocks.push_back(rich_paragraph);
    BlockNode image;
    image.kind = BlockNode::Kind::Image;
    image.resource_id = "images/cover.png";
    rich_section.blocks.push_back(image);
    rich_document.sections.push_back(rich_section);

    const BookDocument flattened = flatten_document_tree(rich_document);
    assert(flattened.chapters.size() == 1);
    assert(flattened.chapters.front().blocks.size() == 2);
    assert(flattened.chapters.front().blocks.front().paragraph.runs.size() == 2);
    assert(flattened.chapters.front().blocks.front().paragraph.runs[1].style.bold);
    assert(flattened.chapters.front().blocks.back().image.resource_id ==
           "images/cover.png");

    ComputedStyle inherited_style;
    inherited_style.text.font_size = 18.0F;
    inherited_style.text.font_family = "Noto Serif";
    inherited_style.text.bold = true;
    StyleOverrides local_style;
    local_style.font_size = 21.0F;
    local_style.italic = true;
    local_style.bold = false;
    const ComputedStyle resolved_style = resolve_style(inherited_style, local_style);
    assert(resolved_style.text.font_size == 21.0F);
    assert(resolved_style.text.font_family == "Noto Serif");
    assert(!resolved_style.text.bold);
    assert(resolved_style.text.italic);

    LayoutSession session(document);
    const LayoutSnapshot& cached_first = session.reflow(config, 10);
    const LayoutSnapshot& cached_second = session.reflow(config, 11);
    assert(&cached_first == &cached_second);
    // The revision identifies the immutable geometry, so a cache hit keeps
    // the original revision instead of mutating a snapshot already in use.
    assert(cached_second.revision == 10);
    const LayoutSnapshot& cached_prefix = session.reflow_prefix(config, 1, 11);
    assert(cached_prefix.pages.size() == 1);
    assert(cached_prefix.config.max_pages == 1);
    LayoutConfig changed_config = config;
    changed_config.typography.font_size = 20.0F;
    const LayoutSnapshot& changed = session.reflow(changed_config, 12);
    assert(&changed == session.snapshot());
    assert(changed.revision == 12);

    std::cout << "BookCore smoke passed: " << result.pages.size() << " pages\n";
    return 0;
}
