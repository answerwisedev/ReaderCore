#include "book/core/book_core.h"

#include <algorithm>
#include <cmath>
#include <tuple>
#include <utility>

namespace bookcore {
namespace {

std::size_t paragraphLength(const Paragraph& paragraph) {
    std::size_t length = 0;
    for (const TextRun& run : paragraph.runs) {
        length += run.text.size();
    }
    return length;
}

std::size_t blockLength(const Block& block) {
    if (block.kind == Block::Kind::Paragraph || block.kind == Block::Kind::Heading) {
        return paragraphLength(block.paragraph);
    }
    return 1;
}

std::string paragraphText(const Paragraph& paragraph) {
    std::string text;
    for (const TextRun& run : paragraph.runs) {
        text += run.text;
    }
    return text;
}

FragmentKind fragmentKind(const Block& block) {
    switch (block.kind) {
        case Block::Kind::Image: return FragmentKind::Image;
        case Block::Kind::Rule: return FragmentKind::Rule;
        case Block::Kind::PageBreak: return FragmentKind::Placeholder;
        case Block::Kind::Paragraph:
        case Block::Kind::Heading: return FragmentKind::Text;
    }
    return FragmentKind::Placeholder;
}

bool positionLess(const TextPosition& left, const TextPosition& right) {
    return std::tie(left.chapter_index,
                    left.block_index,
                    left.inline_index,
                    left.text_offset) <
           std::tie(right.chapter_index,
                    right.block_index,
                    right.inline_index,
                    right.text_offset);
}

bool rangesIntersect(const DocumentRange& left, const DocumentRange& right) {
    // Document offsets are half-open, like text substrings. Merely touching a
    // page/fragment boundary must not select the adjacent fragment; invalid or
    // collapsed ranges contain no text either.
    return positionLess(left.start, left.end) && positionLess(right.start, right.end) &&
           positionLess(left.start, right.end) && positionLess(right.start, left.end);
}

float clampValue(float value, float low, float high) {
    return std::max(low, std::min(value, high));
}

bool sameLayoutConfig(const LayoutConfig& left, const LayoutConfig& right) {
    return left.viewport.width == right.viewport.width &&
           left.viewport.height == right.viewport.height &&
           left.viewport.margin_left == right.viewport.margin_left &&
           left.viewport.margin_top == right.viewport.margin_top &&
           left.viewport.margin_right == right.viewport.margin_right &&
           left.viewport.margin_bottom == right.viewport.margin_bottom &&
           left.typography.font_size == right.typography.font_size &&
           left.typography.line_height == right.typography.line_height &&
           left.typography.paragraph_spacing == right.typography.paragraph_spacing &&
           left.typography.letter_spacing == right.typography.letter_spacing &&
           left.approximate_characters_per_line == right.approximate_characters_per_line &&
           left.max_pages == right.max_pages;
}

}  // namespace

ComputedStyle resolve_style(const ComputedStyle& inherited,
                            const StyleOverrides& overrides) {
    ComputedStyle result = inherited;
    if (overrides.font_size) result.text.font_size = *overrides.font_size;
    if (overrides.foreground) result.text.foreground = *overrides.foreground;
    if (overrides.bold) result.text.bold = *overrides.bold;
    if (overrides.italic) result.text.italic = *overrides.italic;
    if (overrides.font_family) result.text.font_family = *overrides.font_family;
    if (overrides.letter_spacing) result.text.letter_spacing = *overrides.letter_spacing;
    if (overrides.underline) result.text.underline = *overrides.underline;
    if (overrides.strike) result.text.strike = *overrides.strike;
    if (overrides.line_height) result.line_height = *overrides.line_height;
    if (overrides.paragraph_spacing) {
        result.paragraph_spacing = *overrides.paragraph_spacing;
    }
    return result;
}

namespace {

void appendInlineText(const InlineNode& node, Paragraph& paragraph) {
    if (node.kind == InlineKind::Text) {
        if (!node.text.empty()) {
            paragraph.runs.push_back(TextRun{node.text, node.style});
        }
        return;
    }

    // Link, ruby, and footnote nodes retain their semantic kind in the rich
    // tree. The compatibility paginator only needs their visible text, so
    // recursively collect it until the real inline layout engine is active.
    for (const InlineNode& child : node.children) {
        appendInlineText(child, paragraph);
    }
    if (node.children.empty() && !node.text.empty()) {
        paragraph.runs.push_back(TextRun{node.text, node.style});
    }
}

void appendFlattenedBlock(const BlockNode& node, Chapter& chapter) {
    if (node.kind == BlockNode::Kind::Image) {
        Block block;
        block.kind = Block::Kind::Image;
        block.image.resource_id = node.resource_id;
        chapter.blocks.push_back(std::move(block));
        return;
    }
    if (node.kind == BlockNode::Kind::Rule) {
        Block block;
        block.kind = Block::Kind::Rule;
        chapter.blocks.push_back(std::move(block));
        return;
    }
    if (node.kind == BlockNode::Kind::PageBreak) {
        Block block;
        block.kind = Block::Kind::PageBreak;
        chapter.blocks.push_back(std::move(block));
        return;
    }

    Paragraph paragraph;
    for (const InlineNode& inline_node : node.inlines) {
        appendInlineText(inline_node, paragraph);
    }
    if (!paragraph.runs.empty() || node.children.empty()) {
        Block block;
        block.kind = node.kind == BlockNode::Kind::Heading
            ? Block::Kind::Heading
            : Block::Kind::Paragraph;
        block.heading_level = node.heading_level;
        block.paragraph = std::move(paragraph);
        chapter.blocks.push_back(std::move(block));
    }
    for (const BlockNode& child : node.children) {
        appendFlattenedBlock(child, chapter);
    }
}

}  // namespace

BookDocument flatten_document_tree(const DocumentTree& document) {
    BookDocument result;
    result.format = document.format;
    result.metadata = document.metadata;
    result.chapters.reserve(document.sections.size());
    for (const DocumentSection& section : document.sections) {
        Chapter chapter;
        chapter.id = section.id;
        chapter.title = section.title;
        chapter.blocks.reserve(section.blocks.size());
        for (const BlockNode& block : section.blocks) {
            appendFlattenedBlock(block, chapter);
        }
        result.chapters.push_back(std::move(chapter));
    }
    return result;
}

LayoutSession::LayoutSession(BookDocument document)
    : document_(std::move(document)) {}

LayoutSession::LayoutSession(DocumentTree document) {
    replace_document_tree(std::move(document));
}

void LayoutSession::replace_document(BookDocument document) {
    document_ = std::move(document);
    source_document_.reset();
    snapshot_.reset();
}

void LayoutSession::replace_document_tree(DocumentTree document) {
    source_document_ = std::move(document);
    document_ = flatten_document_tree(*source_document_);
    snapshot_.reset();
}

const LayoutSnapshot& LayoutSession::reflow(const LayoutConfig& config,
                                             LayoutRevision revision) {
    if (!snapshot_ || !sameLayoutConfig(snapshot_->config, config)) {
        snapshot_ = source_document_
            ? make_layout_snapshot(*source_document_, config, revision)
            : make_layout_snapshot(document_, config, revision);
    }
    return *snapshot_;
}

const LayoutSnapshot& LayoutSession::reflow_prefix(const LayoutConfig& config,
                                                    std::size_t max_pages,
                                                    LayoutRevision revision) {
    if (max_pages == 0) return reflow(config, revision);
    LayoutConfig limited = config;
    limited.max_pages = max_pages;
    return reflow(limited, revision);
}

namespace {

struct RichInlineSegment {
    FragmentKind kind = FragmentKind::Text;
    std::size_t inline_index = 0;
    std::string text;
    std::string resource_id;
    TextStyle style;
};

void collectRichInlineSegments(const InlineNode& node,
                               std::size_t inline_index,
                               const TextStyle& inherited,
                               std::vector<RichInlineSegment>& output) {
    TextStyle style = inherited;
    style.bold = inherited.bold || node.style.bold;
    style.italic = inherited.italic || node.style.italic;
    style.underline = inherited.underline || node.style.underline;
    style.strike = inherited.strike || node.style.strike;
    if (!node.style.font_family.empty()) style.font_family = node.style.font_family;
    if (node.style.letter_spacing != 0.0F) {
        style.letter_spacing = node.style.letter_spacing;
    }

    switch (node.kind) {
        case InlineKind::Text:
            if (!node.text.empty()) {
                output.push_back(RichInlineSegment{
                    FragmentKind::Text,
                    inline_index,
                    node.text,
                    {},
                    style,
                });
            }
            return;
        case InlineKind::Image:
            output.push_back(RichInlineSegment{
                FragmentKind::Image,
                inline_index,
                {},
                node.resource_id,
                style,
            });
            return;
        case InlineKind::HardBreak:
            output.push_back(RichInlineSegment{
                FragmentKind::Text,
                inline_index,
                "\n",
                {},
                style,
            });
            return;
        case InlineKind::Link:
        case InlineKind::Ruby:
        case InlineKind::FootnoteReference:
        case InlineKind::Container:
            for (const InlineNode& child : node.children) {
                collectRichInlineSegments(child, inline_index, style, output);
            }
            return;
    }
}

std::size_t richInlineLength(const InlineNode& node) {
    if (node.kind == InlineKind::Text) return node.text.size();
    if (node.kind == InlineKind::Image || node.kind == InlineKind::HardBreak) {
        return 1;
    }
    std::size_t result = node.text.size();
    for (const InlineNode& child : node.children) {
        result += richInlineLength(child);
    }
    return result;
}

std::size_t richBlockLength(const BlockNode& block) {
    std::size_t result = block.kind == BlockNode::Kind::PageBreak ? 0 : 1;
    for (const InlineNode& inline_node : block.inlines) {
        result += richInlineLength(inline_node);
    }
    for (const BlockNode& child : block.children) {
        result += richBlockLength(child);
    }
    return result;
}

}  // namespace

LayoutSnapshot make_layout_snapshot(const DocumentTree& document,
                                    const LayoutConfig& config,
                                    LayoutRevision revision) {
    LayoutSnapshot snapshot;
    snapshot.revision = revision;
    snapshot.config = config;
    snapshot.page_progression = document.page_progression;
    snapshot.writing_mode = document.writing_mode;

    const Rect content_bounds{
        config.viewport.margin_left,
        config.viewport.margin_top,
        std::max(config.viewport.margin_left,
                 config.viewport.width - config.viewport.margin_right),
        std::max(config.viewport.margin_top,
                 config.viewport.height - config.viewport.margin_bottom),
    };
    const std::size_t chars_per_line = std::max<std::size_t>(
        1, config.approximate_characters_per_line);
    const float line_height = std::max(
        1.0F, config.typography.font_size * config.typography.line_height);
    const std::size_t lines_per_page = std::max<std::size_t>(1,
        static_cast<std::size_t>(std::floor(
            std::max(1.0F, content_bounds.height()) / line_height)));

    std::size_t current_page_lines = 0;
    bool page_has_content = false;
    bool stop_after_limit = false;
    std::size_t page_first_fragment = 0;
    TextPosition page_start{};
    TextPosition page_end{};
    std::size_t current_chapter = 0;
    float cursor_y = content_bounds.top;

    struct ActiveFloat {
        float left = 0.0F;
        float right = 0.0F;
        float bottom = 0.0F;
    };
    std::vector<ActiveFloat> active_floats;

    auto prune_floats = [&]() {
        active_floats.erase(
            std::remove_if(
                active_floats.begin(),
                active_floats.end(),
                [&](const ActiveFloat& value) { return value.bottom <= cursor_y; }),
            active_floats.end());
    };

    auto current_line_bounds = [&]() {
        prune_floats();
        Rect bounds = content_bounds;
        for (const ActiveFloat& value : active_floats) {
            if (value.left > content_bounds.left) {
                bounds.right = std::min(bounds.right, value.left);
            } else {
                bounds.left = std::max(bounds.left, value.right);
            }
        }
        if (bounds.right <= bounds.left) return content_bounds;
        return bounds;
    };

    auto begin_page = [&](const TextPosition& position) {
        if (!page_has_content) {
            page_has_content = true;
            page_first_fragment = snapshot.fragments.size();
            page_start = position;
            page_end = position;
            cursor_y = content_bounds.top;
            current_page_lines = 0;
            active_floats.clear();
        }
    };

    auto finish_page = [&]() {
        if (!page_has_content) return;
        Page page;
        page.chapter_index = current_chapter;
        page.start = page_start;
        page.end = page_end;
        page.block_count = page.end.block_index >= page.start.block_index
            ? page.end.block_index - page.start.block_index + 1
            : 0;
        snapshot.pagination.pages.push_back(page);
        snapshot.pages.push_back(LayoutPage{
            page,
            content_bounds,
            page_first_fragment,
            snapshot.fragments.size() - page_first_fragment,
        });
        if (config.max_pages > 0 &&
            snapshot.pages.size() >= config.max_pages) {
            stop_after_limit = true;
        }
        page_has_content = false;
        current_page_lines = 0;
        cursor_y = content_bounds.top;
        active_floats.clear();
    };

    auto add_fragment = [&](FragmentKind kind,
                            const TextPosition& start,
                            const TextPosition& end,
                            std::string text,
                            std::string resource_id,
                            TextStyle style,
                            std::size_t required_lines,
                            float height,
                            float left,
                            float right) {
        if (stop_after_limit) return;
        required_lines = std::max<std::size_t>(1, required_lines);
        if (page_has_content &&
            current_page_lines + required_lines > lines_per_page) {
            finish_page();
        }
        begin_page(start);
        const std::size_t available_lines = lines_per_page - current_page_lines;
        const std::size_t actual_lines = std::min(required_lines,
                                                  std::max<std::size_t>(1, available_lines));
        const float actual_height = std::min(
            height * static_cast<float>(actual_lines),
            std::max(1.0F, content_bounds.bottom - cursor_y));
        const std::size_t page_index = snapshot.pages.size();
        snapshot.fragments.push_back(LayoutFragment{
            kind,
            DocumentRange{start, end},
            Rect{left, cursor_y, right, cursor_y + actual_height},
            page_index,
            std::move(resource_id),
            std::move(text),
            std::move(style),
        });
        cursor_y += actual_height;
        current_page_lines += actual_lines;
        page_end = end;
        if (current_page_lines >= lines_per_page) finish_page();
    };

    TextStyle base_style;
    base_style.font_size = config.typography.font_size;

    for (std::size_t chapter_index = 0;
         chapter_index < document.sections.size();
         ++chapter_index) {
        if (stop_after_limit) break;
        current_chapter = chapter_index;
        const DocumentSection& section = document.sections[chapter_index];
        std::size_t section_characters = 0;

        std::function<void(const BlockNode&, std::size_t)> emit_block;
        emit_block = [&](const BlockNode& block, std::size_t block_index) {
            if (stop_after_limit) return;
            section_characters += richBlockLength(block);
            if (block.kind == BlockNode::Kind::PageBreak) {
                finish_page();
                return;
            }

            const TextPosition block_position{chapter_index, block_index, 0, 0};
            if (block.kind == BlockNode::Kind::Image) {
                const float image_height = block.height > 0.0F
                    ? block.height
                    : line_height * 6.0F;
                const float image_width = std::clamp(
                    block.width > 0.0F
                        ? block.width
                        : content_bounds.width() * 0.4F,
                    1.0F,
                    std::max(1.0F, content_bounds.width()));
                const TextPosition end{chapter_index, block_index, 1, 0};
                if ((block.float_left || block.float_right) && image_height > 0.0F) {
                    if (page_has_content &&
                        cursor_y + image_height > content_bounds.bottom &&
                        current_page_lines > 0) {
                        finish_page();
                    }
                    begin_page(block_position);
                    const float left = block.float_right
                        ? content_bounds.right - image_width
                        : content_bounds.left;
                    const float right = left + image_width;
                    const float actual_height = std::min(
                        image_height,
                        std::max(1.0F, content_bounds.bottom - cursor_y));
                    snapshot.fragments.push_back(LayoutFragment{
                        FragmentKind::Image,
                        DocumentRange{block_position, end},
                        Rect{left, cursor_y, right, cursor_y + actual_height},
                        snapshot.pages.size(),
                        block.resource_id,
                        {},
                        base_style,
                    });
                    page_end = end;
                    active_floats.push_back(ActiveFloat{left, right,
                                                        cursor_y + actual_height});
                } else {
                    add_fragment(
                        FragmentKind::Image,
                        block_position,
                        end,
                        {},
                        block.resource_id,
                        base_style,
                        std::max<std::size_t>(1, static_cast<std::size_t>(
                            std::ceil(image_height / line_height))),
                        line_height,
                        content_bounds.left,
                        content_bounds.right);
                }
            } else if (block.kind == BlockNode::Kind::Rule) {
                const TextPosition end{chapter_index, block_index, 1, 0};
                add_fragment(FragmentKind::Rule, block_position, end, {}, {},
                             base_style, 1, 2.0F,
                             content_bounds.left, content_bounds.right);
            } else {
                std::vector<RichInlineSegment> segments;
                for (std::size_t inline_index = 0;
                     inline_index < block.inlines.size();
                     ++inline_index) {
                    collectRichInlineSegments(
                        block.inlines[inline_index],
                        inline_index,
                        base_style,
                        segments);
                }
                if (segments.empty() && block.children.empty()) {
                    const TextPosition end{chapter_index, block_index, 0, 0};
                    const Rect line_bounds = current_line_bounds();
                    add_fragment(FragmentKind::Text, block_position, end, {}, {},
                                 base_style, 1, line_height,
                                 line_bounds.left, line_bounds.right);
                }
                for (const RichInlineSegment& segment : segments) {
                    if (segment.kind == FragmentKind::Image) {
                        const TextPosition start{
                            chapter_index, block_index, 0, segment.inline_index};
                        const TextPosition end{
                            chapter_index, block_index, 1, segment.inline_index};
                        add_fragment(FragmentKind::Image, start, end, {},
                                     segment.resource_id, segment.style, 6,
                                     line_height,
                                     content_bounds.left, content_bounds.right);
                        continue;
                    }
                    if (segment.text == "\n") {
                        const TextPosition start{
                            chapter_index, block_index, 0, segment.inline_index};
                        const TextPosition end{
                            chapter_index, block_index, 1, segment.inline_index};
                        const Rect line_bounds = current_line_bounds();
                        add_fragment(FragmentKind::Text, start, end, "\n", {},
                                     segment.style, 1, line_height,
                                     line_bounds.left, line_bounds.right);
                        continue;
                    }
                    std::size_t offset = 0;
                    while (offset < segment.text.size()) {
                        if (page_has_content &&
                            current_page_lines >= lines_per_page) {
                            finish_page();
                        }
                        const Rect line_bounds = current_line_bounds();
                        const float full_width = std::max(1.0F,
                                                          content_bounds.width());
                        const float available_width = std::max(1.0F,
                                                               line_bounds.width());
                        const std::size_t line_capacity = std::max<std::size_t>(
                            1,
                            static_cast<std::size_t>(std::floor(
                                static_cast<float>(chars_per_line) *
                                available_width / full_width)));
                        const std::size_t count = std::min(
                            line_capacity, segment.text.size() - offset);
                        const TextPosition start{
                            chapter_index, block_index, offset, segment.inline_index};
                        const TextPosition end{
                            chapter_index, block_index, offset + count,
                            segment.inline_index};
                        add_fragment(
                            FragmentKind::Text,
                            start,
                            end,
                            segment.text.substr(offset, count),
                            {},
                            segment.style,
                            1,
                            line_height,
                            line_bounds.left,
                            line_bounds.right);
                        offset += count;
                    }
                }
            }
            for (const BlockNode& child : block.children) {
                if (stop_after_limit) break;
                emit_block(child, block_index);
            }
        };

        for (std::size_t block_index = 0;
             block_index < section.blocks.size();
             ++block_index) {
            if (stop_after_limit) break;
            emit_block(section.blocks[block_index], block_index);
        }
        if (stop_after_limit) break;
        finish_page();
        if (section.blocks.empty()) {
            current_page_lines = 0;
            page_has_content = true;
            page_start = TextPosition{chapter_index, 0, 0, 0};
            page_end = page_start;
            page_first_fragment = snapshot.fragments.size();
            finish_page();
        }
        snapshot.pagination.total_characters += section_characters;
    }
    return snapshot;
}

LayoutResult paginate(const DocumentTree& document, const LayoutConfig& config) {
    return make_layout_snapshot(document, config, 1).pagination;
}

LayoutResult paginate(const BookDocument& document, const LayoutConfig& config) {
    LayoutResult result;
    const std::size_t charsPerLine = std::max<std::size_t>(1, config.approximate_characters_per_line);
    const float contentHeight = std::max(1.0F,
        config.viewport.height - config.viewport.margin_top - config.viewport.margin_bottom);
    const float lineHeight = std::max(1.0F,
        config.typography.font_size * config.typography.line_height);
    const std::size_t linesPerPage = std::max<std::size_t>(1,
        static_cast<std::size_t>(std::floor(contentHeight / lineHeight)));

    bool limit_reached = false;
    for (std::size_t chapterIndex = 0;
         chapterIndex < document.chapters.size() && !limit_reached;
         ++chapterIndex) {
        const Chapter& chapter = document.chapters[chapterIndex];
        std::size_t pageStartBlock = 0;
        std::size_t pageStartOffset = 0;
        std::size_t pageEndBlock = 0;
        std::size_t pageEndOffset = 0;
        std::size_t block = 0;
        std::size_t usedLines = 0;
        std::size_t chapterCharacters = 0;

        auto emitPage = [&]() {
            if (config.max_pages > 0 &&
                result.pages.size() >= config.max_pages) {
                limit_reached = true;
                return;
            }
            Page page;
            page.chapter_index = chapterIndex;
            page.start = TextPosition{chapterIndex, pageStartBlock, 0};
            page.start.text_offset = pageStartOffset;
            page.end = TextPosition{chapterIndex, pageEndBlock, 0};
            page.end.text_offset = pageEndOffset;
            page.block_count = pageEndBlock >= pageStartBlock
                ? pageEndBlock - pageStartBlock + 1
                : 0;
            result.pages.push_back(page);
            if (config.max_pages > 0 &&
                result.pages.size() >= config.max_pages) {
                limit_reached = true;
            }
            pageStartBlock = pageEndBlock;
            pageStartOffset = pageEndOffset;
            usedLines = 0;
        };

        while (block < chapter.blocks.size() && !limit_reached) {
            const Block& current = chapter.blocks[block];
            const std::size_t blockChars = blockLength(current);
            chapterCharacters += blockChars;

            if (current.kind == Block::Kind::PageBreak) {
                pageEndBlock = block;
                pageEndOffset = 0;
                if (pageEndBlock > pageStartBlock || usedLines != 0) {
                    emitPage();
                }
                ++block;
                pageStartBlock = block;
                pageStartOffset = 0;
                continue;
            }

            const bool textBlock = current.kind == Block::Kind::Paragraph ||
                                   current.kind == Block::Kind::Heading;
            if (!textBlock) {
                std::size_t required_lines = 1;
                if (current.kind == Block::Kind::Image) {
                    const float image_height = current.image.height > 0.0F
                        ? current.image.height
                        : lineHeight * 6.0F;
                    required_lines = std::max<std::size_t>(1,
                        static_cast<std::size_t>(std::ceil(image_height / lineHeight)));
                    required_lines = std::min(required_lines, linesPerPage);
                }
                if (usedLines != 0 && usedLines + required_lines > linesPerPage) {
                    emitPage();
                }
                if (usedLines == 0) {
                    pageStartBlock = block;
                    pageStartOffset = 0;
                }
                usedLines += required_lines;
                pageEndBlock = block;
                pageEndOffset = 1;
                if (usedLines == linesPerPage) emitPage();
                ++block;
                continue;
            }
            std::size_t offset = 0;
            const std::size_t contentLength = blockChars;
            while (offset < contentLength && !limit_reached) {
                if (usedLines == linesPerPage) {
                    emitPage();
                }

                if (usedLines == 0) {
                    pageStartBlock = block;
                    pageStartOffset = offset;
                }

                const std::size_t availableLines = linesPerPage - usedLines;
                const std::size_t capacity = availableLines * charsPerLine;
                const std::size_t consumed = std::min(contentLength - offset,
                                                       std::max<std::size_t>(1, capacity));
                const std::size_t lineCount = std::max<std::size_t>(
                    1, (consumed + charsPerLine - 1) / charsPerLine);

                offset += consumed;
                usedLines += lineCount;
                pageEndBlock = block;
                pageEndOffset = offset;

                if (usedLines == linesPerPage) {
                    emitPage();
                }
            }
            ++block;
        }

        if (limit_reached) break;
        if (chapter.blocks.empty()) {
            pageEndBlock = 0;
            pageEndOffset = 0;
            emitPage();
        } else if (usedLines != 0) {
            emitPage();
        }
        result.total_characters += chapterCharacters;
    }

    return result;
}

LayoutSnapshot make_layout_snapshot(const BookDocument& document,
                                    const LayoutConfig& config,
                                    LayoutRevision revision) {
    LayoutSnapshot snapshot;
    snapshot.revision = revision;
    snapshot.config = config;
    snapshot.pagination = paginate(document, config);

    const Rect content_bounds{
        config.viewport.margin_left,
        config.viewport.margin_top,
        std::max(config.viewport.margin_left,
                 config.viewport.width - config.viewport.margin_right),
        std::max(config.viewport.margin_top,
                 config.viewport.height - config.viewport.margin_bottom),
    };

    snapshot.pages.reserve(snapshot.pagination.pages.size());
    snapshot.fragments.reserve(snapshot.pagination.pages.size() * 2);
    const std::size_t chars_per_line = std::max<std::size_t>(
        1, config.approximate_characters_per_line);
    const float line_height = std::max(
        1.0F, config.typography.font_size * config.typography.line_height);
    for (std::size_t page_index = 0;
         page_index < snapshot.pagination.pages.size();
         ++page_index) {
        const Page& page = snapshot.pagination.pages[page_index];
        const std::size_t first_fragment = snapshot.fragments.size();
        float cursor_y = content_bounds.top;
        if (page.chapter_index < document.chapters.size()) {
            const Chapter& chapter = document.chapters[page.chapter_index];
            if (!chapter.blocks.empty()) {
                const std::size_t last_block = std::min(
                    page.end.block_index, chapter.blocks.size() - 1);
                for (std::size_t block_index = page.start.block_index;
                     block_index <= last_block;
                     ++block_index) {
                    const Block& block = chapter.blocks[block_index];
                    const bool text_block = block.kind == Block::Kind::Paragraph ||
                                            block.kind == Block::Kind::Heading;
                    const std::size_t start_offset = block_index == page.start.block_index
                        ? page.start.text_offset
                        : 0;
                    const std::size_t end_offset = block_index == page.end.block_index
                        ? page.end.text_offset
                        : blockLength(block);
                    float fragment_height = line_height;
                    std::string text;
                    TextStyle style;
                    if (text_block) {
                        const std::string full_text = paragraphText(block.paragraph);
                        const std::size_t safe_start = std::min(start_offset, full_text.size());
                        const std::size_t safe_end = std::min(
                            std::max(safe_start, end_offset), full_text.size());
                        text = full_text.substr(safe_start, safe_end - safe_start);
                        const std::size_t lines = std::max<std::size_t>(1,
                            (text.size() + chars_per_line - 1) / chars_per_line);
                        fragment_height = line_height * static_cast<float>(lines);
                        if (!block.paragraph.runs.empty()) {
                            style = block.paragraph.runs.front().style;
                        }
                    } else if (block.kind == Block::Kind::Image) {
                        fragment_height = block.image.height > 0.0F
                            ? block.image.height
                            : line_height * 6.0F;
                    } else if (block.kind == Block::Kind::Rule) {
                        fragment_height = 2.0F;
                    }
                    fragment_height = std::min(
                        fragment_height, std::max(1.0F, content_bounds.bottom - cursor_y));
                    snapshot.fragments.push_back(LayoutFragment{
                        fragmentKind(block),
                        DocumentRange{
                            TextPosition{page.chapter_index, block_index, start_offset},
                            TextPosition{page.chapter_index, block_index, end_offset},
                        },
                        Rect{content_bounds.left, cursor_y, content_bounds.right,
                             cursor_y + fragment_height},
                        page_index,
                        block.image.resource_id,
                        std::move(text),
                        style,
                    });
                    cursor_y += fragment_height;
                }
            }
        }
        snapshot.pages.push_back(LayoutPage{
            page,
            content_bounds,
            first_fragment,
            snapshot.fragments.size() - first_fragment,
        });
    }
    return snapshot;
}

InteractionResult resolve_interaction(const InteractionPolicy& policy,
                                      const Viewport& viewport,
                                      const InteractionEvent& event) {
    InteractionResult result;
    if (!event.is_release) {
        return result;
    }

    const float distance_x = std::abs(event.delta_x);
    const float distance_y = std::abs(event.delta_y);
    if (event.duration_millis >= policy.long_press_millis &&
        distance_x < policy.horizontal_swipe_threshold &&
        distance_y < policy.vertical_swipe_threshold) {
        result.action = InteractionAction::BeginSelection;
        return result;
    }

    if (policy.allow_horizontal_swipe &&
        distance_x >= policy.horizontal_swipe_threshold &&
        distance_x >= distance_y) {
        const bool finger_moves_left = event.delta_x < 0.0F;
        const bool advances = policy.page_progression == PageProgression::RightToLeft
            ? finger_moves_left == false
            : finger_moves_left;
        result.action = advances
            ? InteractionAction::NextPage
            : InteractionAction::PreviousPage;
        return result;
    }

    if (policy.allow_vertical_scroll &&
        distance_y >= policy.vertical_swipe_threshold &&
        distance_y > distance_x) {
        result.action = InteractionAction::Scroll;
        // Content moves opposite to the user's finger.
        result.scroll_delta = -event.delta_y;
        return result;
    }

    if (distance_x <= policy.horizontal_swipe_threshold &&
        distance_y <= policy.vertical_swipe_threshold &&
        policy.edge_tap_turns_pages) {
        const float edge_width = viewport.width *
                                 clampValue(policy.edge_zone_fraction, 0.0F, 0.5F);
        if (event.x <= edge_width) {
            result.action = policy.page_progression == PageProgression::RightToLeft
                ? InteractionAction::NextPage
                : InteractionAction::PreviousPage;
            return result;
        }
        if (event.x >= viewport.width - edge_width) {
            result.action = policy.page_progression == PageProgression::RightToLeft
                ? InteractionAction::PreviousPage
                : InteractionAction::NextPage;
            return result;
        }
    }

    if (policy.tap_center_toggles_controls) {
        result.action = InteractionAction::ToggleControls;
    }
    return result;
}

SelectionOverlayState make_selection_overlay(const LayoutSnapshot& snapshot,
                                              const DocumentRange& range,
                                              const Rect& safe_area) {
    SelectionOverlayState overlay;
    overlay.range = range;
    if (snapshot.empty() || range.empty()) {
        return overlay;
    }

    for (const LayoutFragment& fragment : snapshot.fragments) {
        if (!rangesIntersect(fragment.range, range)) {
            continue;
        }
        overlay.rects.push_back(SelectionRect{fragment.bounds, fragment.page_index});
    }
    if (overlay.rects.empty()) {
        return overlay;
    }

    overlay.visible = true;
    const SelectionRect& first = overlay.rects.front();
    const SelectionRect& last = overlay.rects.back();
    constexpr float handle_width = 3.0F;
    constexpr float handle_height = 28.0F;
    overlay.handles.push_back(SelectionHandle{
        Rect{first.bounds.left - handle_width / 2.0F,
             first.bounds.bottom - handle_height,
             first.bounds.left + handle_width / 2.0F,
             first.bounds.bottom},
        true,
    });
    overlay.handles.push_back(SelectionHandle{
        Rect{last.bounds.right - handle_width / 2.0F,
             last.bounds.bottom,
             last.bounds.right + handle_width / 2.0F,
             last.bounds.bottom + handle_height},
        false,
    });

    const Rect viewport = safe_area.width() > 0.0F && safe_area.height() > 0.0F
        ? safe_area
        : Rect{0.0F, 0.0F, snapshot.config.viewport.width,
               snapshot.config.viewport.height};
    constexpr float toolbar_width = 240.0F;
    constexpr float toolbar_height = 56.0F;
    const float center_x = (first.bounds.left + last.bounds.right) / 2.0F;
    float toolbar_left = center_x - toolbar_width / 2.0F;
    float toolbar_top = first.bounds.top - toolbar_height - 12.0F;
    if (toolbar_top < viewport.top) {
        toolbar_top = last.bounds.bottom + 12.0F;
    }
    toolbar_left = clampValue(toolbar_left, viewport.left,
                              std::max(viewport.left, viewport.right - toolbar_width));
    toolbar_top = clampValue(toolbar_top, viewport.top,
                             std::max(viewport.top, viewport.bottom - toolbar_height));
    overlay.toolbar_bounds = Rect{
        toolbar_left,
        toolbar_top,
        toolbar_left + toolbar_width,
        toolbar_top + toolbar_height,
    };
    return overlay;
}

std::string to_string(BookFormat format) {
    switch (format) {
        case BookFormat::Epub: return "epub";
        case BookFormat::Mobi: return "mobi";
        case BookFormat::Azw: return "azw";
        case BookFormat::Azw3: return "azw3";
        case BookFormat::Pdf: return "pdf";
        case BookFormat::Cbz: return "cbz";
        case BookFormat::PlainText: return "plain-text";
        case BookFormat::Unknown: return "unknown";
    }
    return "unknown";
}

ResourceType resource_type_from_media_type(std::string_view media_type) {
    if (media_type == "text/css") return ResourceType::StyleSheet;
    if (media_type.starts_with("text/") ||
        media_type == "application/xhtml+xml" ||
        media_type == "application/xml") {
        return ResourceType::Text;
    }
    if (media_type.starts_with("image/")) return ResourceType::Image;
    if (media_type.starts_with("font/") ||
        media_type.find("font") != std::string_view::npos ||
        media_type == "application/vnd.ms-opentype") {
        return ResourceType::Font;
    }
    if (media_type.starts_with("audio/")) return ResourceType::Audio;
    if (media_type.starts_with("video/")) return ResourceType::Video;
    if (media_type == "application/pdf" ||
        media_type == "application/epub+zip") {
        return ResourceType::Document;
    }
    return ResourceType::Unknown;
}

}  // namespace bookcore
