#pragma once
#include "book/core/html_document.h"
#include "book/core/html_interaction.h"
#include <cstddef>
#include <cstdint>
#include <optional>
#include <unordered_map>
namespace bookcore::plaintext {
struct AlignedTextAnchor { size_t chapter = 0; bookcore::html::TextAnchor anchor; };
struct AlignedTextRange { size_t chapter = 0; bookcore::html::TextRange range; };
std::vector<bookcore::html::TextNode> body_nodes(
    const bookcore::html::Scene& scene,const std::string& html,bool generated);
// Callers supply body source nodes, in DOM order, excluding generated preface
// headings. Verification compares the whole source sequence, never a quote match.
// Node vectors are borrowed and must remain immutable/alive for this object's lifetime.
class PlainTextAlignment {
 public:
  PlainTextAlignment(const std::vector<bookcore::html::TextNode>& original,
                     const std::vector<std::vector<bookcore::html::TextNode>>& chapters);
  std::optional<AlignedTextAnchor> point(bookcore::html::TextAnchor anchor,
                                       bool trailing = false) const;
  std::vector<AlignedTextRange> range(bookcore::html::TextRange range) const;
  size_t characters() const { return total_; }
 private:
  struct Checkpoint { size_t byte, rank; };
  struct Span { const bookcore::html::TextNode* node; size_t chapter, begin, count;std::vector<Checkpoint> checkpoints; };
  std::vector<Span> old_, next_;
  std::vector<std::pair<size_t,size_t>> chapter_limits_;
  std::unordered_map<uint32_t,size_t> old_ids_;
  size_t total_ = 0;
  static Span span(const bookcore::html::TextNode& node,size_t chapter,size_t begin);
  std::optional<size_t> rank(bookcore::html::TextAnchor anchor) const;
  std::optional<AlignedTextAnchor> at(size_t rank, bool trailing) const;
};
}
