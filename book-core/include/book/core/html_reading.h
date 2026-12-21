#pragma once
#include <unordered_set>

#include "book/core/html_interaction.h"

namespace bookcore::html {

inline constexpr std::size_t max_reading_nodes = 500000;
inline constexpr std::size_t max_reading_bytes = 16 * 1024 * 1024;
inline constexpr std::size_t max_reading_field = 65536;
inline constexpr std::size_t max_reading_language = 128;

enum class ReadingRole : std::uint8_t {
    Document, Section, Heading, Paragraph, Quote, List, ListItem, Table, Row,
    ColumnHeader, RowHeader, Cell, Figure, Caption, Image, Link, NoteReference,
    Note, Backlink, PageBreak, Ruby, RubyText, Math, Audio, Video, Break, Group, Text
};

[[nodiscard]] std::string_view reading_role_name(ReadingRole role);

// Preorder with one-based node numbers. Zero denotes the document's parent.
// Only Text leaves have a source. Offsets address original decoded UTF-8.
struct ReadingNode {
    ReadingRole role = ReadingRole::Document;
    std::uint32_t parent = 0, level = 0;
    std::string id, language, label, href;
    TextRange source{};
    // CSS blocks also delimit speech for otherwise anonymous groups.
    // Preserve whitespace-only runs from the accessible traversal.
    bool block = false, space_before = false;
    friend bool operator==(const ReadingNode&, const ReadingNode&) = default;
};

struct ReadingOrder {
    std::vector<ReadingNode> nodes;
    friend bool operator==(const ReadingOrder&, const ReadingOrder&) = default;
};

void validate_reading_order(const ReadingOrder& order, const Scene& scene);

struct ReadingOptions {
    bool include_notes = false;
    bool include_ruby = false;
};

enum class SpeechUnit { Utf8Bytes, Utf16Units };

struct ReadingStep {
    std::uint32_t node = 0;
    std::string text;
    // Prepend when assembling utterances. An empty separator keeps a
    // word split by inline markup intact. A newline marks a new block.
    std::string_view separator;
    friend bool operator==(const ReadingStep&, const ReadingStep&) = default;
};

// Keep the immutable scene alive for the lifetime of the index. Positions
// belong to the current chapter. Resolve stored source anchors again on reflow.
class ReadingIndex {
public:
    explicit ReadingIndex(const Scene& scene);
    ~ReadingIndex();
    [[nodiscard]] const ReadingNode& node(std::uint32_t number) const;
    [[nodiscard]] std::optional<std::uint32_t> find_id(std::string_view id) const;
    [[nodiscard]] std::optional<std::uint32_t> at(TextAnchor position) const;
    [[nodiscard]] std::vector<ReadingStep> sequence(ReadingOptions options = {}) const;
    // Map a half-open range in a Text step back to its original bytes.
    // Rejects empty ranges, split Unicode scalars and synthetic labels.
    [[nodiscard]] std::optional<TextRange> speech_range(
        std::uint32_t number, std::uint32_t first, std::uint32_t last,
        SpeechUnit units = SpeechUnit::Utf8Bytes) const;
    [[nodiscard]] std::vector<TextRange> ranges(std::uint32_t number) const;
    [[nodiscard]] std::vector<TextGeometry> highlights(std::uint32_t number) const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// DOM IDs that start a new spoken block. A paint window may omit reading data.
inline std::unordered_set<std::uint32_t> speech_paragraphs(const Scene& scene) {
    std::unordered_set<std::uint32_t> result;
    if (!scene.reading_order) return result;
    ReadingIndex index(scene);
    for (const auto& step : index.sequence())
        if (step.separator == "\n") result.insert(index.node(step.node).source.start.node);
    return result;
}
} // namespace bookcore::html
