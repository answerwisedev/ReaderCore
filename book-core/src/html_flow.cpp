#include "book/core/html_flow.h"
#include "book/core/bounded_lru.h"
#include "html_flow_bidi.h"
#include "html_flow_checkpoint.h"
#include "html_flow_columns.h"
#include "html_flow_deferred.h"
#include "html_flow_float_box.h"
#include "html_flow_keep.h"
#include "html_flow_list.h"
#include "html_flow_math.h"
#include "html_flow_model.h"
#include "html_flow_notes.h"
#include "html_flow_orthogonal.h"
#include "html_flow_table.h"
#include "html_flow_typography.h"
#include "html_flow_vertical.h"
#include "html_scene_limits.h"
#include "html_flow_input.h"
#include "html_reading_input.h"
#include "html_checkpoint.h"
#include "book/core/html_scene_cache.h"
#include "html_text.h"
#include "html_paragraph.h"
#include "hyphenation.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <limits>
#include <map>
#include <numeric>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace bookcore::html {
namespace {

using detail::FloatSide;
using detail::FloatBands;
using detail::FloatLine;
using flow::Alignment;
using flow::Axes;
using flow::Block;
using flow::DeferredFloats;
using flow::Hyphens;
using flow::Span;
using flow::whitespace;

using flow::Orientation;
using flow::orientation;

struct LineMetrics {
    std::size_t begin, end;
    float base, over, extent;
    float under = 0;
    float thickness() const { return base + over + under; }
    float baseline = 0, above = 0, below = 0;
    bool has_image = false;
    bool has_math = false;
    bool has_shift = false;
};

struct Cell {
    Command command{};
    const detail::FlowImage* image = nullptr;
    float advance = 0, size = 0, leading = 0, ascent = 0;
    float baseline_shift = 0;
    bool hidden = false;
    std::uint32_t background = 0;
    std::uint8_t decoration = 0;
    std::uint32_t decoration_color = 0;
    std::shared_ptr<const flow::MathLayout> math;
};
constexpr std::uint32_t vhal = 0x7668616c;
constexpr std::uint32_t halt = 0x68616c74;
struct MarkAdjustment {
    std::size_t boundary, index;
    Cell alternate;
};
struct Row {
    std::vector<Cell> cells;
    float advance = 0, size = 0, leading = 0;
    void add(Cell cell) {
        advance += cell.advance;
        size = std::max(size, cell.size);
        leading = std::max(leading, cell.leading);
        cells.push_back(std::move(cell));
    }
};
struct Atom {
    Row base, annotation;
    std::size_t end = 0;
    bool legal = false, newline = false, space = false, line_end = false;
    const Span* span = nullptr;
    const flow::Source* ruby = nullptr;
    std::uint32_t offset = 0;
    Orientation orientation = Orientation::R;
    bool rtl = false;
    float advance() const { return std::max(base.advance, annotation.advance); }
};

// Only while a float can change the next sheet's measure, retain the
// unbroken paragraph before justification, image fitting and discretionary
// cuts. Glyph data is shared. The selected boxes are independent copies.
struct ReflowInput {
    static constexpr std::size_t limit = 4096;
    const Block* source;
    std::size_t cost;
    bool capped;
    std::vector<Atom> original;
    std::vector<detail::ParagraphItem> items;
};

using CaptionPart = flow::FloatPart;

// A citation can require another paragraph while its own line is still
// being fitted. Swap only the paragraph workspace, never the document,
// font handles, confirmed commands or the source continuation.
struct ParagraphBuffer {
    std::vector<CaptionPart> caption_parts;
    std::vector<flow::MeasuredFloatBox> float_parts;
    float measure = 0;
    std::vector<float> measures;
    std::unique_ptr<ReflowInput> reflow;
    DeferredFloats::Ends chosen;
    DeferredFloats::Frozen frozen;
    std::vector<Atom> atoms;
    std::vector<LineMetrics> lines;
    std::optional<detail::FlowBidi> bidi;
    std::optional<Cell> outside_marker;
    std::size_t reserved_cuts = 0, first = 0;
    std::size_t shaped = 0, paragraph_start = 0;
};

// A change to column height leaves a full-width paragraph's line plan
// intact. Cache only during retries of this page. Keep an unpainted copy
// since final justification adjusts spaces and painting moves commands.
// Glyph buffers remain shared and source spans belong to the fixed model.
struct ColumnParagraphs {
    struct Plan {
        std::size_t cost;
        std::vector<Atom> atoms;
        std::vector<LineMetrics> lines;
        DeferredFloats::Ends chosen;
        std::optional<Cell> outside_marker;
    };
    std::unordered_map<const Block*, Plan> plans;
    std::size_t remaining = ReflowInput::limit;

    bool recall(const Block& b, float width, ParagraphBuffer& p) const {
        const auto it = plans.find(&b);
        if (it == plans.end()) return false;
        const auto& plan = it->second;
        p.measure = width;
        p.paragraph_start = p.shaped;
        p.shaped += plan.cost;
        if (p.shaped > 500000) throw std::length_error("Flow shaping limit reached");
        p.bidi.reset();
        p.reflow.reset();
        p.reserved_cuts = 0;
        p.atoms = plan.atoms;
        p.lines = plan.lines;
        p.chosen = plan.chosen;
        p.outside_marker = plan.outside_marker;
        return true;
    }

    void remember(const Block& b, const ParagraphBuffer& p) {
        if (p.bidi || p.atoms.empty() || p.atoms.size() > remaining) return;
        auto units = p.atoms.size();
        for (const auto& a : p.atoms) {
            units += a.base.cells.size() + a.annotation.cells.size();
            if (units > remaining) return;
        }
        plans.emplace(&b, Plan{p.shaped - p.paragraph_start, p.atoms, p.lines, p.chosen, p.outside_marker});
        remaining -= units;
    }
};

// Notes and delayed captions may be laid out while a body paragraph
// is interrupted. Their preparation must not overwrite its breakpoints.
struct ParagraphScope {
    ParagraphBuffer& body;
    ParagraphBuffer saved;
    explicit ParagraphScope(ParagraphBuffer& state) : body(state), saved(std::move(state)) {
        body = {};
    }
    ~ParagraphScope() { body = std::move(saved); }
};

} // namespace

struct FlowCursor::Impl : ParagraphBuffer {
    Axes axes;
    Platform& platform;
    FlowFontResolver resolve;
    FlowOptions options;
    Scene scene;
    std::string language, body_id;
    std::uint32_t background = 0;
    std::unordered_set<std::string> image_sources;
    std::unordered_map<std::uint32_t, const TextNode*> nodes;
    std::unordered_set<std::uint32_t> hidden_nodes;
    std::unordered_map<std::uint32_t, const FontDefinition*> definitions;
    std::unordered_map<std::uint32_t, FlowFonts> fonts;
    std::unordered_set<std::string> anchors;
    std::vector<Block> blocks;
    std::unique_ptr<flow::TablePager> table;
    flow::TablePosition table_position;
    std::size_t table_work = 0;
    // Widths only. Keys reference stable DOM text and style storage in the
    // current model. Never reuse a shaped command with another cell's node.
    using WidthKey = std::tuple<std::uint32_t, float, std::string_view, std::string_view,
                                std::string_view, bool, int, std::string_view>;
    std::map<WidthKey, float> grapheme_widths;
    static constexpr std::size_t width_cache_limit = 4096;
    std::unordered_set<std::uint32_t> header_nodes;
    std::unordered_set<std::string_view> marker_texts;
    static constexpr std::size_t cut_limit = 2048;
    std::size_t block = 0, pages = 0;
    bool streaming = false;
    std::size_t retired_commands = 0, retired_links = 0;
    std::size_t slot_index() const { return streaming ? 0 : pages; }
    bool ended = false;
    std::optional<ColumnParagraphs> column_paragraphs;
    float column_limit = 0;
    bool shortened() const { return column_limit < axes.block_size(); }
    flow::NotePager notes;
    flow::KeepEdges keep_edges;
    DeferredFloats deferred;
    bool has_floats = false;
    std::unordered_map<std::uint32_t, flow::LinkInfo> links;
    detail::PrintPageMarkers<std::string> page_markers;
    static constexpr std::size_t max_link_bytes = 8 * 1024 * 1024;
    std::size_t link_bytes = 0;
    detail::Fingerprint input;
    static constexpr std::uint32_t magic = 0x06464c42; // BLF version 6
    // Page choices also depend on UA defaults and fragmentation policy.
    // Invalidate older choices without changing the binary field layout.
    static constexpr std::uint32_t layout_revision = 20;

    std::uint64_t identity(std::string_view revision) const {
        if (revision.empty()) throw std::invalid_argument("Flow needs an external resource revision");
        auto hash = input;
        hash.integer(layout_revision);
        if (!page_markers.runs.empty()) hash.text("print-page-anchors-v1");
        if (!hidden_nodes.empty()) hash.text("visibility-hidden-v1");
        hash.number(axes.width);
        hash.number(axes.height);
        hash.integer(axes.columns);
        hash.number(axes.column_gap);
        hash.integer(axes.reverse_columns);
        hash.integer(static_cast<std::uint64_t>(axes.column_fill));
        hash.number(axes.column_rule.size);
        hash.integer(axes.column_rule.color);
        hash.integer(static_cast<std::uint64_t>(axes.mode));
        hash.integer(static_cast<std::uint64_t>(options.paragraph));
        hash.text(language);
        hash.text(revision);
        return hash.value;
    }

    Impl(float w, float h, Platform& host, FlowFontResolver fn, FlowOptions opts)
        : axes{w, h}, platform(host), resolve(std::move(fn)), options(opts) {}

    std::string_view content(const Span& s) const {
        const auto& text = nodes.at(s.node)->text;
        if (s.begin > s.end || s.end > text.size()) throw std::runtime_error("Invalid flow range");
        return std::string_view(text).substr(s.begin, s.end - s.begin);
    }

    void initialize(flow::Model&& model, Scene&& input, const std::string& lang) {
        scene = std::move(input);
        language = lang;
        scene.width = axes.width;
        for (const auto& n : scene.text_nodes) nodes.emplace(n.id, &n);
        for (const auto& f : scene.fonts) definitions.emplace(f.id, &f);
        axes = model.axes;
        body_id = std::move(model.body_id);
        background = model.background;
        blocks = std::move(model.blocks);
        keep_edges.resolve(blocks, options.continuous);
        links = std::move(model.links);
        page_markers = std::move(model.page_markers);
        hidden_nodes = std::move(model.hidden_nodes);
        notes.initialize(axes.block_size(), std::move(model.notes), links, [this](const Block& note) {
            ParagraphScope scratch(*this);
            const auto width = note.content.width(axes.inline_size());
            prepare(note, width);
            return local_lines(note, width);
        }, [this] { platform.check_cancelled(); });
        scene.footnotes_in_flow = !notes.empty();
        for (auto& b : blocks) {
            if (b.marker && !b.marker->text.empty())
                flow::register_list_marker_fallbacks(b.marker->text, marker_texts);
            for (const auto& child : b.child_blocks)
                if (child.marker && !child.marker->text.empty())
                    flow::register_list_marker_fallbacks(child.marker->text, marker_texts);
            if (b.figure && b.figure->side != FloatSide::None) has_floats = true;
            if (b.table) {
                for (std::size_t i = 0; i < b.table->rows.size(); ++i) {
                    for (auto& c : b.table->rows[i].cells) {
                        if (i >= b.table->headers) continue;
                        for (const auto& piece : c.content.pieces) {
                            for (const auto& span : piece.base) header_nodes.insert(span.node);
                            for (const auto& span : piece.annotation) header_nodes.insert(span.node);
                        }
                    }
                }
                continue;
            }
            if (b.figure && !b.figure->text_only)
                for (const auto& img : b.figure->images) image_sources.insert(img.path);
            for (const auto& child : b.child_blocks) {
                if (child.figure && !child.figure->text_only)
                    for (const auto& img : child.figure->images) image_sources.insert(img.path);
                for (const auto& piece : child.pieces)
                    if (piece.image) image_sources.insert(piece.image->path);
            }
            for (const auto& piece : b.pieces)
                if (piece.image) image_sources.insert(piece.image->path);
        }
    }

    const FlowFonts& cascade_for(const flow::Style& style) {
        if (!fonts.contains(style.font)) {
            auto resolved = resolve(style.font);
            if (resolved.faces.empty() || resolved.faces.size() != resolved.descriptors.size())
                throw std::invalid_argument("Missing flow font cascade");
            fonts.emplace(style.font, std::move(resolved));
        }
        return fonts.at(style.font);
    }

    struct Token {
        std::shared_ptr<const ShapedText> text;
        std::uint32_t origin = 0;
        bool upright = false;

        std::shared_ptr<const ShapedText> at(std::uint32_t start) const {
            if (start == origin) return text;
            auto copy = std::make_shared<ShapedText>(*text);
            const auto shift = [&](auto& range) {
                range.source_begin = range.source_begin - origin + start;
                range.source_end = range.source_end - origin + start;
            };
            for (auto& run : copy->runs) {
                shift(run);
                for (auto& g : run.glyphs) shift(g);
            }
            return copy;
        }

        std::size_t cost() const {
            auto bytes = sizeof(Token) + sizeof(ShapedText) + text->runs.capacity() * sizeof(PositionedGlyphRun);
            for (const auto& run : text->runs)
                bytes += run.font.source.capacity() + run.font.axes.capacity() * sizeof(GlyphAxis)
                         + run.glyphs.capacity() * sizeof(PositionedGlyph);
            return bytes;
        }
    };
    BoundedLru<Token> tokens{options.shape_cache_bytes, 4096};

    Token shape_token(const flow::Style& style, std::string_view utf8, std::uint32_t start,
                      Orientation vo, bool rtl, std::uint32_t script, std::string_view context,
                      std::uint32_t context_begin, std::uint32_t width_feature) {
        // The cursor fixes writing mode, features and font cascades. Shaping
        // with paragraph context (e.g. Arabic joining) bypasses reuse.
        std::string key;
        if (options.shape_cache_bytes && context.empty() && !context_begin &&
            utf8.size() <= 128 && style.language.size() <= 128) {
            const auto append = [&](auto value) {
                key.append(reinterpret_cast<const char*>(&value), sizeof(value));
            };
            append(style.font);
            append(style.size);
            append(script);
            append(static_cast<unsigned char>(vo));
            append(static_cast<unsigned char>(rtl));
            append(width_feature);
            append(static_cast<unsigned char>(axes.vertical()));
            append(static_cast<unsigned char>(style.language.size()));
            key += style.language;
            key += utf8;
            if (auto hit = tokens.find(key); hit.text) return hit;
        }
        const auto& cascade = cascade_for(style);
        const auto& definition = *definitions.at(style.font);
        bool upright = axes.vertical() && !rtl && vo != Orientation::R;
        text::ShapeRequest request;
        // Shape one ordinary space, preserving the original decoded range
        // for copy, selection and portable quotes. Tabs expand to four spaces.
        const bool tab = utf8 == "\t";
        const bool collapsed = whitespace(utf8);
        request.utf8 = collapsed ? std::string_view(" ") : utf8;
        request.context_utf8 = context;
        request.context_begin = context_begin;
        request.font_size = style.size;
        request.language = style.language;
        request.script_tag = script;
        request.direction = upright ? text::Direction::TopToBottom :
                            rtl ? text::Direction::RightToLeft : text::Direction::LeftToRight;
        for (const auto& f : definition.features) request.features.push_back({f.tag, f.value});
        if (width_feature) request.features.push_back({width_feature, 1});
        auto glyphs = text::shape_with_fallback(cascade.faces, request);
        if (upright && vo == Orientation::Tr) {
            // A transformed-rotated character needs a real vertical alternate.
            // In its absence rotate the horizontal glyph and its advances.
            request.direction = text::Direction::LeftToRight;
            auto horizontal = text::shape_with_fallback(cascade.faces, request);
            if (std::ranges::equal(glyphs.runs, horizontal.runs, [](const auto& a, const auto& b) {
                return a.font_index == b.font_index &&
                    std::ranges::equal(a.glyphs.glyphs, b.glyphs.glyphs, {},
                                       &text::Glyph::id, &text::Glyph::id);
            })) {
                upright = false;
                glyphs = std::move(horizontal);
            }
        }
        if (rtl) std::reverse(glyphs.runs.begin(), glyphs.runs.end());
        auto result = std::make_shared<ShapedText>();
        result->font_size = style.size;
        for (const auto& item : glyphs.runs) {
            auto& run = result->runs.emplace_back();
            run.font = cascade.descriptors.at(item.font_index);
            run.right_to_left = rtl;
            run.script_tag = script;
            run.source_begin = start + item.source_begin;
            run.source_end = start + (collapsed ? static_cast<std::uint32_t>(utf8.size()) :
                                                  item.source_end);
            const auto metrics = cascade.faces.at(item.font_index).metrics(style.size);
            result->em_ascent = std::max(result->em_ascent, metrics.em_ascent);
            run.glyphs.reserve(item.glyphs.glyphs.size());
            for (const auto& g : item.glyphs.glyphs) {
                const float dx = tab ? g.x_advance * 4.f : g.x_advance;
                const float dy = tab ? g.y_advance * 4.f : g.y_advance;
                run.glyphs.push_back({g.id, run.source_begin + g.source_begin,
                    collapsed ? run.source_end : run.source_begin + g.source_end,
                    result->x_advance + g.x_offset, result->y_advance + g.y_offset, dx, dy});
                result->x_advance += dx;
                result->y_advance += dy;
            }
        }
        Token token{std::move(result), start, upright};
        if (!key.empty()) {
            const auto cost = token.cost() + 2 * key.capacity();
            tokens.insert(std::move(key), token, cost);
        }
        return token;
    }

    Cell shape(const Span& span, std::string_view utf8, std::uint32_t offset, Orientation vo,
               bool rtl = false, std::uint32_t script = 0,
               std::string_view context = {}, std::uint32_t context_begin = 0,
               std::uint32_t width_feature = 0) {
        if ((shaped++ % 128) == 0) platform.check_cancelled();
        if (shaped > 500000) throw std::length_error("Flow shaping limit reached");
        const auto& style = span.style;
        const auto& definition = *definitions.at(style.font);
        const auto start = span.begin + offset;
        auto token = shape_token(style, utf8, start, vo, rtl, script, context, context_begin, width_feature);
        const bool upright = token.upright;
        auto result = token.at(start);
        Cell cell;
        cell.size = style.size;
        cell.hidden = style.hidden;
        cell.background = style.background;
        cell.decoration = style.decoration;
        cell.decoration_color = style.decoration_color;
        cell.ascent = result->em_ascent;
        cell.baseline_shift = style.baseline_shift;
        cell.leading = style.leading;
        cell.advance = std::max(0.f, (upright ? result->y_advance : result->x_advance) +
                                     definition.letter_spacing);
        auto& c = cell.command;
        c.kind = CommandKind::Text;
        c.text = utf8;
        c.font = style.font;
        c.color = style.color;
        c.text_node = span.node;
        c.source_begin = start;
        c.source_end = start + static_cast<std::uint32_t>(utf8.size());
        c.text_axis = !axes.vertical() ? TextAxis::Horizontal :
                        upright ? TextAxis::VerticalUpright : TextAxis::VerticalSideways;
        c.shaped_text = std::move(result);
        return cell;
    }

    // Resolve levels in the complete paragraph. The physical order is queried
    // again for the actual line once its two boundaries have been chosen.
    void prepare_bidi(const Block& b, const std::string& plain,
                      const std::vector<detail::FlowBidi::Control>& controls) {
        bidi.reset();
        if (plain.empty()) return;
        detail::FlowBidi analysis(plain, controls, b.rtl);
        const auto levels = analysis.logical_runs();
        const bool mixed = b.rtl || std::ranges::any_of(levels, &text::BidiRun::right_to_left);
        if (!mixed && controls.empty()) return;
        std::vector<Atom> resolved;
        resolved.reserve(atoms.size());
        std::size_t start = 0, run = 0, script = 0;
        const auto& scripts = analysis.scripts();
        for (auto& atom : atoms) {
            const auto end = atom.end;
            // Combined cells already resolved their own direction. The
            // paragraph contains placeholders, never shaping context for
            // the original digits (even inside a surrounding isolate).
            if (atom.newline || !atom.span || atom.space || atom.span->combine) {
                if (atom.space) {
                    while (run < levels.size() && levels[run].source_end <= start) ++run;
                    if (run < levels.size() && levels[run].right_to_left()) {
                        const auto& old = atom.base.cells.front();
                        auto space = shape(*atom.span, old.command.text, atom.offset, atom.orientation, true);
                        atom.base = {};
                        atom.base.add(std::move(space));
                    }
                }
                resolved.push_back(std::move(atom));
            } else {
                const auto token = content(*atom.span).substr(atom.offset, end - start);
                for (auto at = start; at < end;) {
                    while (run < levels.size() && levels[run].source_end <= at) ++run;
                    while (script < scripts.size() && scripts[script].source_end <= at) ++script;
                    if (run == levels.size() || levels[run].source_begin > at)
                        throw std::invalid_argument("Missing directional run");
                    auto next = std::min<std::size_t>(end, levels[run].source_end);
                    const auto tag = script < scripts.size() ? scripts[script].script_tag : 0;
                    if (script < scripts.size()) next = std::min<std::size_t>(next, scripts[script].source_end);
                    auto& segment = resolved.emplace_back();
                    segment.span = atom.span;
                    segment.offset = atom.offset + (at - start);
                    segment.end = next;
                    segment.orientation = atom.orientation;
                    segment.rtl = levels[run].right_to_left();
                    // CSS Writing Modes 3 §5.1: RTL scripts in vertical lines shape
                    // horizontally with contextual joining and rotate sideways +90°.
                    segment.orientation = (axes.vertical() && segment.rtl) ? Orientation::R : atom.orientation;
                    segment.base.add(shape(*atom.span, token.substr(at - start, next - at),
                        segment.offset, segment.orientation, segment.rtl, tag,
                        plain, static_cast<std::uint32_t>(at)));
                    at = next;
                }
            }
            start = end;
        }
        atoms = std::move(resolved);
        bidi = std::move(analysis);
    }

    Cell mark(const Span& span) {
        const auto id = span.style.font;
        const auto& faces = fonts.at(id).faces;
        const bool has_hyphen = std::ranges::any_of(faces, [](const auto& f) {
            return f.has_glyph(0x2010);
        });
        auto cell = shape({0, 0, 0, span.style}, has_hyphen ? "‐" : "-", 0, Orientation::R);
        cell.command.source_end = 0;
        return cell;
    }

    static std::vector<std::uint32_t> breaks(const Span& span, const std::string& word) {
        std::vector<std::uint32_t> positions;
        if (span.style.hyphens == Hyphens::None) return positions;
        const auto soft = word.find("\xc2\xad");
        if (soft != std::string::npos) {
            for (auto i = soft; i != std::string::npos; i = word.find("\xc2\xad", i + 2))
                if (i && i + 2 < word.size()) positions.push_back(i + 2);
        } else if (span.style.hyphens == Hyphens::Auto) {
            const auto hyphens = automatic_hyphen_breaks(word, span.style.language);
            for (std::size_t i = 0; i + 1 < hyphens.size(); ++i)
                if (hyphens[i]) positions.push_back(i + 1);
        }
        return positions;
    }

    // Only fall back to emergency grapheme wrapping if there is no path
    // through the language's legal breakpoints. Reserve the work up front
    // so later words cannot consume the budget needed to fit this word.
    bool fits_in_parts(const Cell& cell, const Span& span, std::uint32_t offset, Orientation vo) {
        if (vo != Orientation::R) return false;
        const auto& word = cell.command.text;
        const auto positions = breaks(span, word);
        if (positions.empty() || positions.size() > 32) return false;
        const auto cost = positions.size() * (positions.size() + 1) / 2;
        if (reserved_cuts + cost > cut_limit) return false;
        const auto mark_width = mark(span).advance;
        const auto source = std::string_view(word);
        std::size_t start = 0;
        for (auto pos : positions) {
            if (shape(span, source.substr(start, pos - start), offset + start, vo).advance +
                    mark_width > measure) return false;
            start = pos;
        }
        if (shape(span, source.substr(start), offset + start, vo).advance > measure) return false;
        reserved_cuts += cost;
        return true;
    }

    static float image_ascent(const Block& b, const detail::FlowImage& image, float size) {
        if (image.vertical) {
            switch (image.align) {
            case detail::ImageAlign::Baseline:
            case detail::ImageAlign::Middle: return size / 2;
            case detail::ImageAlign::TextTop:
            case detail::ImageAlign::Top: return (b.ascent + b.descent) / 2;
            case detail::ImageAlign::TextBottom:
            case detail::ImageAlign::Bottom: return size - (b.ascent + b.descent) / 2;
            case detail::ImageAlign::Super: return size / 2 + b.ascent * 0.25f;
            case detail::ImageAlign::Sub: return std::max(0.f, size / 2 - b.ascent * 0.25f);
            default: throw FlowUnsupported("Unsupported Flow image vertical alignment", false);
            }
        }
        switch (image.align) {
        case detail::ImageAlign::Middle: return (size + b.x_height) / 2 + image.baseline_shift;
        case detail::ImageAlign::TextBottom:
        case detail::ImageAlign::Bottom: return size - b.descent + image.baseline_shift;
        case detail::ImageAlign::TextTop:
        case detail::ImageAlign::Top: return b.ascent + image.baseline_shift;
        case detail::ImageAlign::Super: return size + b.ascent * 0.35f + image.baseline_shift;
        case detail::ImageAlign::Sub: return std::max(0.f, size - b.descent * 0.5f) + image.baseline_shift;
        case detail::ImageAlign::Baseline: return size + image.baseline_shift;
        default: throw FlowUnsupported("Unsupported Flow image vertical alignment", true);
        }
    }

    // A baseline-aligned image needs room below it for the text descent.
    // A middle-aligned image may instead be limited by a taller neighbor
    // above the baseline. Fit all image ascents and descents together,
    // keeping typographic measures and margins fixed.
    void fit_inline_images(const Block& b, LineMetrics& line) {
        const auto half = (b.leading - b.ascent - b.descent) / 2;
        const auto above = std::max(line.above, axes.vertical() ? b.leading / 2 : b.ascent + half);
        const auto below = std::max(line.below, axes.vertical() ? b.leading / 2 : b.descent + half);
        const auto extent = [&](float scale) {
            float up = above, down = below;
            for (auto n = line.begin; n < line.end; ++n) {
                const auto& cells = atoms[n].base.cells;
                if (cells.empty() || !cells.front().image) continue;
                const auto& cell = cells.front();
                const auto height = cell.command.box.height * scale + cell.image->margin.vertical();
                const auto ascent = image_ascent(b, *cell.image, height);
                up = std::max(up, ascent);
                down = std::max(down, height - ascent);
            }
            line.baseline = up;
            line.base = up + down;
            return line.thickness();
        };
        if (extent(1) <= page_limit()) return;
        float lo = 0, hi = 1;
        while (true) {
            const auto mid = std::midpoint(lo, hi);
            if (mid == lo || mid == hi) break;
            if (extent(mid) <= page_limit()) lo = mid;
            else hi = mid;
        }
        if (lo == 0) throw std::length_error("Inline image and text exceed page");
        extent(lo);
        for (auto n = line.begin; n < line.end; ++n) {
            auto& row = atoms[n].base;
            if (row.cells.empty() || !row.cells.front().image) continue;
            auto& cell = row.cells.front();
            cell.command.box.width *= lo;
            cell.command.box.height *= lo;
            row.size = cell.size = cell.command.box.height + cell.image->margin.vertical();
            row.advance = cell.advance = cell.command.box.width + cell.image->margin.horizontal();
            cell.ascent = image_ascent(b, *cell.image, cell.size);
        }
    }

    // Offer the font's actual OpenType half-width punctuation metrics (vhal in
    // vertical, halt in horizontal) to both line breakers. Never crop, translate
    // or scale a glyph to imitate a missing feature.
    std::vector<MarkAdjustment> punctuation(std::span<detail::ParagraphItem> items) {
        std::vector<MarkAdjustment> result;
        const bool vert = axes.vertical();
        const auto expected_axis = vert ? TextAxis::VerticalUpright : TextAxis::Horizontal;
        const std::uint32_t feature = vert ? vhal : halt;
        const std::uint32_t prop_feature = vert ? 0x7670616c : 0x70616c74; // vpal / palt
        const auto eligible = [expected_axis](const Atom& a) {
            return a.span && !a.span->style.space_all && !a.space && !a.ruby && !a.rtl &&
                a.base.cells.size() == 1 &&
                a.base.cells.front().command.text_axis == expected_axis;
        };
        for (std::size_t i = 1; i < atoms.size(); ++i) {
            if (!eligible(atoms[i - 1]) || !eligible(atoms[i])) continue;
            const auto& before = atoms[i - 1].base.cells.front().command.text;
            const auto& after = atoms[i].base.cells.front().command.text;
            std::size_t index;
            if (cjk_opening_spacing_boundary(before, after)) index = i;
            else if (cjk_closing_spacing_boundary(before, after, false)) index = i - 1;
            else continue;
            if (!result.empty() && result.back().index == index) continue;
            const auto& a = atoms[index];
            const auto& font = *definitions.at(a.span->style.font);
            if (font.letter_spacing || std::ranges::any_of(font.features, [feature, prop_feature](const auto& f) {
                return f.tag == feature || f.tag == prop_feature;
            })) continue;
            const auto& original = a.base.cells.front().command;
            auto alt = shape(*a.span, original.text, a.offset, a.orientation, false, 0, {}, 0, feature);
            const auto reduction = double(a.advance()) - alt.advance;
            if (!(alt.advance > 0 && reduction > 0 && reduction <= items[i - 1].width &&
                  reduction <= items[i].width) || alt.command.text_axis != original.text_axis ||
                !std::ranges::equal(original.shaped_text->runs, alt.command.shaped_text->runs,
                    [](const auto& x, const auto& y) {
                        return std::ranges::equal(x.glyphs, y.glyphs, {},
                            &PositionedGlyph::id, &PositionedGlyph::id);
                    })) continue;
            items[i].join_before = reduction;
            result.push_back({i, index, std::move(alt)});
        }
        return result;
    }

    void plan(const Block& b, bool retain) {
        std::vector<detail::ParagraphItem> items;
        items.reserve(atoms.size());
        std::size_t cuts = reserved_cuts;
        bool capped = false;
        for (const auto& a : atoms) {
            auto& item = items.emplace_back();
            item.width = a.advance();
            item.break_after = a.legal;
            item.space = a.space;
            item.mandatory = a.newline;
            if (!a.span || a.space || a.rtl || a.orientation != Orientation::R ||
                a.span->style.white_space == flow::WhiteSpace::Nowrap) continue;
            const auto& word = a.base.cells.front().command.text;
            if (word.size() < 3) continue;
            const auto positions = breaks(*a.span, word);
            if (positions.empty()) continue;
            const bool oversized = a.advance() > measure;
            if (!oversized) {
                if (cuts + positions.size() > cut_limit) { capped = true; continue; }
                cuts += positions.size();
            }
            const auto mark_width = mark(*a.span).advance;
            const std::string_view source(word);
            for (const auto pos : positions) {
                const auto left = shape(*a.span, source.substr(0, pos), a.offset, a.orientation);
                const auto right = shape(*a.span, source.substr(pos), a.offset + pos, a.orientation);
                if (!oversized && (left.advance + mark_width > measure ||
                                   right.advance > measure)) continue;
                detail::Discretionary cut{pos, left.advance, right.advance, mark_width, {}};
                if (oversized) {
                    for (const auto& earlier : item.cuts) {
                        const auto part = source.substr(earlier.byte, pos - earlier.byte);
                        cut.internal.push_back(shape(*a.span, part, a.offset + earlier.byte,
                                                     a.orientation).advance + mark_width);
                    }
                }
                item.cuts.push_back(std::move(cut));
            }
        }
        auto adjustments = punctuation(items);
        if (!adjustments.empty() || axes.vertical()) {
            return select_lines(b, items, capped, adjustments);
        }
        if (retain && !items.empty() && items.size() <= ReflowInput::limit) {
            // Count actual cells as a ruby group may own many more than
            // one. Larger inputs simply use the normal preparation path.
            std::size_t cells = 0;
            for (const auto& a : atoms) cells += a.base.cells.size() + a.annotation.cells.size();
            if (cells <= ReflowInput::limit) {
                reflow = std::make_unique<ReflowInput>(ReflowInput{
                    &b, shaped - paragraph_start, capped, atoms, std::move(items)});
                return select_lines(b, reflow->items, capped);
            }
        }
        select_lines(b, items, capped);
    }

    void select_lines(const Block& b, std::span<const detail::ParagraphItem> items, bool capped,
                      std::span<MarkAdjustment> adjustments = {}) {
        auto planned = detail::plan_lines(items,
            {measure, std::clamp(b.indent, 0.f, measure), b.justify,
             capped ? ParagraphStrategy::Greedy : options.paragraph, measures,
             frozen ? std::span<const detail::LineEnd>(*frozen) : std::span<const detail::LineEnd>{}},
            [&] { platform.check_cancelled(); });
        if (capped) planned.stats.fallback = ParagraphFallback::BreakpointLimit;
        auto end = planned.lines.begin();
        for (auto& adjustment : adjustments) {
            while (end != planned.lines.end() && end->next < adjustment.boundary) ++end;
            if (end != planned.lines.end() && end->next == adjustment.boundary && !end->byte) continue;
            auto& row = atoms[adjustment.index].base;
            row.advance = adjustment.alternate.advance;
            row.cells.front() = std::move(adjustment.alternate);
        }
        // Discard all unchosen alternatives. Shape the selected fragments once
        // more with exactly their final boundaries. Unbroken words keep their
        // original full-word kerning and ligatures.
        std::vector<Atom> selected;
        selected.reserve(atoms.size() + planned.stats.hyphens);
        std::size_t previous = 0;
        std::uint32_t consumed = 0;
        for (const auto& line : planned.lines) {
            if (previous < line.next) consumed = 0;
            while (previous < line.next) selected.push_back(std::move(atoms[previous++]));
            if (line.byte) {
                const auto length = line.byte - consumed;
                consumed = line.byte;
                auto& a = atoms.at(line.next);
                const auto token = std::string_view(a.base.cells.front().command.text);
                auto& prefix = selected.emplace_back();
                prefix.span = a.span;
                prefix.offset = a.offset;
                prefix.end = a.end - token.size() + length;
                prefix.base.add(shape(*a.span, token.substr(0, length), a.offset, a.orientation));
                if (line.mark) prefix.base.add(mark(*a.span));
                a.offset += length;
                auto suffix = shape(*a.span, token.substr(length), a.offset, a.orientation);
                a.base = {};
                a.base.add(std::move(suffix));
            }
            selected.back().line_end = true;
        }
        if (previous != atoms.size()) throw std::logic_error("Incomplete paragraph plan");
        atoms = std::move(selected);
        lines.clear();
        lines.reserve(planned.lines.size());
        LineMetrics metrics{0, 0, 0, 0, b.leading};
        for (auto i = std::size_t{0}; i < atoms.size(); ++i) {
            const auto& a = atoms[i];
            metrics.base = std::max(metrics.base, a.base.size);
            auto& side = a.ruby && a.ruby->ruby_under ? metrics.under : metrics.over;
            side = std::max(side, a.annotation.size);
            metrics.extent = std::max(metrics.extent, a.base.leading);
            for (const auto& cell : a.base.cells) {
                if (cell.image) { metrics.has_image = true; continue; }
                if (cell.math) metrics.has_math = true;
                if (cell.baseline_shift != 0.f) metrics.has_shift = true;
                const auto half_leading = std::max(0.f, (cell.leading - cell.size) / 2);
                const auto ascent = axes.vertical() ? cell.size / 2 : cell.ascent;
                const float up = std::max(0.f, cell.baseline_shift);
                const float down = std::max(0.f, -cell.baseline_shift);
                metrics.above = std::max(metrics.above, ascent + up + half_leading);
                metrics.below = std::max(metrics.below, cell.size - ascent + down + half_leading);
            }
            if (a.line_end) {
                metrics.end = i + 1;
                if (metrics.has_image) fit_inline_images(b, metrics);
                else if (metrics.has_math || metrics.has_shift) {
                    if (axes.vertical()) {
                        metrics.baseline = std::max(metrics.above, b.leading / 2);
                        metrics.base = metrics.baseline + std::max(metrics.below, b.leading / 2);
                    } else {
                        // Give inline formulae, superscripts/subscripts and ordinary words
                        // one baseline. Preserve the paragraph strut on every line.
                        const auto half = (b.leading - b.ascent - b.descent) / 2;
                        metrics.baseline = std::max(metrics.above, b.ascent + half);
                        metrics.base = metrics.baseline + std::max(metrics.below, b.descent + half);
                    }
                }
                metrics.extent = std::max(metrics.extent, metrics.thickness());
                lines.push_back(metrics);
                metrics = {i + 1, 0, 0, 0, b.leading};
            }
        }
        if (has_floats) chosen = std::move(planned.lines);
        if (options.paragraph_ready) options.paragraph_ready(b.ordinal, planned.stats);
    }

    std::vector<std::size_t> visual_order(std::size_t begin, std::size_t end) const {
        std::vector<std::size_t> order;
        if (!bidi || begin == end) return order;
        const auto left = begin ? atoms[begin - 1].end : 0;
        const auto right = atoms[end - 1].end;
        const auto at = [&](auto byte) {
            return std::upper_bound(atoms.begin() + begin, atoms.begin() + end, byte,
                [](auto value, const auto& atom) { return value < atom.end; }) - atoms.begin();
        };
        for (const auto& run : bidi->visual_runs(left, right)) {
            const auto a = at(run.source_begin), z = at(run.source_end);
            if (run.right_to_left()) {
                for (auto k = z; k > a;) order.push_back(--k);
            } else {
                for (auto k = a; k < z; ++k) order.push_back(k);
            }
        }
        if (order.size() != end - begin) throw std::logic_error("Incomplete directional line");
        return order;
    }

    static void expand_space(Atom& a, float extra) {
        auto& cell = a.base.cells.front();
        auto shaped = std::make_shared<ShapedText>(*cell.command.shaped_text);
        if (!shaped->runs.empty() && !shaped->runs.front().glyphs.empty()) {
            auto& g = shaped->runs.front().glyphs.front();
            if (cell.command.text_axis == TextAxis::VerticalUpright) {
                g.y_advance += extra;
                shaped->y_advance += extra;
            } else {
                g.x_advance += extra;
                shaped->x_advance += extra;
            }
        }
        cell.command.shaped_text = std::move(shaped);
        cell.advance += extra;
        a.base.advance += extra;
    }

    void put_line(const Block& b, std::size_t end, float indent, float main_v, float base,
                  float slot,
                  float left, float width, float baseline, std::vector<Command>* local) {
        auto stop = end;
        if (stop > first && (atoms[stop - 1].newline || atoms[stop - 1].space)) --stop;
        if (first == stop) return;
        double used = 0, spaces = 0;
        for (auto i = first; i < stop; ++i) {
            used += atoms[i].advance();
            if (atoms[i].space) spaces += atoms[i].advance();
        }
        const bool last = end == atoms.size() || atoms[end - 1].newline;
        const bool adjust = b.justify && !last;
        const auto shrink = adjust && spaces > 0 && options.paragraph == ParagraphStrategy::Optimized ?
                            detail::max_space_shrink * spaces : 0.;
        if (used - shrink > width)
            throw std::length_error("Indivisible flow object exceeds inline extent");
        if (used - shrink + indent > width) indent = 0;
        auto slack = width - used - indent;
        const auto order = visual_order(first, stop);
        const auto visual_index = [&](std::size_t k) {
            return order.empty() ? first + k : order[k];
        };
        std::vector<double> extra_gaps(stop - first, 0.0);
        if (adjust && slack != 0) {
            std::vector<flow::JustifyAtomInfo> info;
            info.reserve(stop - first);
            for (std::size_t k = 0; k < stop - first; ++k) {
                const auto& a = atoms[visual_index(k)];
                const bool has_text = !a.space && !a.newline && !a.base.cells.empty() &&
                                      !a.base.cells.front().image && !a.base.cells.front().math;
                const bool is_cjk = has_text && has_cjk_typographic_context(a.base.cells.front().command.text);
                info.push_back({a.space, is_cjk, has_text, a.advance()});
            }
            const auto deltas = flow::compute_justification_deltas(info, b.text_justify, slack);
            double applied = 0.0;
            for (std::size_t k = 0; k < deltas.size(); ++k) {
                if (deltas[k] == 0.0) continue;
                applied += deltas[k];
                const auto idx = visual_index(k);
                if (atoms[idx].space) expand_space(atoms[idx], deltas[k]);
                else extra_gaps[k] = deltas[k];
            }
            slack -= applied;
        }
        const auto offset = b.align == Alignment::Right ? slack : b.align == Alignment::Center ? slack / 2 : 0;
        double u = left + (b.rtl ? 0 : indent) + offset;
        std::vector<float> starts(stop - first);
        for (std::size_t k = 0; k < starts.size(); ++k) {
            const auto index = visual_index(k);
            starts[index - first] = static_cast<float>(u);
            u += atoms[index].advance() + extra_gaps[k];
        }
        // Retain DOM order in scene storage even for a visually reordered line.
        for (auto i = first; i < stop; ++i) {
            auto& a = atoms[i];
            const auto origin = starts[i - first];
            const auto align = a.ruby ? a.ruby->ruby_align : flow::RubyAlign::Center;
            paint_row(a.base, origin, main_v, base, slot, baseline, local, a.advance(), align);
            if (a.ruby && !a.annotation.cells.empty()) {
                const bool before = (axes.mode != WritingMode::VerticalLr) != a.ruby->ruby_under;
                const auto note_v = before ? main_v - a.annotation.size : main_v + base;
                paint_row(a.annotation, origin, note_v, a.annotation.size, slot, 0, local,
                          a.advance(), a.ruby->annotation_align);
            }
        }
    }

    void prepare(const Block& b, float width, flow::CellWidths* intrinsic = nullptr,
                 bool retain = false) {
        platform.check_cancelled();
        paragraph_start = shaped;
        if (reflow && reflow->source == &b && measure == width && !intrinsic) {
            // Keep the same work budget and checkpoint bytes as cold layout.
            // A caption or note runs in a separate workspace, so the bidi
            // analysis still belongs to this exact unbroken item stream.
            shaped += reflow->cost;
            if (shaped > 500000) throw std::length_error("Flow shaping limit reached");
            atoms = reflow->original;
            return select_lines(b, reflow->items, reflow->capped);
        }
        reflow.reset();
        outside_marker.reset();
        measure = width;
        atoms.clear();
        reserved_cuts = 0;
        std::string plain;
        std::vector<detail::FlowBidi::Control> controls;
        std::vector<std::pair<std::size_t, std::size_t>> isolated;
        std::size_t bytes = 0;
        bool inside_marker = false;
        if (!intrinsic && b.marker && !b.marker->text.empty() && !b.pieces.empty()) {
            const auto& m = *b.marker;
            const auto& faces = cascade_for(m.style).faces;
            const auto label = flow::resolve_list_marker_glyph(m.text, faces);
            const auto vo = m.style.orientation == "upright" ? Orientation::U :
                            m.style.orientation == "sideways" ? Orientation::R : orientation(std::string(label));
            auto cell = shape({0, 0, 0, m.style}, label, 0, vo);
            cell.command.source_end = 0;
            const float gap = std::max(2.f, m.style.size * 0.4f);
            const float gutter = b.rtl ? b.content.end : b.content.start;
            if (m.outside && gutter >= cell.advance + gap) {
                outside_marker = std::move(cell);
            } else {
                plain += "\uFFFC";
                auto& atom = atoms.emplace_back();
                atom.base.add(std::move(cell));
                Cell spacer{};
                spacer.hidden = true;
                spacer.advance = gap;
                spacer.size = m.style.size;
                spacer.leading = m.style.leading;
                atom.base.add(std::move(spacer));
                atom.end = plain.size();
                inside_marker = true;
            }
        }
        const auto consume = [&](const Span& s, Row* row, bool annotation) {
            const auto value = content(s);
            bytes += value.size();
            if (bytes > 256 * 1024) throw std::length_error("Flow paragraph exceeds 256 KiB");
            if (s.combine && axes.vertical()) {
                platform.check_cancelled();
                if (++shaped > 500000) throw std::length_error("Flow shaping limit reached");
                Cell cell;
                cell.command = flow::combine_upright(s, value, cascade_for(s.style), *definitions.at(s.style.font));
                cell.hidden = s.style.hidden;
                cell.size = s.style.size;
                cell.advance = cell.command.text_axis == TextAxis::VerticalCombined ? cell.size : 0;
                cell.ascent = cell.command.shaped_text->em_ascent;
                cell.leading = s.style.leading;
                if (!annotation) {
                    isolated.emplace_back(plain.size(), value.size());
                    plain += value;
                }
                if (row) row->add(std::move(cell));
                else {
                    auto& atom = atoms.emplace_back();
                    atom.span = &s;
                    atom.orientation = Orientation::U;
                    atom.base.add(std::move(cell));
                    atom.end = plain.size();
                }
                return;
            }
            const auto clusters = grapheme_clusters(std::string(value), s.style.language);
            const auto axis = [&](const std::string& cluster) {
                if (s.style.orientation == "upright") return Orientation::U;
                if (s.style.orientation == "sideways") return Orientation::R;
                return orientation(cluster);
            };
            const bool preserve_newlines = s.style.white_space == flow::WhiteSpace::Pre ||
                                           s.style.white_space == flow::WhiteSpace::PreWrap ||
                                           s.style.white_space == flow::WhiteSpace::PreLine;
            const bool preserve_spaces = s.style.white_space == flow::WhiteSpace::Pre ||
                                         s.style.white_space == flow::WhiteSpace::PreWrap;
            const auto is_line_break = [](std::string_view cluster) {
                return cluster == "\n" || cluster == "\r" || cluster == "\r\n";
            };
            std::uint32_t offset = 0;
            for (std::size_t i = 0; i < clusters.size();) {
                if (preserve_newlines && !row && is_line_break(clusters[i])) {
                    const auto len = clusters[i++].size();
                    if (!preserve_spaces && !atoms.empty() && atoms.back().space) {
                        atoms.pop_back();
                        plain.pop_back();
                    }
                    if (!annotation) plain += '\n';
                    auto& br = atoms.emplace_back();
                    br.newline = true;
                    br.end = plain.size();
                    offset += len;
                    continue;
                }
                const auto vo = axis(clusters[i]);
                const bool space = whitespace(clusters[i]);
                const bool collapsible_space = space && !preserve_spaces;
                auto length = clusters[i++].size();
                if (collapsible_space) {
                    while (i < clusters.size() && whitespace(clusters[i]) &&
                           !(preserve_newlines && !row && is_line_break(clusters[i])))
                        length += clusters[i++].size();
                    if (!row && (atoms.empty() || atoms.back().space || atoms.back().newline)) {
                        offset += length;
                        continue;
                    }
                }
                // Keep Latin words together for kerning and ligatures. Bound
                // shaping work for unbroken identifiers, then split at EGCs.
                if (!space && vo == Orientation::R && b.word_break != flow::WordBreak::BreakAll &&
                    !(b.justify && b.text_justify == flow::TextJustify::InterCharacter) &&
                    !definitions.at(s.style.font)->letter_spacing)
                    while (i < clusters.size() && length < 128 && !whitespace(clusters[i]) &&
                           axis(clusters[i]) == Orientation::R)
                        length += clusters[i++].size();
                const auto emit = [&](std::uint32_t start, std::size_t len, Cell cell) {
                    if (!annotation) {
                        if (collapsible_space) plain += ' ';
                        else plain.append(value.substr(start, len));
                    }
                    if (row) row->add(std::move(cell));
                    else {
                        auto& atom = atoms.emplace_back();
                        atom.span = &s;
                        atom.offset = start;
                        atom.orientation = vo;
                        atom.base.add(std::move(cell));
                        atom.end = plain.size();
                        atom.space = collapsible_space;
                    }
                };
                auto cell = shape(s, value.substr(offset, length), offset, vo);
                if (!space && !row && cell.advance > measure && length > 1 &&
                    !fits_in_parts(cell, s, offset, vo)) {
                    auto cursor = offset;
                    for (const auto& part : grapheme_clusters(cell.command.text, s.style.language)) {
                        emit(cursor, part.size(), shape(s, part, cursor, vo));
                        cursor += part.size();
                    }
                } else emit(offset, length, std::move(cell));
                offset += length;
            }
        };
        for (const auto& piece : b.pieces) {
            if (piece.math) {
                piece.math->each_span([&](const Span& s) { bytes += s.end - s.begin; });
                if (bytes > 256 * 1024) throw std::length_error("Flow paragraph exceeds 256 KiB");
                Cell cell;
                const bool vert = axes.vertical();
                const auto half = (b.leading - b.ascent - b.descent) / 2;
                const float phys_w = vert ? page_limit() : measure;
                const float phys_h = vert ? measure : page_limit();
                const float min_above = vert ? 0.f : b.ascent + half;
                const float min_below = vert ? 0.f : b.descent + half;
                cell.math = std::make_shared<flow::MathLayout>(flow::layout_math(*piece.math, {
                    phys_w, phys_h, min_above, min_below,
                    [this](const flow::Style& style) -> const FlowFonts& { return cascade_for(style); },
                    [this](auto id) -> const FontDefinition& { return *definitions.at(id); },
                    [this](const Span& s) { return content(s); },
                    [this] {
                        if ((shaped++ % 128) == 0) platform.check_cancelled();
                        if (shaped > 500000) throw std::length_error("Flow shaping limit reached");
                    }}));
                if (vert) {
                    cell.advance = cell.math->ascent + cell.math->descent;
                    cell.size = cell.math->advance;
                    cell.ascent = cell.size * 0.5f;
                } else {
                    cell.advance = cell.math->advance;
                    cell.ascent = cell.math->ascent;
                    cell.size = cell.ascent + cell.math->descent;
                }
                plain += "\uFFFC";
                auto& atom = atoms.emplace_back();
                atom.base.add(std::move(cell));
                atom.end = plain.size();
            } else if (piece.image) {
                const auto& image = *piece.image;
                const auto box = image.size(platform, measure,
                    options.continuous ? std::numeric_limits<float>::infinity() : axes.block_size());
                Cell cell;
                cell.image = &image;
                cell.command.kind = image.is_svg ? CommandKind::Svg : CommandKind::Image;
                cell.command.text = image.path;
                cell.command.box = box;
                cell.advance = box.width + image.margin.horizontal();
                cell.size = box.height + image.margin.vertical();
                cell.ascent = image_ascent(b, image, cell.size);
                // U+FFFC belongs only to line-break and bidi analysis.
                // The image has its own anchor and no selectable text bytes.
                plain += "\uFFFC";
                auto& atom = atoms.emplace_back();
                atom.base.add(std::move(cell));
                atom.end = plain.size();
            } else if (!piece.control.empty()) {
                controls.push_back({plain.size(), piece.control});
            } else if (piece.newline) {
                if (!atoms.empty() && atoms.back().space) { atoms.pop_back(); plain.pop_back(); }
                plain += '\n';
                auto& br = atoms.emplace_back();
                br.newline = true;
                br.end = plain.size();
            } else if (piece.ruby) {
                Atom ruby;
                ruby.ruby = &piece;
                for (const auto& s : piece.base) consume(s, &ruby.base, false);
                for (const auto& s : piece.annotation) consume(s, &ruby.annotation, true);
                if (ruby.base.cells.empty()) throw std::invalid_argument("Missing ruby base");
                ruby.end = plain.size();
                atoms.push_back(std::move(ruby));
            } else {
                for (const auto& s : piece.base) consume(s, nullptr, false);
            }
        }
        if (!atoms.empty() && atoms.back().space) { atoms.pop_back(); plain.pop_back(); }
        // Actual contents govern break opportunities on either side. The
        // internal direction of a combined run cannot reorder its neighbors.
        const auto opportunities = flow::compute_break_opportunities(plain, b.language, b.line_break, b.word_break);
        for (const auto& [at, length] : isolated) std::fill_n(plain.begin() + at, length, 'A');
        prepare_bidi(b, plain, controls);
        for (auto& atom : atoms)
            atom.legal = atom.newline || atom.space || (atom.end && opportunities.at(atom.end - 1));
        // Do not break between leading indentation spaces of a preformatted line
        // and the first non-space token; emergency wrapping still handles overlong indents.
        bool at_line_start = true;
        for (auto& atom : atoms) {
            if (atom.newline) { at_line_start = true; continue; }
            if (at_line_start && atom.span && !atom.space &&
                (atom.span->style.white_space == flow::WhiteSpace::Pre ||
                 atom.span->style.white_space == flow::WhiteSpace::PreWrap) &&
                !atom.base.cells.empty() && whitespace(atom.base.cells.front().command.text)) {
                atom.legal = false;
            } else {
                at_line_start = false;
            }
        }
        // Suppress break opportunities inside white-space: nowrap runs;
        // emergency wrapping in the paragraph breaker still guarantees progress.
        for (std::size_t i = 0; i < atoms.size(); ++i) {
            if (!atoms[i].span || atoms[i].span->style.white_space != flow::WhiteSpace::Nowrap ||
                atoms[i].newline) continue;
            if (atoms[i].space || (i + 1 < atoms.size() && atoms[i + 1].span &&
                atoms[i + 1].span->style.white_space == flow::WhiteSpace::Nowrap))
                atoms[i].legal = false;
        }
        if (inside_marker && !atoms.empty()) atoms.front().legal = false;
        // Keep the call with its preceding word or CJK character where
        // possible. A forced break still wins, and an overlong pair retains
        // the paragraph breaker's emergency opportunity on a narrow line.
        if (!links.empty()) {
            for (std::size_t i = 1; i < atoms.size(); ++i) {
                const auto& a = atoms[i];
                auto& previous = atoms[i - 1];
                if (!a.span || a.space || previous.newline || !previous.legal ||
                    (previous.span && previous.span->node == a.span->node)) continue;
                auto link = links.find(a.span->node);
                if (link != links.end() && link->second.footnote) previous.legal = false;
            }
        }
        if (intrinsic) {
            // Measure runs between allowed breaks and between explicit line
            // breaks. Intrinsic widths never build the paragraph candidate graph.
            double run = 0, line = 0;
            // Emergency wrapping can break words but cannot split a grapheme
            // or a ruby group. Measure the same isolated graphemes the
            // emergency path will shape, without pair kerning or ligatures.
            for (const auto& a : atoms) {
                if (!a.space && !a.newline && a.advance() > intrinsic->indivisible) {
                    if (!a.span || a.base.cells.size() != 1 || a.rtl || a.span->combine) {
                        intrinsic->indivisible = a.advance();
                    } else {
                        const auto& token = a.base.cells.front().command.text;
                        const auto clusters = grapheme_clusters(token, a.span->style.language);
                        if (clusters.size() == 1) intrinsic->indivisible = a.advance();
                        else {
                            auto offset = a.offset;
                            for (const auto& part : clusters) {
                                const auto& style = a.span->style;
                                const int flags = static_cast<int>(a.orientation);
                                const WidthKey key{style.font, style.size, style.language, style.orientation,
                                                   b.language, b.rtl, flags, content(*a.span).substr(offset, part.size())};
                                auto hit = grapheme_widths.find(key);
                                float advance;
                                if (hit == grapheme_widths.end()) {
                                    advance = shape(*a.span, part, offset, a.orientation).advance;
                                    if (grapheme_widths.size() < width_cache_limit)
                                        grapheme_widths.emplace(key, advance);
                                } else advance = hit->second;
                                intrinsic->indivisible = std::max(intrinsic->indivisible, advance);
                                offset += part.size();
                            }
                        }
                    }
                }
                if (!a.space) run += a.advance();
                line += a.advance();
                intrinsic->minimum = std::max(intrinsic->minimum, static_cast<float>(run));
                intrinsic->preferred = std::max(intrinsic->preferred, static_cast<float>(line));
                if (a.legal) run = 0;
                if (a.newline) line = 0;
            }
            return;
        }
        plan(b, retain);
    }

    void validate_tables(std::size_t next_block, flow::TablePosition at,
                         const std::unordered_map<std::uint32_t, std::uint32_t>& consumed) {
        // A chapter may contain several consecutive tables. Match every
        // table, including an ostensibly unstarted one, against the extent
        // of each cell in the confirmed prefix.
        for (std::size_t n = 0; n < blocks.size(); ++n) {
            const auto& b = blocks[n];
            if (!b.table) continue;
            flow::TableProgress state;
            if (n < next_block) state.completed = b.table->rows.size();
            if (n == next_block && at.started()) state = table_for(b).progress(at);
            for (std::size_t i = 0; i < b.table->rows.size(); ++i) {
                platform.check_cancelled();
                for (const auto& cell : b.table->rows[i].cells) for (const auto& piece : cell.content.pieces) {
                    const auto validate = [&](const Span& span) {
                        if (span.style.hidden) return;
                        const auto last = content(span).find_last_not_of(" \n\r\t\f");
                        if (last == std::string_view::npos) return;
                        const auto expected = i < state.completed ? (piece.ruby ? span.end : span.begin + last + 1)
                            : state.offsets.contains(span.node) ? state.offsets.at(span.node) : 0;
                        const auto actual = consumed.contains(span.node) ? consumed.at(span.node) : 0;
                        if (actual != expected && !(i < state.completed && actual > expected && actual <= span.end))
                            throw std::invalid_argument("Table checkpoint does not match cell content");
                    };
                    for (const auto& span : piece.base) validate(span);
                    for (const auto& span : piece.annotation) validate(span);
                }
            }
        }
    }

    // Confirm that the last painted source range agrees with the next
    // logical position. A valid checksum alone cannot establish continuity.
    bool follows(const Scene& prefix, std::size_t b, std::size_t at) const {
        auto tail = prefix.commands.rbegin();
        const auto media_cmd = [](CommandKind k) { return k == CommandKind::Image || k == CommandKind::Svg; };
        while (tail != prefix.commands.rend() && !media_cmd(tail->kind) &&
               (!tail->text_node || notes.owns(tail->text_node) || whitespace(tail->text)))
            ++tail;
        const auto matches = [&](std::uint32_t node, std::uint32_t end) {
            return tail != prefix.commands.rend() && tail->text_node == node && tail->source_end == end;
        };
        const auto image = [&](const std::string& path) {
            return tail != prefix.commands.rend() && media_cmd(tail->kind) && tail->text == path;
        };
        while (at > 0) {
            const auto& atom = atoms[--at];
            if (atom.newline || atom.space) continue;
            // An invisible suffix, even an entire ruby annotation or
            // paragraph, advances layout without adding to the paint tail.
            for (const auto* row : {&atom.annotation, &atom.base}) {
                for (auto it = row->cells.rbegin(); it != row->cells.rend(); ++it) {
                    if (it->hidden) continue;
                    if (it->math) {
                        const auto& last = it->math->commands.back();
                        return matches(last.text_node, last.source_end);
                    }
                    const auto& last = it->command;
                    if (media_cmd(last.kind)) return image(last.text);
                    if (last.text_node && !whitespace(last.text))
                        return matches(last.text_node, last.source_end);
                }
            }
        }
        while (b > 0) {
            const auto kids = blocks[--b].paragraphs();
            // The separate table check accounts for parallel cells.
            if (blocks[b].table) return true;
            for (auto kid = kids.rbegin(); kid != kids.rend(); ++kid) {
                // Check the actual paint tail. A leading caption is
                // followed by the last picture, not by its own text.
                const auto* figure = kid->figure.get();
                const bool has_picture = figure && !figure->text_only && !figure->images.empty();
                if (has_picture && figure->caption_before)
                    return image(figure->images.back().path);
                const auto& pieces = kid->pieces;
                for (auto it = pieces.rbegin(); it != pieces.rend(); ++it) {
                    if (it->image) return image(it->image->path);
                    if (it->math) {
                        const Span* last = nullptr;
                        it->math->each_span([&](const Span& s) { last = &s; });
                        return last && matches(last->node, last->end);
                    }
                    for (const auto* spans : {&it->annotation, &it->base}) {
                        for (auto span = spans->rbegin(); span != spans->rend(); ++span) {
                            if (span->style.hidden) continue;
                            const auto pos = content(*span).find_last_not_of(" \n\r\t\f");
                            if (pos != std::string_view::npos)
                                return matches(span->node, span->begin + pos + 1);
                        }
                    }
                }
                if (has_picture) return image(figure->images.back().path);
            }
        }
        return tail == prefix.commands.rend();
    }

    void paint_math(const flow::MathLayout& math, const Box& box) {
        if (scene.commands.size() + math.commands.size() > detail::scene_command_limit)
            throw std::length_error("Too many formula commands");
        const auto first = static_cast<std::uint32_t>(scene.commands.size());
        auto& formula = scene.math.emplace_back(math.expression);
        for (auto& node : formula.nodes) {
            node.bounds.x += box.x;
            node.bounds.y += box.y;
            node.baseline += box.y;
            node.command_begin += first;
            node.command_end += first;
            if (!node.id.empty()) anchor(node.id, node.bounds);
        }
        for (const auto& item : math.commands) {
            auto& command = scene.commands.emplace_back(item);
            flow::translate_math_ink(command, box.x, box.y);
        }
    }

    // A rollback always lands between whole inline objects, including
    // the earlier cut chosen by a heading or a page-local note.
    void truncate_commands(std::size_t end) {
        scene.commands.resize(end);
        while (!scene.math.empty() && scene.math.back().nodes.front().command_begin >= end)
            scene.math.pop_back();
    }

    void paint_row(Row& row, float u, float v, float thickness, float slot, float baseline,
                   std::vector<Command>* local, float measure, flow::RubyAlign align) {
        const auto extra = measure - row.advance;
        float gap = 0;
        if (extra > 0 && align != flow::RubyAlign::Start) {
            std::size_t spaces = 0;
            if (align != flow::RubyAlign::Center) {
                for (std::size_t i = 1; i < row.cells.size(); ++i)
                    spaces += flow::ruby_spacing(row.cells[i - 1].command, row.cells[i].command);
            }
            if (!spaces) u += extra / 2;
            else {
                const bool around = align == flow::RubyAlign::SpaceAround;
                gap = extra / (spaces + around);
                if (around) u += gap / 2;
            }
        }
        for (std::size_t i = 0; i < row.cells.size(); ++i) {
            auto& cell = row.cells[i];
            auto& c = cell.command;
            const auto ascent = axes.vertical() && !cell.image ? cell.size / 2 : cell.ascent;
            const float shift = cell.image ? 0.f
                : (axes.mode == WritingMode::VerticalLr ? cell.baseline_shift : -cell.baseline_shift);
            const auto y = v + (baseline ? baseline - ascent : (thickness - cell.size) / 2) + shift;
            if (cell.math) {
                if (local) throw std::logic_error("Nested formula in local flow");
                paint_math(*cell.math, axes.map(u, y, cell.advance, cell.size, slot));
                u += cell.advance;
                continue;
            }
            if (cell.image) {
                const auto& m = cell.image->margin;
                c.box = local ? axes.relative(u + m.left, y + m.top, c.box.width, c.box.height)
                              : axes.map(u + m.left, y + m.top, c.box.width, c.box.height, slot);
                if (!local) {
                    anchor(cell.image->id, c.box);
                    if (!cell.image->link_href.empty() && c.box.width > 0 && c.box.height > 0) {
                        link_bytes += cell.image->link_href.size();
                        if (retired_links + scene.links.size() >= 131072 || link_bytes > max_link_bytes)
                            throw std::length_error("Flow link budget exceeded");
                        scene.links.push_back({cell.image->link_href, c.box, false});
                        anchor(cell.image->link_id, c.box);
                    }
                }
                (local ? *local : scene.commands).push_back(std::move(c));
                u += cell.advance;
                continue;
            }
            const bool expand = gap && i + 1 < row.cells.size() && flow::ruby_spacing(c, row.cells[i + 1].command);
            if (cell.hidden) {
                // Keep the exact advance, including discretionary hyphens
                // and ruby spacing, but emit no selectable or clickable ink.
                u += cell.advance + (expand ? gap : 0.f);
                continue;
            }
            auto& out_cmds = local ? *local : scene.commands;
            const auto emit_fill = [&](Box box, std::uint32_t color) {
                if (!(color >> 24) || box.width <= 0 || box.height <= 0) return;
                Command bg{};
                bg.kind = CommandKind::Fill;
                bg.box = box;
                bg.color = color;
                out_cmds.push_back(std::move(bg));
            };
            c.box = local ? axes.relative(u, y, cell.advance, cell.size)
                          : axes.map(u, y, cell.advance, cell.size, slot);
            if (cell.background >> 24) emit_fill(c.box, cell.background);
            c.text_x = c.box.x;
            c.text_baseline = c.box.y;
            if (c.text_axis == TextAxis::Horizontal) c.text_baseline += cell.ascent;
            if (c.text_axis == TextAxis::VerticalUpright) c.text_x += cell.size / 2;
            if (c.text_axis == TextAxis::VerticalSideways) c.text_x += cell.size - cell.ascent;
            if (c.text_axis == TextAxis::VerticalCombined) {
                c.text_x += (cell.size - c.shaped_text->x_advance * c.text_scale_x) / 2;
                c.text_baseline += cell.ascent;
            }
            out_cmds.push_back(std::move(c));
            if (cell.decoration && (cell.decoration_color >> 24) && cell.advance > 0 && cell.size > 0) {
                const float stroke = std::max(1.f, cell.size / 16.f);
                const float deco_span = cell.advance + (expand ? gap : 0.f);
                const auto emit_deco = [&](float dv) {
                    const Box rect = local ? axes.relative(u, y + dv, deco_span, stroke)
                                           : axes.map(u, y + dv, deco_span, stroke, slot);
                    if (rect.width <= 0 || rect.height <= 0) return;
                    Command deco{};
                    deco.kind = CommandKind::TextDecoration;
                    deco.box = rect;
                    deco.color = cell.decoration_color;
                    deco.stroke_width = stroke;
                    if (axes.vertical()) {
                        const float cx = rect.x + rect.width * 0.5f;
                        deco.path = {0.f, cx, rect.y, 1.f, cx, rect.y + rect.height};
                    } else {
                        const float cy = rect.y + rect.height * 0.5f;
                        deco.path = {0.f, rect.x, cy, 1.f, rect.x + rect.width, cy};
                    }
                    out_cmds.push_back(std::move(deco));
                };
                if (cell.decoration & flow::DecorationUnderline) {
                    const float dv = axes.vertical() ? 0.f
                        : std::min(std::max(0.f, cell.size - stroke), cell.ascent + stroke);
                    emit_deco(dv);
                }
                if (cell.decoration & flow::DecorationLineThrough) {
                    const float dv = axes.vertical() ? std::max(0.f, (cell.size - stroke) * 0.5f)
                        : std::max(0.f, cell.ascent * 0.62f);
                    emit_deco(dv);
                }
                if (cell.decoration & flow::DecorationOverline) {
                    const float dv = axes.vertical() ? std::max(0.f, cell.size - stroke) : 0.f;
                    emit_deco(dv);
                }
            }
            u += cell.advance + (expand ? gap : 0.f);
        }
    }

    void fill(Box box, std::uint32_t color) {
        if (!(color >> 24) || box.width <= 0 || box.height <= 0) return;
        Command command{};
        command.kind = CommandKind::Fill;
        command.box = box;
        command.color = color;
        scene.commands.push_back(std::move(command));
    }

    void anchor(const std::string& id, Box bounds, const std::string* note = nullptr) {
        if (id.empty() || anchors.contains(id)) return;
        scene.anchors.push_back({id, bounds, note != nullptr, note ? *note : std::string{}});
        anchors.insert(id);
    }

    void opening_targets(const Block& b, Box start) {
        if (axes.mode == WritingMode::VerticalRl) start.x += start.width;
        if (axes.vertical()) start.width = 0;
        else start.height = 0;
        for (const auto& id : b.opening_ids) anchor(id, start);
    }

    // Build regions from final physical glyph boxes, after float placement,
    // justification, bidi reordering and the translation of note fragments.
    void link_regions(std::size_t begin) {
        if (links.empty()) return;
        std::uint32_t previous = 0;
        const auto flush = [&] {
            if (previous) anchor(links.at(previous).id, scene.links.back().bounds);
        };
        auto formula = std::lower_bound(scene.math.begin(), scene.math.end(), begin,
            [](const auto& f, auto index) { return f.nodes.front().command_begin < index; });
        for (auto i = begin; i < scene.commands.size(); ++i) {
            if (i % 256 == 0) platform.check_cancelled();
            // Only the outer link can wrap a formula. Its last command is
            // a source token. Include generated signs, rules and gaps too.
            const Box* math_box = nullptr;
            if (formula != scene.math.end() && formula->nodes.front().command_begin == i) {
                const auto& root = formula++->nodes.front();
                math_box = &root.bounds;
                i = root.command_end - 1;
            }
            const auto& c = scene.commands[i];
            if (!math_box && (c.kind == CommandKind::Fill || c.kind == CommandKind::TextDecoration) &&
                !c.text_node) continue;
            const auto& box = math_box ? *math_box : c.box;
            const auto found = links.find(c.text_node);
            if (found == links.end() || !(box.width > 0 && box.height > 0)) {
                flush();
                previous = 0;
                continue;
            }
            if (previous == c.text_node) {
                auto& region = scene.links.back().bounds;
                // Only join touching runs. Bidi islands on the same line
                // must never turn the intervening unlinked text into a hit.
                const auto far = [](float x) { return std::nextafter(x, INFINITY); };
                const auto merge = [&](float& start, float& length, float pos, float size) {
                    if (pos > far(start + length) || start > far(pos + size)) return false;
                    const auto end = std::max(start + length, pos + size);
                    start = std::min(start, pos);
                    length = end - start;
                    return true;
                };
                const bool vertical_cmd = c.text_axis != TextAxis::Horizontal;
                if (vertical_cmd
                        ? region.x == box.x && region.width == box.width &&
                            merge(region.y, region.height, box.y, box.height)
                        : region.y == box.y && region.height == box.height &&
                            merge(region.x, region.width, box.x, box.width)) {
                    continue;
                }
            }
            flush();
            previous = c.text_node;
            const auto& info = found->second;
            link_bytes += info.href.size();
            if (retired_links + scene.links.size() >= 131072 || link_bytes > max_link_bytes)
                throw std::length_error("Too many flow link regions");
            scene.links.push_back({info.href, box, info.footnote});
        }
        flush();
    }

    // Page trials keep a source continuation and vector sizes. Never copy
    // the completed pages. A column retry happens before staging its notes.
    struct Frontier {
        std::size_t commands, anchors, links, bytes;
        std::size_t block, first, cost;
        std::vector<float> measures;
        DeferredFloats::Frozen frozen;
        DeferredFloats deferred;
        flow::TablePosition row;
    };

    Frontier frontier() const {
        return {scene.commands.size(), scene.anchors.size(), scene.links.size(), link_bytes,
                block, first, first || !atoms.empty() ? paragraph_start : shaped, measures, frozen,
                deferred, table_position};
    }

    void rollback(const Frontier& at) {
        truncate_anchors(at.anchors);
        scene.links.resize(at.links);
        link_bytes = at.bytes;
        truncate_commands(at.commands);
        ended = false;
        block = at.block;
        reset_table_rows();
        table_position = at.row;
        static_cast<ParagraphBuffer&>(*this) = {};
        first = at.first;
        shaped = paragraph_start = at.cost;
        measures = at.measures;
        frozen = at.frozen;
        deferred = at.deferred;
    }

    // Compare source progress independently of the paint order. A different
    // column limit must never trade a line of prose for a pending note or
    // strand a figure merely to make the page appear more even.
    auto source_position() const {
        detail::CheckpointWriter carry;
        notes.save(carry);
        if (has_floats) deferred.save(carry, {});
        return std::tuple{block, first, table_position.row, table_position.part,
                          table_position.opening, std::move(carry.data)};
    }

    bool next() {
        if (ended) return false;
        platform.check_cancelled();
        if (pages >= 65535) throw std::length_error("Too many flow pages");
        const auto start = frontier();
        const auto break_count = scene.fragmentation_breaks.size();
        const auto fragment_count = scene.flow_fragments.size();
        const auto width = scene.width, height = scene.height;
        const auto previous_pages = pages;
        notes.begin_page();
        const auto rewind = [&] {
            notes.rewind();
            rollback(start);
            scene.fragmentation_breaks.resize(break_count);
            scene.flow_fragments.resize(fragment_count);
            scene.width = width;
            scene.height = height;
            pages = previous_pages;
            axes.column = 0;
        };
        try {
            auto confirmed = layout_page(flow::ColumnLimits(axes.columns, page_limit()));
            if (balancing() && (confirmed.terminal || axes.column_fill == ColumnFill::BalanceAll)) {
                const auto target = source_position();
                flow::balance_columns(axes, confirmed, [&](const flow::ColumnLimits& limits)
                                      -> std::optional<flow::ColumnPage> {
                    rewind();
                    if (!column_paragraphs) column_paragraphs.emplace();
                    try {
                        auto candidate = layout_page(limits);
                        if (source_position() == target) return candidate;
                    } catch (const flow::ShortColumn&) {
                        // Rejected trial. Real layout errors and cancellation
                        // must propagate through the outer page transaction.
                    }
                    return {};
                });
            }
            column_paragraphs.reset();
            if (!pages && options.stage_ready) options.stage_ready(LayoutStage::PreviewLayoutFrontier);
            ++pages;
            if (!options.continuous) scene.height = (streaming ? 1 : pages) * axes.height;
            const auto next_side = deferred.empty() && !notes.pending()
                ? requested_side(block, first, table_position) : FragmentationPageSide::Any;
            scene.fragmentation_breaks.push_back({scene.height,
                ended ? FragmentationRule::Allow : FragmentationRule::Force, next_side});
            if (ended && options.stage_ready) {
                options.stage_ready(LayoutStage::LayoutComplete);
                options.stage_ready(LayoutStage::FullPaintComplete);
            }
            platform.check_cancelled();
            notes.commit();
            if (mixed) {
                if (block >= blocks.size() || mixed->owner != &blocks[block]) {
                    mixed.reset();
                } else {
                    // Only committed strips can be released. Balance trials
                    // and cancelled pages still need the original commands.
                    auto& strips = mixed->plan.strips;
                    while (mixed->retired < strips.size() && strips[mixed->retired].line_end <= first) {
                        auto& strip = strips[mixed->retired++];
                        decltype(strip.commands){}.swap(strip.commands);
                        decltype(strip.anchors){}.swap(strip.anchors);
                    }
                }
            }
            if (table) {
                if (block < blocks.size() && blocks[block].table && table->owns(*blocks[block].table))
                    table->end_trials();
                else table.reset();
            }
            return true;
        } catch (...) {
            column_paragraphs.reset();
            rewind();
            mixed.reset();
            table.reset();
            throw;
        }
    }

    void truncate_anchors(std::size_t count) {
        for (auto i = count; i < scene.anchors.size(); ++i) anchors.erase(scene.anchors[i].id);
        scene.anchors.resize(count);
    }

    float page_limit() const {
        return options.continuous ? std::numeric_limits<float>::infinity() : axes.block_size();
    }

    // The measured width includes a visible discretionary mark and excludes
    // collapsible line-end whitespace. Only non-final justified lines can
    // give up part of their natural space.
    double line_width(const LineMetrics& line, bool shrink) const {
        auto stop = line.end;
        if (stop > line.begin && (atoms[stop - 1].newline || atoms[stop - 1].space)) --stop;
        double advance = 0, spaces = 0;
        for (auto i = line.begin; i < stop; ++i) {
            advance += atoms[i].advance();
            if (atoms[i].space) spaces += atoms[i].advance();
        }
        if (shrink && line.end != atoms.size() && !atoms[line.end - 1].newline &&
            options.paragraph == ParagraphStrategy::Optimized)
            advance -= detail::max_space_shrink * spaces;
        return advance;
    }

    void paint_line(const Block& b, const LineMetrics& line, FloatLine area, float slot,
                    std::vector<Command>* local = nullptr) {
        const bool first_line = !first;
        const auto indent = first ? 0.f : std::clamp(b.indent, 0.f, area.width);
        const auto padding = (line.extent - line.thickness()) / 2;
        const auto main_v = area.y + padding + (axes.mode == WritingMode::VerticalLr ? line.under : line.over);
        if (first_line && outside_marker) {
            const auto& cell = *outside_marker;
            const float gap = std::max(2.f, cell.size * 0.4f);
            const float u = b.rtl ? area.x + area.width + gap : area.x - gap - cell.advance;
            if (local || (u >= -0.01f && u + cell.advance <= axes.inline_size() + 0.01f)) {
                const float ascent = axes.vertical() ? cell.size / 2 : cell.ascent;
                const float y = main_v + (line.baseline ? line.baseline - ascent : (line.base - cell.size) / 2);
                auto c = cell.command;
                c.box = local ? axes.relative(u, y, cell.advance, cell.size)
                              : axes.map(std::max(0.f, u), y, cell.advance, cell.size, slot);
                c.text_x = c.box.x;
                c.text_baseline = c.box.y;
                if (c.text_axis == TextAxis::Horizontal) c.text_baseline += cell.ascent;
                if (c.text_axis == TextAxis::VerticalUpright) c.text_x += cell.size / 2;
                if (c.text_axis == TextAxis::VerticalSideways) c.text_x += cell.size - cell.ascent;
                (local ? *local : scene.commands).push_back(std::move(c));
            }
        }
        put_line(b, line.end, indent, main_v, line.base, slot, area.x, area.width, line.baseline, local);
        first = line.end;
    }

    struct FigureMetrics {
        std::vector<Box> boxes;
        float width = 0, margins = 0;
        double height = 0;
    };

    FigureMetrics measure_images(const Block& b, float max_width, float limit) {
        const auto& f = *b.figure;
        FigureMetrics metrics;
        auto& [boxes, max_img_w, total_margin_v, total_img_h] = metrics;
        if (!f.text_only) {
            // Apply the page-height constraint to the group once, after
            // CSS sizing. Capping each member first distorts relative sizes.
            const auto image_limit = f.images.size() > 1 ? std::numeric_limits<float>::infinity() : limit;
            boxes.reserve(f.images.size());
            for (const auto& img : f.images) {
                boxes.push_back(img.size(platform, max_width, image_limit));
                max_img_w = std::max(max_img_w, boxes.back().width + img.margin.horizontal());
                total_img_h += boxes.back().height;
                total_margin_v += img.margin.vertical();
            }
        }
        return metrics;
    }

    // Use a fresh track to size the pictures, independent of preceding content.
    void plan_caption(const Block& b, float caption_width, float limit,
                      float image_margins, double image_height) {
        const auto& f = *b.figure;
        caption_parts.clear();
        prepare(b, caption_width);
        if (lines.empty()) return;
        std::vector<flow::FloatLine> rows;
        rows.reserve(lines.size());
        for (const auto& line : lines) rows.push_back({line.begin, line.extent});
        const auto room = detail::inner_extent(limit, f.caption_gap + f.caption_after);
        caption_parts = flow::split_float_lines(rows, room, b.orphans, b.widows,
            !f.text_only, !f.text_only && f.caption_before, image_margins, image_height,
            options.continuous, platform);
    }

    const CaptionPart& caption_at(std::size_t atom) const {
        const auto it = std::ranges::lower_bound(caption_parts, atom, {}, &CaptionPart::atom);
        if (it == caption_parts.end() || it->atom != atom)
            throw std::invalid_argument("Invalid caption continuation");
        return *it;
    }

    struct FigureGeometry {
        float available, fresh, limit, width;
        FigureMetrics metrics;
    };

    FigureGeometry figure_geometry(const Block& b, float fresh_inset) {
        const auto& f = *b.figure;
        using detail::inner_extent;
        const auto available = inner_extent(inner_extent(b.content.width(axes.inline_size()), f.margin.horizontal()),
                                            f.padding.horizontal());
        const auto fresh = inner_extent(page_limit(), fresh_inset);
        const auto limit = inner_extent(inner_extent(fresh, f.margin.vertical()), f.padding.vertical());
        const auto max_width = f.width > 0 ? f.width : available;
        auto metrics = measure_images(b, max_width, limit);
        float width = f.width > 0 ? f.width : f.text_only ? available : metrics.width;
        if (!(width > 0 && width <= available && limit > 0))
            throw std::length_error("Invalid figure dimensions");
        return {available, fresh, limit, width, std::move(metrics)};
    }

    void prepare_float(const Block& b, float width, float limit) {
        if (!first || float_parts.empty()) {
            const auto& f = *b.figure;
            const auto start = shaped;
            const auto index = first;
            float_parts = flow::measure_float_children(
                b, width, limit, f.width < 0, platform,
                [&](const Block& kid, float avail) -> flow::FloatChildLayout {
                    prepare(kid, avail);
                    double widest = 0;
                    for (const auto& line : lines) widest = std::max(widest, line_width(line, kid.justify));
                    return {local_lines(kid, avail), static_cast<float>(widest)};
                });
            paragraph_start = start;
            first = index;
        }
        if (first >= float_parts.size()) throw std::invalid_argument("Invalid float fragment");
    }

    // Deferred placement and cold resume must use the same shrink-to-fit
    // measure as ordinary placement, including auto-sized SVG figures.
    void prepare_figure_caption(const Block& b) {
        const auto& f = *b.figure;
        const auto geometry = figure_geometry(b, b.pad_top + b.pad_bottom);
        if (!b.child_blocks.empty()) {
            prepare_float(b, geometry.width, geometry.limit);
            return;
        }
        const auto width = detail::inner_extent(geometry.width, f.caption_start + f.caption_end);
        if (!(width > 0)) throw std::length_error("No inline space for caption");
        plan_caption(b, width, geometry.limit, geometry.metrics.margins, geometry.metrics.height);
    }

    bool place_figure(const Block& b, FloatBands& bands, float& v, float slot, float available_height,
                      float fresh_inset, bool* more = nullptr) {
        const auto& f = *b.figure;
        using detail::inner_extent;
        auto [available, fresh, limit, width, metrics] = figure_geometry(b, fresh_inset);
        auto& boxes = metrics.boxes;
        const auto total_margin_v = metrics.margins;
        auto total_img_h = metrics.height;
        measures.clear();
        const flow::MeasuredFloatBox* multi_box = nullptr;
        float caption = 0;
        const CaptionPart* part = nullptr;
        const auto caption_width = inner_extent(width, f.caption_start + f.caption_end);
        if (!b.child_blocks.empty()) {
            prepare_float(b, width, limit);
            multi_box = &float_parts[first];
            width = multi_box->width;
        } else if (!b.pieces.empty()) {
            if (!(caption_width > 0)) throw std::length_error("No inline space for caption");
            if (!first || atoms.empty()) plan_caption(b, caption_width, limit, total_margin_v, total_img_h);
            if (!caption_parts.empty()) {
                part = &caption_at(first);
                caption = part->height;
            }
            if (f.text_only && f.width < 0 && lines.size() == 1)
                width = std::min(width, static_cast<float>(line_width(lines.front(), b.justify)));
        } else {
            lines.clear();
            atoms.clear();
        }
        const auto label = multi_box ? 0.f : caption + f.caption_gap + f.caption_after;
        const bool with_image = !f.text_only && (!part || part->picture);
        if (with_image && (label > 0 || boxes.size() > 1)) {
            const auto remaining = inner_extent(inner_extent(limit, label), total_margin_v);
            if (remaining <= 0) throw std::length_error("No space for captioned image");
            if (total_img_h > remaining) {
                total_img_h = detail::scale_images(boxes, double(remaining) / total_img_h);
            }
        }
        const auto picture = !with_image ? 0.f : static_cast<float>(total_img_h) + total_margin_v;
        const auto h = (multi_box ? multi_box->height : picture + label) + f.padding.vertical();
        const auto w = width + f.padding.horizontal();
        const auto outer_width = w + f.margin.horizontal();
        const auto outer_height = h + f.margin.vertical();
        if (!(outer_width > 0 && outer_height > 0 && outer_height <= fresh))
            throw std::length_error("Figure and caption do not fit on a full page");
        const bool opening = multi_box ? !first : !part || !part->begin;
        const bool closing = multi_box ? first + 1 == float_parts.size() : !part || part->end == lines.size();
        if (more) *more = !closing;
        else if (!closing) throw std::invalid_argument("Deferred float cannot contain a partial caption");
        const float top = bands.clear(v, b.clear);
        Box box;
        if (f.side == FloatSide::None) {
            const auto y = bands.clear(top, FloatSide::Both);
            if (y + outer_height > available_height) return false;
            box = {b.content.start, y, outer_width, outer_height};
            v = y + outer_height;
        } else {
            auto placed = bands.place(f.side, top, outer_width, outer_height, available_height, b.content);
            if (!placed) return false;
            box = *placed;
        }
        float x = box.x + f.margin.left, y = box.y + f.margin.top;
        if (f.side == FloatSide::None && f.auto_start)
            x += (available - width) / (f.auto_end ? 2 : 1);
        const auto bounds = axes.map(x, y, w, h, slot);
        if (opening) {
            opening_targets(b, bounds);
            anchor(b.id, bounds);
        }
        fill(bounds, b.background);
        flow::paint_box_borders(axes, x, y, w, h, slot,
                                opening ? b.top_rule : detail::FlowRule{},
                                closing ? b.bottom_rule : detail::FlowRule{},
                                b.inline_start_rule, b.inline_end_rule,
                                [&](const Box& rect, std::uint32_t color) { fill(rect, color); });
        x += f.padding.left;
        y += f.padding.top;
        if (multi_box) {
            flow::paint_float_children(
                *multi_box, axes, x, y, slot, scene,
                [&](const Box& rect, std::uint32_t color) { fill(rect, color); },
                [&](const std::string& id, const Box& rect) { anchor(id, rect); },
                [&](const Block& child, const Box& rect) { opening_targets(child, rect); });
            if (!closing) ++first;
            else float_parts.clear();
            return true;
        }
        const auto paint_caption = [&, width = width](float cap_y) {
            const float cap_x = x + f.caption_start;
            const auto label_width = f.text_only ? width : caption_width;
            if (opening && caption > 0) anchor(f.caption_id, axes.map(cap_x, cap_y, label_width, caption, slot));
            const auto end = part ? part->end : lines.size();
            for (std::size_t i = part ? part->begin : 0; i < end; ++i) {
                const auto& line = lines[i];
                paint_line(b, line, {cap_x, cap_y, label_width}, slot);
                cap_y += line.extent;
            }
        };
        if (f.caption_before) {
            paint_caption(y + f.caption_gap);
            y += label;
        }
        if (with_image) {
            float img_y = y;
            for (std::size_t i = 0; i < f.images.size(); ++i) {
                const auto& img = f.images[i];
                const auto& img_box = boxes[i];
                Command command{};
                command.kind = img.is_svg ? CommandKind::Svg : CommandKind::Image;
                command.text = img.path;
                const auto& m = img.margin;
                const auto spare = std::max(0.f, width - m.horizontal() - img_box.width);
                const auto inset = !img.auto_left ? 0.f : img.auto_right ? spare / 2 : spare;
                command.box = axes.map(x + m.left + inset, img_y + m.top, img_box.width, img_box.height, slot);
                anchor(img.id, command.box);
                scene.commands.push_back(std::move(command));
                img_y += img_box.height + m.vertical();
            }
        }
        if (!f.caption_before) paint_caption(y + picture + f.caption_gap);
        return true;
    }

    // An empty page can relax widows and orphans. A page with a float
    // already on it is not empty even when the body has yet to advance.
    std::size_t line_limit(const Block& b, std::size_t begin, std::size_t fit, bool fresh) const {
        if (fit == lines.size()) return fit;
        if (fit == begin && fresh)
            throw std::length_error("Flow line exceeds page extent");
        if (!fresh && b.avoid_inside) return begin;
        const auto latest = lines.size() > b.widows ? lines.size() - b.widows : 0;
        const auto stop = std::min(fit, latest);
        if (stop >= begin + b.orphans) return stop;
        return fresh ? fit : begin;
    }

    static constexpr std::size_t max_measures = 4096;

    bool place_waiting(const Block& b, FloatBands& bands, float inset, float slot, float limit) {
        float top = bands.clear(0, b.figure->parent_clear) + inset;
        std::size_t cost;
        {
            ParagraphScope scratch(*this);
            if (!place_figure(b, bands, top, slot, limit, inset)) return false;
            cost = shaped;
        }
        shaped += cost;
        if (first) paragraph_start += cost;
        if (shaped > 500000) throw std::length_error("Flow shaping limit reached");
        return true;
    }

    // A deferred float changes the available width for an interrupted
    // paragraph. Freeze the published line ends (including discretionary
    // hyphens), then solve the suffix against this sheet's exclusions.
    void freeze_prefix(const Block& b, float full) {
        if (atoms.empty()) {
            shaped = paragraph_start;
            prepare(b, full, nullptr, true);
        }
        const auto it = std::lower_bound(lines.begin(), lines.end(), first,
            [](const auto& line, std::size_t n) { return line.begin < n; });
        if (it == lines.end() || it->begin != first || chosen.size() != lines.size())
            throw std::logic_error("Lost paragraph break at deferred float");
        const auto count = static_cast<std::size_t>(it - lines.begin());
        if (count > DeferredFloats::frozen_limit) throw std::length_error("Too many frozen lines");
        frozen = std::make_shared<DeferredFloats::Ends>(chosen.begin(), chosen.begin() + count);
        atoms.clear();
    }

    float body_limit(const flow::NotePage& page) const {
        return page.deferred ? 0.f : static_cast<float>(column_limit - page.height);
    }

    std::size_t fit_lines(const Block& b, const FloatBands& bands, float top, bool fresh,
                          std::vector<FloatLine>& slots, flow::NotePage& page, bool waiting,
                          flow::NotePage* suffix, bool opening) {
        const auto full = b.content.width(axes.inline_size());
        const auto edge = bands.clear(0, FloatSide::Both);
        const auto start_work = first ? paragraph_start : shaped;
        const bool wrap = top < edge;
        if (first && wrap) freeze_prefix(b, full);
        if (!first || wrap) {
            measures.clear();
            if (wrap) {
                auto initial = bands.lines(top, b.leading, body_limit(page), max_measures, b.content);
                for (const auto& row : initial) measures.push_back(row.width);
            }
        }
        const auto before = page;
        std::vector<std::size_t> targets;
        const auto reserve = [&](std::size_t n, float bottom, bool first_line) {
            if (notes.empty()) return true;
            targets.clear();
            for (auto i = lines[n].begin; i < lines[n].end; ++i) {
                const auto& atom = atoms[i];
                if (atom.span && !atom.space && !atom.newline) notes.collect(atom.span->node, targets);
            }
            return notes.reserve(page, targets, column_limit - std::max(edge, bottom), fresh && first_line);
        };
        // Reconcile the shape of each line with its actual height (ruby,
        // inline images and font changes) and any rows moved by widows.
        // Every pass checks full line boxes. Even on the last pass an
        // indivisible word must move below an exclusion before painting.
        for (int attempt = 0;; ++attempt) {
            if (attempt) page = before;
            if (atoms.empty() || attempt) {
                shaped = start_work;
                // A float, a frozen prefix or a pending figure can change
                // the shape of the suffix even at the same column width.
                const bool uniform = column_paragraphs && !wrap && !waiting && !frozen && measures.empty();
                if (!uniform || !column_paragraphs->recall(b, full, *this)) {
                    prepare(b, full, nullptr, waiting);
                    if (uniform) column_paragraphs->remember(b, *this);
                }
            }
            if (atoms.empty()) return 0;
            const auto it = std::lower_bound(lines.begin(), lines.end(), first,
                [](const auto& line, std::size_t n) { return line.begin < n; });
            if (it == lines.end() || it->begin != first) throw std::logic_error("Lost line boundary");
            const auto begin = static_cast<std::size_t>(it - lines.begin());
            slots.clear();
            float y = top;
            for (auto n = begin; n < lines.size(); ++n) {
                const auto& line = lines[n];
                const auto height = line.extent + (n + 1 == lines.size() ? b.pad_bottom : 0.f);
                if (y + height > body_limit(page)) break;
                FloatLine area{b.content.start, y, full};
                if (y < edge) {
                    double minimum = line_width(line, b.justify);
                    // Preserve a first-line indent that fits the column. A
                    // narrow interval may have to wait for the float to end.
                    if (!n && b.indent > 0 && minimum + b.indent <= full) minimum += b.indent;
                    float required = static_cast<float>(minimum);
                    if (required < minimum) required = std::nextafter(required, full);
                    auto row = bands.line(y, height, required, body_limit(page), b.content);
                    if (!row) break;
                    area = *row;
                }
                // If the following block asks to stay with this one, a
                // legal break inside this paragraph may be the last option.
                if (suffix && lines.size() - n == b.widows) *suffix = page;
                if (!reserve(n, area.y + height, n == begin)) break;
                slots.push_back(area);
                y = area.y + line.extent;
            }
            auto stop = line_limit(b, begin, begin + slots.size(), fresh);
            // On a fresh sheet even a heading and the minimum fragment
            // might not fit. Relax avoidance and widow/orphan minima only
            // when the run has no earlier legal break on this sheet.
            if (stop == begin && opening && !slots.empty()) stop = begin + slots.size();
            if (stop - begin != slots.size() && page.parts.size() != before.parts.size()) {
                // A widow or an orphan may take its call to the next page.
                // Rebuild reservations only for the surviving prefix.
                page = before;
                for (auto n = begin; n < stop; ++n)
                    if (!reserve(n, slots[n - begin].y + lines[n].extent, n == begin))
                        throw std::logic_error("Lost footnote reservation");
            }
            slots.resize(stop - begin);
            if (!wrap || !stop || attempt == 2) return begin;
            std::vector<float> widths;
            for (const auto& row : slots) {
                if (row.y >= edge || widths.size() == max_measures) break;
                widths.push_back(row.width);
            }
            if (widths == measures) return begin;
            measures = std::move(widths);
        }
    }

    // A cell uses the same shaper, bidi resolver and line builder as prose.
    // Temporary work is charged exactly once when its group becomes visible,
    // including when a cache restore had to re-create a row in progress.
    void prepare_cell(const Block& b, float width, flow::CellWidths* intrinsic = nullptr) {
        const auto previous = shaped;
        shaped = 0;
        measures.clear();
        prepare(b, width, intrinsic);
        table_work += shaped;
        shaped = previous;
        if (table_work > 500000) throw std::length_error("Table shaping limit reached");
    }

    std::vector<flow::LocalLine> local_lines(const Block& b, float width) {
        std::vector<flow::LocalLine> result;
        result.reserve(lines.size());
        first = 0;
        for (const auto& line : lines) {
            if (result.size() % 128 == 0) platform.check_cancelled();
            auto& text = result.emplace_back();
            text.height = line.extent;
            paint_line(b, line, {0, 0, width}, 0, &text.commands);
        }
        first = 0;
        atoms.clear();
        return result;
    }

    bool balancing() const {
        return axes.columns > 1 && axes.column_fill != ColumnFill::Auto;
    }

    void reset_table_rows() noexcept {
        // Retain at most one table through the bounded page trials. A
        // cancelled page drops even this state before returning to the host.
        if (table && balancing()) table_work = table->rewind_body();
        else table.reset();
    }

    // A cursor has fixed viewport and column widths. Only page placement
    // changes during continuation and balance trials. Keep one local plan.
    struct MixedLayout {
        const Block* owner;
        flow::OrthogonalPlan plan;
        std::size_t cost;
        std::size_t retired = 0;
    };
    std::optional<MixedLayout> mixed;

    const MixedLayout& mixed_layout(const Block& b) {
        if (!mixed || mixed->owner != &b) {
            mixed.reset();
            std::size_t work = 0;
            auto plan = prepare_orthogonal(b, work);
            mixed.emplace(MixedLayout{&b, std::move(plan), work});
        }
        return *mixed;
    }

    flow::OrthogonalPlan prepare_orthogonal(const Block& b, std::size_t& work) {
        const bool parallel = axes.vertical() && *b.writing_mode != WritingMode::HorizontalTb;
        const auto track = b.content.width(axes.inline_size());
        const auto capacity = std::max(0.f, page_limit() - b.pad_top - b.pad_bottom);
        const auto max_block = parallel ? capacity : track;
        // A scrolling surface has unbounded block extent, but a line of
        // orthogonal text still needs a finite measure. Honor an explicit
        // author size, otherwise use the initial containing viewport.
        const auto fresh_inline = parallel ? track :
            (options.continuous && b.child_inline_size <= 0 ? axes.block_size() : capacity);
        const float child_inline = b.child_inline_size > 0
            ? std::min(b.child_inline_size, fresh_inline) : fresh_inline;
        ParagraphScope scratch(*this);
        const auto saved_axes = axes;
        struct RestoreAxes {
            Axes& target;
            Axes saved;
            ~RestoreAxes() { target = saved; }
        } restore_axes{axes, saved_axes};
        Axes sub{};
        sub.mode = *b.writing_mode;
        if (sub.vertical()) { sub.width = max_block; sub.height = child_inline; }
        else { sub.width = child_inline; sub.height = max_block; }
        axes = sub;
        auto plan = flow::plan_orthogonal(b, parallel, max_block, child_inline,
            [&](const Block& kid, float avail) -> flow::OrthogonalPreparedBlock {
                prepare(kid, avail);
                double widest = 0;
                for (const auto& line : lines) {
                    // Justified non-final lines have already been allocated
                    // the available track. Only shrink natural-width lines.
                    if (kid.justify && line.end && line.end < atoms.size() && !atoms[line.end - 1].newline) {
                        widest = avail;
                        break;
                    }
                    auto width = line_width(line, false);
                    if (!line.begin && kid.indent > 0 && width + kid.indent <= avail)
                        width += kid.indent;
                    widest = std::max(widest, width);
                }
                return {local_lines(kid, avail), static_cast<float>(widest)};
            });
        work = shaped;
        return plan;
    }

    flow::TablePager& table_for(const Block& b) {
        if (!table || !table->owns(*b.table)) {
            table.reset();
            table_work = 0;
            grapheme_widths.clear();
            flow::TableTypesetter type;
            type.balancing = balancing();
            type.intrinsic = [this, cache = std::map<WidthKey, flow::CellWidths>{}](const Block& c) mutable {
                std::optional<WidthKey> key;
                if (c.pieces.size() == 1 && !c.pieces.front().ruby && c.pieces.front().base.size() == 1) {
                    const auto& span = c.pieces.front().base.front();
                    const auto& style = span.style;
                    const int flags = (span.combine ? 1 : 0) | (style.space_all ? 2 : 0) |
                                      (static_cast<int>(style.hyphens) << 2) |
                                      (static_cast<int>(style.white_space) << 4);
                    key.emplace(style.font, style.size, style.language, style.orientation,
                                c.language, c.rtl, flags, content(span));
                    if (auto hit = cache.find(*key); hit != cache.end()) return hit->second;
                }
                flow::CellWidths widths;
                prepare_cell(c, std::numeric_limits<float>::max(), &widths);
                atoms.clear();
                if (key && cache.size() < width_cache_limit) cache.emplace(*key, widths);
                return widths;
            };
            type.layout = [&](const Block& c, float width) {
                prepare_cell(c, width);
                return local_lines(c, width);
            };
            type.check = [&] { platform.check_cancelled(); };
            type.work = [&] { return table_work; };
            table = std::make_unique<flow::TablePager>(*b.table, page_limit(), std::move(type));
        }
        return *table;
    }

    flow::PageCut save_cut(float bottom, const DeferredFloats& waiting,
                           const flow::NotePage& page) const {
        flow::PageCut point;
        point.block = block;
        point.first = first;
        point.shaped = first ? paragraph_start : shaped;
        point.commands = scene.commands.size();
        point.anchors = scene.anchors.size();
        point.bottom = bottom;
        point.waiting = waiting;
        point.notes = page;
        if (first) {
            point.measures = measures;
            point.frozen = frozen;
        }
        return point;
    }

    float apply_cut(flow::PageCut&& cut, DeferredFloats& waiting, flow::NotePage& page) {
        truncate_commands(cut.commands);
        truncate_anchors(cut.anchors);
        for (auto i = cut.start_anchor; i < cut.end_anchor; ++i)
            scene.anchors[i].bounds = cut.fragment;
        for (const auto& [idx, box] : cut.background_fixes)
            if (idx < scene.commands.size()) scene.commands[idx].box = box;
        block = cut.block;
        reset_table_rows();
        table_position = {};
        static_cast<ParagraphBuffer&>(*this) = {};
        first = cut.first;
        shaped = paragraph_start = cut.shaped;
        measures = std::move(cut.measures);
        frozen = std::move(cut.frozen);
        waiting = std::move(cut.waiting);
        page = std::move(cut.notes);
        return cut.bottom;
    }

    FragmentationPageSide requested_side(std::size_t index, std::size_t offset,
                                         flow::TablePosition row) const {
        if (options.continuous) return FragmentationPageSide::Any;
        return flow::page_request(blocks, index, offset, row).value_or(FragmentationPageSide::Any);
    }

    flow::ColumnPage layout_page(const flow::ColumnLimits& limits) {
        const auto slot = axes.height * slot_index();
        axes.column = 0;
        if (!pages) {
            const auto side = requested_side(block, first, table_position);
            const auto rule = side == FragmentationPageSide::Any ? FragmentationRule::Allow
                                                                  : FragmentationRule::Force;
            scene.fragmentation_breaks.push_back({0, rule, side});
            const auto bounds = axes.map(-axes.offset(), 0, axes.full_inline_size(), axes.block_size(), 0);
            anchor(body_id, bounds);
        }
        const auto background_index = scene.commands.size();
        fill({0, slot, axes.width, axes.height}, background);
        flow::ColumnPage result;
        result.used.resize(axes.columns);
        std::size_t occupied = 0;
        float bottom = 0;
        for (std::size_t i = 0; i < limits.size(); ++i) {
            axes.column = i;
            column_limit = limits[i];
            const auto begin = scene.commands.size();
            std::optional<Frontier> prior;
            if (has_floats) prior = frontier();
            if (const auto delay = append_column({}, result, bottom)) {
                // Allow a single alternate placement of the float which
                // displaced all prose after a heading at the column start.
                rollback(*prior);
                if (append_column(delay, result, bottom))
                    throw std::logic_error("Repeated Flow float trial");
            }
            link_regions(begin);
            page_markers.place(scene, begin, platform,
                [this](const auto& id, Box bounds) { anchor(id, bounds); });
            if (!options.continuous && scene.commands.size() > begin) {
                const auto bounds = axes.map(0, 0, axes.inline_size(), axes.block_size(), slot);
                scene.flow_fragments.push_back({
                    static_cast<std::uint32_t>(slot_index()), static_cast<std::uint32_t>(i),
                    static_cast<std::uint32_t>(begin), static_cast<std::uint32_t>(scene.commands.size()),
                    bounds, result.used[i], axes.vertical()});
            }
            ++occupied;
            if (ended || (!options.continuous && flow::page_request(blocks, block, first, table_position))) {
                result.terminal = true;
                break;
            }
        }
        axes.column = 0;
        if (options.continuous) {
            scene.height = axes.height;
            if (!axes.vertical()) scene.height = std::max(scene.height, axes.top + bottom + axes.bottom);
            else if (bottom > axes.block_size()) {
                const auto extra = bottom - axes.block_size();
                scene.width += extra;
                if (axes.mode == WritingMode::VerticalRl) {
                    for (auto& c : scene.commands) flow::translate_flow_command(c, extra, 0.f);
                    for (auto& a : scene.anchors) a.bounds.x += extra;
                    for (auto& link : scene.links) link.bounds.x += extra;
                }
            }
            if (!body_id.empty() && bottom > 0) {
                auto expanded = axes;
                expanded.width = scene.width;
                scene.anchors.front().bounds = expanded.map(0, 0, axes.inline_size(), bottom, 0);
            }
            if (background >> 24)
                scene.commands.at(background_index).box = {0, 0, scene.width, scene.height};
        }
        if (occupied > 1 && axes.column_rule.size > 0) {
            const auto& rule = axes.column_rule;
            const auto peak = *std::max_element(result.used.begin(), result.used.end());
            const auto length = (axes.column_fill == ColumnFill::Auto || notes.pending()) ?
                axes.block_size() : peak;
            const auto step = axes.inline_size() + axes.column_gap;
            for (std::size_t i = 1; i < occupied; ++i) {
                const auto center = axes.reverse_columns ? axes.inline_size() - i * step + axes.column_gap / 2 :
                                                           i * step - axes.column_gap / 2;
                fill(axes.map(center - rule.size / 2, 0, rule.size, length, slot), rule.color);
            }
        }
        if (retired_commands + scene.commands.size() > detail::scene_command_limit)
            throw std::length_error("Flow scene command limit reached");
        return result;
    }

    std::optional<std::size_t> append_column(std::optional<std::size_t> delay,
                                             flow::ColumnPage& result, float& bottom) {
        platform.check_cancelled();
        float v = 0, gap = 0;
        // At a protected opening, reserve the necessary note lines first.
        // Once prose has started the remaining room returns to the notes.
        bool opening = !first && !table_position.started() && keep_edges.after(block);
        auto page = notes.start(opening || !deferred.empty(), column_limit);
        if (shortened() && page.height > column_limit) throw flow::ShortColumn{};
        auto waiting = deferred;
        flow::KeepRun keep;
        bool forced = false, occupied = page.height > 0, body_started = false;
        const auto slot = axes.height * slot_index();
        const auto side = requested_side(block, first, table_position);
        FloatBands bands(axes.inline_size());
        std::vector<FloatLine> slots;
        bool body_ink = false;
        while (!page.deferred && !waiting.empty()) {
            platform.check_cancelled();
            const auto index = waiting.front();
            const auto& b = blocks[index];
            // Leading floats inside the same paragraph share its top inset.
            // Once the prose has started on another sheet it has paid it.
            const bool opening = !first && b.pad_top && std::all_of(
                blocks.begin() + index + 1, blocks.begin() + block,
                [](const Block& row) { return row.figure && row.figure->in_paragraph; });
            if (!place_waiting(b, bands, opening ? b.pad_top : 0.f, slot, body_limit(page))) {
                if (!occupied && shortened()) throw flow::ShortColumn{};
                if (!occupied) throw std::length_error("Deferred figure cannot fit on a fresh page");
                break;
            }
            waiting.pop();
            body_ink = occupied = true;
        }
        if (!deferred.empty() && !opening)
            notes.share_after_floats(page, bands.clear(0, FloatSide::Both));
        // Never starve the first queued figure behind successive note calls.
        const bool held_by_notes = !deferred.empty() && !waiting.empty() &&
                                   waiting.front() == deferred.front();
        // A named opening belongs to the new text. Finish carried material
        // first so a note-only sheet cannot take the requested physical side.
        const bool carry_only = side != FragmentationPageSide::Any &&
                                (!deferred.empty() || !page.parts.empty());
        while (block < blocks.size() && !page.deferred && !held_by_notes && !carry_only) {
            platform.check_cancelled();
            const auto& b = blocks[block];
            if (!waiting.permits(b)) break;
            if (!options.continuous && occupied && (forced ||
                (!first && !table_position.started() && (b.force_before || b.column_before) &&
                 (body_started || deferred.empty())))) break;
            const bool linked = keep_edges.after(block);
            // An ordinary break before the whole run takes priority. If
            // chained headings start a page and cannot all fit, prefer
            // keeping the last subheading with its introduction.
            if (linked && !first && !table_position.started() && body_ink &&
                (!keep.pending || (b.heading && (!keep.cut || keep.last_heading)))) {
                keep.cut = save_cut(bands.clear(v, FloatSide::Both), waiting, page);
                keep.last_heading = keep.pending;
            }
            // An explicit blank line takes space, but it should not cause
            // a whole empty page when the next paragraph needs to split.
            const bool can_relax = !shortened() && ((keep.pending && !keep.cut && !keep.first_float) ||
                                  (!body_ink && page.parts.empty()));
            body_started = true;
            const auto start = !first && v > 0 ? v + std::max({0.f, gap, b.before}) : v;
            float top = bands.clear(start, b.clear);
            // Paint only committed spans. A legal keep cut may retain a
            // prefix, and a resumed fragment must not repeat the opening.
            const auto preceding = v;
            const bool begins = !first && !table_position.started();
            const auto frames = [&](float from, float to, bool opens, bool closes) {
                for (auto it = b.enclosures.rbegin(); it != b.enclosures.rend(); ++it) {
                    const auto& frame = *it;
                    const auto width = frame.margins.width(axes.inline_size());
                    const auto x = frame.margins.start;
                    const auto y = opens && !frame.first ? preceding : from;
                    if (opens && !frame.id.empty())
                        anchor(frame.id, axes.map(x, from, width, 0, slot));
                    if (opens && frame.top.size)
                        fill(axes.map(x, from, width, frame.top.size, slot), frame.top.color);
                    if (closes && frame.bottom.size)
                        fill(axes.map(x, to - frame.bottom.size, width, frame.bottom.size, slot), frame.bottom.color);
                    if (frame.left.size)
                        fill(axes.map(x, y, frame.left.size, to - y, slot), frame.left.color);
                    if (frame.right.size)
                        fill(axes.map(x + width - frame.right.size, y, frame.right.size, to - y, slot),
                             frame.right.color);
                    if (opens) from += frame.opening;
                    if (closes) to -= frame.closing;
                }
            };
            const auto paint_backgrounds = [&](float from, float to, bool opens, bool closes, bool with_block) {
                std::vector<std::pair<std::size_t, int>> emitted;
                for (int idx = static_cast<int>(b.enclosures.size()) - 1; idx >= 0; --idx) {
                    const auto& frame = b.enclosures[idx];
                    const auto width = frame.margins.width(axes.inline_size());
                    const auto x = frame.margins.start;
                    const auto y = opens && !frame.first ? preceding : from;
                    if (frame.background >> 24) {
                        const auto cmd_i = scene.commands.size();
                        fill(axes.map(x, y, width, to - y, slot), frame.background);
                        if (scene.commands.size() > cmd_i) emitted.emplace_back(cmd_i, idx);
                    }
                    if (opens) from += frame.opening;
                    if (closes) to -= frame.closing;
                }
                if (with_block && (b.background >> 24)) {
                    const auto cmd_i = scene.commands.size();
                    fill(axes.map(b.margins.start, from, b.margins.width(axes.inline_size()), to - from, slot),
                         b.background);
                    if (scene.commands.size() > cmd_i) emitted.emplace_back(cmd_i, -1);
                }
                return emitted;
            };
            const auto bg_boxes_at = [&](float from, float to, bool opens, bool closes,
                                         const std::vector<std::pair<std::size_t, int>>& emitted) {
                std::vector<std::pair<std::size_t, Box>> fixes;
                std::size_t cursor_i = 0;
                for (int idx = static_cast<int>(b.enclosures.size()) - 1; idx >= 0; --idx) {
                    const auto& frame = b.enclosures[idx];
                    const auto width = frame.margins.width(axes.inline_size());
                    const auto x = frame.margins.start;
                    const auto y = opens && !frame.first ? preceding : from;
                    if (cursor_i < emitted.size() && emitted[cursor_i].second == idx)
                        fixes.emplace_back(emitted[cursor_i++].first, axes.map(x, y, width, to - y, slot));
                    if (opens) from += frame.opening;
                    if (closes) to -= frame.closing;
                }
                if (cursor_i < emitted.size() && emitted[cursor_i].second == -1)
                    fixes.emplace_back(emitted[cursor_i].first,
                                       axes.map(b.margins.start, from, b.margins.width(axes.inline_size()),
                                                to - from, slot));
                return fixes;
            };
            float inner_top = top, closing = 0;
            for (const auto& frame : b.enclosures) {
                if (begins) inner_top += frame.opening;
                closing += frame.closing;
            }
            if (b.table) {
                const auto outer = bands.clear(top, FloatSide::Both);
                top = outer + (begins ? b.pad_top : 0.f);
                const auto remaining = body_limit(page) - top - b.pad_bottom;
                if (remaining <= 0 && occupied) break;
                auto part = table_for(b).page(table_position, remaining, !occupied, shortened(),
                                              axes, top, slot);
                if (!part.next.started()) break;
                if (b.avoid_inside && (occupied || shortened()) && !can_relax && !table_position.started() &&
                    part.next.row < b.table->rows.size()) {
                    reset_table_rows();
                    break;
                }
                if (scene.commands.size() + part.commands.size() > detail::scene_command_limit)
                    throw std::length_error("Flow scene command limit reached");
                shaped += part.work;
                if (shaped > 500000) throw std::length_error("Flow shaping limit reached");
                if (!table_position.started()) {
                    const auto bounds = axes.map(b.table->x, top, b.table->width, part.height, slot);
                    opening_targets(b, bounds);
                    anchor(b.id, bounds);
                }
                // One anchor per id, extended through the visible part of
                // a spanning cell. Later pages cannot mutate the first box.
                std::unordered_map<std::string_view, std::size_t> local;
                for (auto& [id, bounds] : part.anchors) {
                    if (const auto found = local.find(id); found != local.end()) {
                        auto& box = scene.anchors[found->second].bounds;
                        const auto x0 = std::min(box.x, bounds.x);
                        const auto y0 = std::min(box.y, bounds.y);
                        const auto x1 = std::max(box.x + box.width, bounds.x + bounds.width);
                        const auto y1 = std::max(box.y + box.height, bounds.y + bounds.height);
                        box = {x0, y0, x1 - x0, y1 - y0};
                    } else if (!anchors.contains(id)) {
                        local.emplace(id, scene.anchors.size());
                        anchor(id, bounds);
                    }
                }
                for (auto& cmd : part.commands) scene.commands.push_back(std::move(cmd));
                body_ink = occupied = true;
                const bool complete = part.next.row == b.table->rows.size();
                v = top + part.height + (complete ? b.pad_bottom : 0.f);
                frames(outer, v, begins, complete);
                table_position = part.next;
                if (table_position.row < b.table->rows.size()) {
                    keep.finish(false);
                    break;
                }
                table_position = {};
                reset_table_rows();
                gap = b.after;
            } else if (b.figure) {
                const auto parent = bands.clear(start, b.figure->parent_clear);
                top = parent + b.pad_top;
                const auto cost = first ? paragraph_start : shaped;
                bool more_caption = false;
                const bool blocked = delay == block || !waiting.empty();
                if (blocked ||
                    !place_figure(b, bands, top, slot, body_limit(page) - b.pad_bottom,
                                  b.pad_top + b.pad_bottom, &more_caption)) {
                    if (!occupied && shortened()) throw flow::ShortColumn{};
                    if (!occupied) throw std::length_error("Figure cannot be placed on a fresh page");
                    shaped = cost;
                    atoms.clear();
                    if (options.continuous || first || more_caption) break;
                    // The queue can only replay whole floats. If another
                    // float blocked measurement, check the caption before
                    // letting subsequent prose pass it.
                    if (blocked && (!b.child_blocks.empty() || !b.pieces.empty())) {
                        ParagraphScope scratch(*this);
                        prepare_figure_caption(b);
                        if (float_parts.size() > 1 || caption_parts.size() > 1) break;
                    }
                    if (!waiting.enqueue(b, block)) break;
                    if (b.figure->in_paragraph && parent <= body_limit(page)) {
                        v = parent;
                        gap = 0;
                    }
                } else {
                    if (begins && !delay && body_ink && keep.pending && !keep.cut && !keep.first_float &&
                        b.figure->side != FloatSide::None && !b.force_before && !b.force_after &&
                        !b.column_before && !b.column_after)
                        keep.first_float = block;
                    if (b.figure->side == FloatSide::None) {
                        top += b.pad_bottom;
                        frames(parent, top, begins, !more_caption);
                    }
                    if (b.figure->side == FloatSide::None || b.figure->in_paragraph) {
                        v = b.figure->in_paragraph ? parent : top;
                        gap = 0;
                    }
                    body_ink = occupied = true;
                    if (more_caption) {
                        keep.finish(false);
                        break;
                    }
                }
            } else if (b.writing_mode) {
                const auto outer = bands.clear(top, FloatSide::Both);
                const auto track = b.content.width(axes.inline_size());
                const auto outer_width = b.margins.width(axes.inline_size());
                const auto& prepared = mixed_layout(b);
                const auto& ortho = prepared.plan;
                const auto it = std::ranges::lower_bound(ortho.strips, first, {},
                                                        &flow::OrthogonalStrip::line_begin);
                if (it == ortho.strips.end() || it->line_begin != first)
                    throw std::logic_error("Invalid mixed writing-mode boundary");
                auto strip_i = static_cast<std::size_t>(it - ortho.strips.begin());
                float cursor_v = outer;
                bool emitted_any = false;
                bool completed = false;
                for (; strip_i < ortho.strips.size(); ++strip_i) {
                    const auto& st = ortho.strips[strip_i];
                    const bool is_first_strip = strip_i == 0;
                    const bool is_last_strip = strip_i + 1 == ortho.strips.size();
                    const float top_pad = is_first_strip ? b.pad_top : 0.f;
                    const float bot_pad = is_last_strip ? b.pad_bottom : 0.f;
                    const float strip_extent = st.parent_extent + top_pad + bot_pad;
                    if (cursor_v + strip_extent > body_limit(page) + 0.01f) {
                        if (occupied || emitted_any || shortened()) {
                            if (!occupied && !emitted_any && shortened()) throw flow::ShortColumn{};
                            break;
                        }
                        throw std::length_error("Orthogonal block exceeds page");
                    }
                    if (scene.commands.size() + st.commands.size() > detail::scene_command_limit)
                        throw std::length_error("Flow scene command limit reached");
                    if (!emitted_any) {
                        if (!first) paragraph_start = shaped;
                        shaped = paragraph_start + prepared.cost;
                        if (shaped > 500000) throw std::length_error("Flow shaping limit reached");
                    }
                    const auto border_box = axes.map(b.margins.start, cursor_v, outer_width, strip_extent, slot);
                    const auto content_box = axes.map(b.content.start, cursor_v + top_pad, track,
                                                      st.parent_extent, slot);
                    if (is_first_strip) {
                        opening_targets(b, border_box);
                        anchor(b.id, border_box);
                    }
                    for (const auto& [aid, local] : st.anchors) {
                        auto abox = local;
                        abox.x += content_box.x;
                        abox.y += content_box.y;
                        anchor(aid, abox);
                    }
                    paint_backgrounds(cursor_v, cursor_v + strip_extent, is_first_strip, is_last_strip, true);
                    if (is_first_strip && b.top_rule.size > 0)
                        fill(axes.map(b.margins.start, cursor_v, outer_width, b.top_rule.size, slot),
                             b.top_rule.color);
                    if (b.inline_start_rule.size > 0)
                        fill(axes.map(b.margins.start, cursor_v, b.inline_start_rule.size, strip_extent, slot),
                             b.inline_start_rule.color);
                    if (b.inline_end_rule.size > 0)
                        fill(axes.map(axes.inline_size() - b.margins.end - b.inline_end_rule.size,
                                      cursor_v, b.inline_end_rule.size, strip_extent, slot),
                             b.inline_end_rule.color);
                    if (is_last_strip && b.bottom_rule.size > 0)
                        fill(axes.map(b.margins.start, cursor_v + strip_extent - b.bottom_rule.size,
                                      outer_width, b.bottom_rule.size, slot), b.bottom_rule.color);
                    for (auto cmd : st.commands) {
                        flow::translate_flow_command(cmd, content_box.x, content_box.y);
                        scene.commands.push_back(std::move(cmd));
                    }
                    frames(cursor_v, cursor_v + strip_extent, is_first_strip, is_last_strip);
                    cursor_v += strip_extent;
                    v = cursor_v;
                    body_ink = occupied = emitted_any = true;
                    if (is_last_strip) {
                        completed = true;
                        first = 0;
                    } else {
                        first = st.line_end;
                    }
                }
                if (!completed) {
                    if (emitted_any) keep.finish(false);
                    break;
                }
                gap = b.after;
            } else {
                const auto outer_width = b.margins.width(axes.inline_size());
                const auto content_top = top + (first ? 0.f : b.pad_top);
                const auto paint_sides = [&](float from, float to, bool ends) {
                    frames(from, to, begins && from == top, ends);
                    if (from == top) from = inner_top;
                    if (ends) to -= closing;
                    const auto& left = b.inline_start_rule;
                    const auto& right = b.inline_end_rule;
                    if (left.size > 0)
                        fill(axes.map(b.margins.start, from, left.size, to - from, slot), left.color);
                    if (right.size > 0)
                        fill(axes.map(axes.inline_size() - b.margins.end - right.size,
                                      from, right.size, to - from, slot), right.color);
                };
                // Every text line is at least the block strut high. Defer
                // shaping only when an actual line is guaranteed. An empty
                // anchor or collapsed whitespace can still fit at the edge.
                if (occupied && !first && content_top + b.leading > body_limit(page) &&
                    std::ranges::any_of(b.pieces, [&](const auto& piece) {
                        return piece.newline || piece.image || piece.math ||
                            std::ranges::any_of(piece.base, [&](const Span& s) {
                                return !whitespace(content(s));
                            });
                    })) break;
                const auto cost = first ? paragraph_start : shaped;
                flow::NotePage suffix;
                const bool splittable = linked && !b.avoid_inside;
                const auto begin = fit_lines(b, bands, content_top, !occupied && !shortened(), slots, page,
                                             !waiting.empty(), splittable ? &suffix : nullptr, can_relax);
                if (!atoms.empty()) {
                    if (slots.empty()) {
                        if (!first) {
                            atoms.clear();
                            measures.clear();
                            shaped = cost;
                        }
                        break;
                    }
                    if (!first && !b.opening_ids.empty())
                        opening_targets(b, axes.map(b.margins.start, content_top, outer_width, 0, slot));
                    const bool finishes = begin + slots.size() == lines.size();
                    const float frag_end = slots.back().y + lines[begin + slots.size() - 1].extent +
                                           (finishes ? b.pad_bottom : 0.f);
                    const auto bg_emitted = paint_backgrounds(top, frag_end, begins, finishes, true);
                    const auto start_anchor = scene.anchors.size();
                    if (!first) {
                        const auto h = slots.back().y + lines[begin + slots.size() - 1].extent - content_top;
                        const auto bounds = axes.map(b.margins.start, content_top, outer_width, h, slot);
                        anchor(b.id, bounds);
                        anchor(b.footnote_id, bounds, &b.footnote_text);
                        fill(axes.map(b.margins.start, inner_top, outer_width, b.top_rule.size, slot), b.top_rule.color);
                    }
                    const auto end_anchor = scene.anchors.size();
                    const auto ink_begin = scene.commands.size();
                    auto side_top = top;
                    for (std::size_t k = 0; k < slots.size(); ++k) {
                        if (k % 128 == 0) platform.check_cancelled();
                        if (splittable && finishes &&
                            k >= b.orphans && slots.size() - k == b.widows &&
                            scene.commands.size() > ink_begin) {
                            // A shorter, legal tail beats moving a whole
                            // paragraph. Keep only the surviving note calls.
                            // Commit the portion of the side rules that
                            // would survive rollback to this legal cut.
                            paint_sides(side_top, v, false);
                            side_top = v;
                            keep.cut = save_cut(bands.clear(v, FloatSide::Both), waiting, suffix);
                            keep.last_heading = false;
                            keep.cut->start_anchor = start_anchor;
                            keep.cut->end_anchor = end_anchor;
                            keep.cut->fragment = axes.map(b.margins.start, content_top, outer_width,
                                                          v - content_top, slot);
                            if (!bg_emitted.empty())
                                keep.cut->background_fixes = bg_boxes_at(top, v, begins, false, bg_emitted);
                        }
                        const auto& line = lines[begin + k];
                        result.line(line.extent);
                        paint_line(b, line, slots[k], slot);
                        v = slots[k].y + line.extent;
                    }
                    occupied = true;
                    const bool has_ink = scene.commands.size() > ink_begin;
                    body_ink |= has_ink;
                    if (begin + slots.size() < lines.size()) {
                        paint_sides(side_top, v, false);
                        // A leading line break consumes space without
                        // satisfying the preceding heading's keep.
                        if (has_ink) keep.finish(false);
                        break;
                    }
                    paint_sides(side_top, v + b.pad_bottom, true);
                    v += b.pad_bottom;
                    fill(axes.map(b.margins.start, v - closing - b.bottom_rule.size, outer_width,
                                  b.bottom_rule.size, slot), b.bottom_rule.color);
                } else {
                    const auto end = content_top + b.empty_height + b.pad_bottom;
                    if (end > body_limit(page) && occupied) break;
                    if (end > column_limit && shortened()) throw flow::ShortColumn{};
                    if (end > page_limit()) throw std::length_error("Empty block exceeds page");
                    const auto bounds = axes.map(b.margins.start, top, outer_width, end - top, slot);
                    opening_targets(b, bounds);
                    anchor(b.id, bounds);
                    paint_backgrounds(top, end, true, true, true);
                    paint_sides(top, end, true);
                    fill(axes.map(b.margins.start, inner_top, outer_width, b.top_rule.size, slot), b.top_rule.color);
                    fill(axes.map(b.margins.start, end - closing - b.bottom_rule.size, outer_width,
                                  b.bottom_rule.size, slot), b.bottom_rule.color);
                    v = end;
                    occupied |= v > 0;
                }
                gap = b.after;
            }
            keep.finish(linked);
            if (opening && !linked) {
                notes.share_after_floats(page, bands.clear(v, FloatSide::Both));
                opening = false;
            }
            forced = b.force_after || b.column_after ||
                     (b.table && (b.table->rows.back().force_after || b.table->rows.back().column_after));
            ++block;
            reflow.reset();
            frozen.reset();
            chosen.clear();
            atoms.clear();
            measures.clear();
            first = 0;
        }
        if (keep.pending && keep.cut) {
            v = apply_cut(std::move(*keep.cut), waiting, page);
        } else if (keep.pending && keep.first_float && block < blocks.size() &&
                   !blocks[block].table && !blocks[block].figure &&
                   blocks[block].clear == FloatSide::None && !blocks[block].force_after) {
            return keep.first_float;
        } else {
            v = bands.clear(v, FloatSide::Both);
        }
        if (shortened() && (!occupied || (keep.pending && !keep.cut))) throw flow::ShortColumn{};
        notes.paint(page, v, scene, axes, slot, [&](const auto& id, Box box, const auto* text) {
            anchor(id, box, text);
        });
        ended = block == blocks.size() && waiting.empty() && !notes.continues(page);
        if (ended)
            for (const auto& id : keep_edges.trailing_ids)
                anchor(id, axes.map(0, v, axes.inline_size(), 0, slot));
        result.used[axes.column] = static_cast<float>(v + page.height);
        bottom = v;
        if (waiting.empty()) reflow.reset();
        notes.stage(std::move(page));
        deferred = std::move(waiting);
        return {};
    }
};

FlowCursor::FlowCursor(const std::string& source, const std::string& path, float w, float h,
                       Platform& platform, FlowFontResolver resolve, FlowOptions options,
                       const std::string& css, const std::string& language)
    : impl_(std::make_unique<Impl>(w, h, platform, std::move(resolve), options)) {
    impl_->input.text(source);
    impl_->input.text(path);
    impl_->input.text(css);
    impl_->input.number(platform.device_scale());
    detail::with_flow_document(source, path, w, h, platform, css, language,
        options.stage_ready, [&](const auto& root, Scene&& scene, const auto& lang) {
            auto model = flow::read_model(root, scene, platform, path, options, w, h);
            detail::collect_reading_order(root, scene, platform, path);
            impl_->initialize(std::move(model), std::move(scene), lang);
        });
}
FlowCursor::~FlowCursor() = default;
FlowCursor::FlowCursor(FlowCursor&&) noexcept = default;
FlowCursor& FlowCursor::operator=(FlowCursor&&) noexcept = default;
WritingMode FlowCursor::writing_mode() const { return impl_->axes.mode; }
FlowColumnLayout FlowCursor::columns() const {
    const auto& axes = impl_->axes;
    return {axes.columns, axes.inline_size(), axes.column_gap, axes.column_fill, axes.reverse_columns};
}
const Scene& FlowCursor::scene() const { return impl_->scene; }
bool FlowCursor::done() const { return impl_->ended; }
std::size_t FlowCursor::pages_emitted() const { return impl_->pages; }
bool FlowCursor::next() { return impl_->next(); }
std::vector<std::uint8_t> FlowCursor::checkpoint(std::string_view revision) const {
    const auto& cursor = *impl_;
    if (!cursor.pages || cursor.ended || cursor.options.continuous)
        throw std::logic_error("Flow checkpoint needs a non-final page");
    detail::CheckpointWriter writer;
    writer.word(Impl::magic);
    writer.wide(cursor.identity(revision));
    writer.word(cursor.pages);
    writer.word(cursor.block);
    writer.word(cursor.first);
    writer.word(cursor.first ? cursor.paragraph_start : cursor.shaped);
    writer.word(cursor.first ? cursor.measures.size() : 0);
    if (cursor.first) for (float width : cursor.measures) writer.number(width);
    writer.word(cursor.table_position.row);
    writer.word(cursor.table_position.part);
    writer.number(cursor.table_position.opening);
    cursor.notes.save(writer);
    if (cursor.has_floats) cursor.deferred.save(writer, cursor.frozen);
    const auto prefix = serialize_scene(cursor.scene);
    writer.data.insert(writer.data.end(), prefix.begin(), prefix.end());
    writer.wide(detail::checksum(writer.data));
    return std::move(writer.data);
}

void FlowCursor::restore(std::span<const std::uint8_t> bytes, std::string_view revision) {
    auto& cursor = *impl_;
    if (cursor.pages || cursor.options.continuous)
        throw std::logic_error("Restore needs a new paginated flow cursor");
    cursor.platform.check_cancelled();
    if (bytes.size() < 52 || bytes.size() > 256U * 1024U * 1024U + 64 + 4 * Impl::max_measures +
        8 * flow::NotePager::max_parts + 8 * DeferredFloats::frozen_limit + 4 * DeferredFloats::capacity + 8)
        throw std::invalid_argument("Invalid flow checkpoint size");
    detail::CheckpointReader reader{bytes.first(bytes.size() - 8)};
    if (reader.word() != Impl::magic || reader.wide() != cursor.identity(revision) ||
        detail::CheckpointReader{bytes.last(8)}.wide() != detail::checksum(bytes.first(bytes.size() - 8)))
        throw std::invalid_argument("Corrupt or incompatible flow checkpoint");
    const auto pages = reader.word(), block = reader.word(), first = reader.word();
    const auto shaped = reader.word();
    const auto count = reader.word();
    if (count > Impl::max_measures || (count && !first))
        throw std::invalid_argument("Invalid checkpoint line widths");
    std::vector<float> measures;
    for (std::size_t i = 0; i < count; ++i) {
        const auto width = reader.number();
        if (!(width > 0 && width <= (cursor.axes.vertical() ? cursor.axes.height : cursor.axes.width)))
            throw std::invalid_argument("Invalid checkpoint measure");
        measures.push_back(width);
    }
    const flow::TablePosition position{reader.word(), reader.word(), reader.number()};
    if (!(position.opening >= 0 && position.opening <= cursor.axes.block_size()) ||
        (position.opening && !position.part))
        throw std::invalid_argument("Invalid opening table height");
    if (position.started() && (first || block >= cursor.blocks.size() || !cursor.blocks[block].table))
        throw std::invalid_argument("Invalid table block checkpoint");
    auto pending = cursor.notes.read(reader);
    DeferredFloats waiting;
    auto frozen = cursor.has_floats ? waiting.read(reader, cursor.blocks, block, first, position.started())
                                    : DeferredFloats::Frozen{};
    auto prefix = deserialize_scene(reader.data);
    if (pages == 0 || pages > 65535 || block > cursor.blocks.size() || shaped > 500000 ||
        (block == cursor.blocks.size() && ((pending.empty() && waiting.empty()) || first)))
        throw std::invalid_argument("Invalid flow checkpoint boundary");
    const auto opening = cursor.requested_side(0, 0, {});
    const auto next_side = waiting.empty() && pending.empty()
        ? cursor.requested_side(block, first, position) : FragmentationPageSide::Any;
    auto prefix_report = flow::validate_checkpoint_prefix(prefix, {
        cursor.scene, cursor.axes, pages, opening, next_side,
        cursor.nodes, cursor.hidden_nodes, cursor.header_nodes,
        cursor.marker_texts, cursor.image_sources, Impl::max_link_bytes
    });
    auto& consumed = prefix_report.consumed;
    auto& anchors = prefix_report.anchors;
    const auto link_bytes = prefix_report.link_bytes;
    cursor.shaped = shaped;
    cursor.measures = std::move(measures);
    cursor.frozen = std::move(frozen);
    try {
        cursor.platform.check_cancelled();
        cursor.validate_tables(block, position, consumed);
        const flow::OrthogonalPlan* ortho_resume = nullptr;
        if (first) {
            if (cursor.blocks[block].table) throw std::invalid_argument("Table has paragraph checkpoint");
            const auto& paragraph = cursor.blocks[block];
            if (paragraph.figure) {
                if ((paragraph.child_blocks.empty() && paragraph.pieces.empty()) ||
                    !cursor.measures.empty() || cursor.frozen || !waiting.empty())
                    throw std::invalid_argument("Interrupted atomic figure");
                cursor.prepare_figure_caption(paragraph);
                if (paragraph.child_blocks.empty()) cursor.caption_at(first);
                else if (first >= cursor.float_parts.size())
                    throw std::invalid_argument("Invalid float continuation");
            } else if (paragraph.writing_mode) {
                const auto& prepared = cursor.mixed_layout(paragraph);
                ortho_resume = &prepared.plan;
                cursor.paragraph_start = shaped;
                cursor.shaped += prepared.cost;
                if (cursor.shaped > 500000) throw std::length_error("Flow shaping limit reached");
                const bool valid_boundary = std::ranges::any_of(ortho_resume->strips,
                    [&](const auto& st) { return st.line_begin == first && first > 0; });
                if (!valid_boundary) throw std::invalid_argument("Invalid orthogonal continuation");
            } else {
                const float width = paragraph.content.width(cursor.axes.inline_size());
                if (std::ranges::any_of(cursor.measures, [&](float w) { return w > width; }))
                    throw std::invalid_argument("Flow measure exceeds paragraph width");
                cursor.prepare(paragraph, width, nullptr, !waiting.empty());
                if (first >= cursor.atoms.size() || !cursor.atoms[first - 1].line_end)
                    throw std::invalid_argument("Invalid interrupted line");
                if (cursor.frozen && (cursor.frozen->size() >= cursor.lines.size() ||
                    cursor.lines[cursor.frozen->size()].begin > first))
                    throw std::invalid_argument("Invalid frozen paragraph prefix");
            }
        }
        if (cursor.has_floats || (first && cursor.blocks[block].figure)) {
            flow::BodyCoverage coverage;
            if (first && cursor.blocks[block].figure && !cursor.blocks[block].figure->caption_before)
                for (const auto& img : cursor.blocks[block].figure->images) ++coverage.images[img.path];
            if (first && cursor.blocks[block].figure && !cursor.blocks[block].child_blocks.empty()) {
                for (std::size_t i = 0; i < first; ++i) {
                    for (const auto& child : cursor.float_parts[i].children) {
                        if (!child.images.empty())
                            for (const auto& img : child.block->figure->images) ++coverage.images[img.path];
                        for (const auto& line : child.lines)
                            for (const auto& cmd : line.commands) coverage.add(cmd);
                    }
                }
            } else if (ortho_resume) {
                for (const auto& st : ortho_resume->strips) {
                    if (st.line_end > first) break;
                    for (const auto& cmd : st.commands) coverage.add(cmd);
                }
            } else {
                for (std::size_t i = 0; i < first; ++i) {
                    const auto& a = cursor.atoms[i];
                    if (a.newline || (a.line_end && a.space)) continue;
                    for (const auto& cell : a.base.cells) {
                        if (cell.hidden) continue;
                        if (cell.math) for (const auto& command : cell.math->commands) coverage.add(command);
                        else coverage.add(cell.command);
                    }
                    for (const auto& cell : a.annotation.cells) if (!cell.hidden) coverage.add(cell.command);
                }
            }
            coverage.verify(cursor.blocks, block, waiting, prefix, cursor.nodes, consumed, cursor.platform);
        } else if (ortho_resume) {
            const Command* expected = nullptr;
            for (const auto& st : ortho_resume->strips) {
                if (st.line_end > first) break;
                for (const auto& cmd : st.commands)
                    if (cmd.text_node && !whitespace(cmd.text)) expected = &cmd;
            }
            auto tail = prefix.commands.rbegin();
            while (tail != prefix.commands.rend() &&
                   (!tail->text_node || cursor.notes.owns(tail->text_node) || whitespace(tail->text)))
                ++tail;
            if (expected) {
                if (tail == prefix.commands.rend() ||
                    tail->text_node != expected->text_node || tail->source_end != expected->source_end)
                    throw std::invalid_argument("Invalid orthogonal continuation");
            } else if (!cursor.follows(prefix, block, 0)) {
                throw std::invalid_argument("Invalid orthogonal continuation");
            }
        } else if (!position.started() && !cursor.follows(prefix, block, first))
            throw std::invalid_argument("Invalid paragraph continuation");
        cursor.notes.restore(std::move(pending), prefix, consumed, cursor.nodes);
    } catch (...) {
        cursor.mixed.reset();
        cursor.shaped = cursor.paragraph_start = cursor.first = 0;
        cursor.scene.commands.clear();
        cursor.table.reset();
        cursor.measures.clear();
        cursor.reflow.reset();
        cursor.frozen.reset();
        cursor.chosen.clear();
        cursor.atoms.clear();
        throw;
    }
    cursor.deferred = std::move(waiting);
    cursor.block = block;
    cursor.table_position = position;
    cursor.first = first;
    cursor.pages = pages;
    cursor.anchors = std::move(anchors);
    cursor.scene.commands = std::move(prefix.commands);
    cursor.scene.math = std::move(prefix.math);
    cursor.scene.anchors = std::move(prefix.anchors);
    cursor.scene.links = std::move(prefix.links);
    cursor.link_bytes = link_bytes;
    cursor.scene.fragmentation_breaks = std::move(prefix.fragmentation_breaks);
    cursor.scene.flow_fragments = std::move(prefix.flow_fragments);
    cursor.scene.height = prefix.height;
}

FlowPageStream::FlowPageStream(FlowCursor cursor) : cursor_(std::move(cursor)) {
    if (!cursor_.impl_ || cursor_.impl_->pages || cursor_.impl_->options.continuous)
        throw std::invalid_argument("FlowPageStream requires a fresh paginated cursor");
    cursor_.impl_->streaming = true;
}

const Scene& FlowPageStream::page() const {
    if (!pages_emitted()) throw std::logic_error("No committed Flow page");
    return cursor_.scene();
}

bool FlowPageStream::next() {
    if (done()) return false;
    if (!pages_emitted()) return cursor_.next();
    auto& c = *cursor_.impl_;
    auto& scene = c.scene;
    // Hold the previous slot until the next transaction commits. The model
    // borrows text and font storage, so leave chapter data in place.
    Scene previous;
    auto opening = scene.fragmentation_breaks.back();
    opening.y = 0;
    previous.fragmentation_breaks.push_back(opening);
    const auto exchange = [&]() noexcept {
        previous.commands.swap(scene.commands);
        previous.flow_fragments.swap(scene.flow_fragments);
        previous.fragmentation_breaks.swap(scene.fragmentation_breaks);
        previous.anchors.swap(scene.anchors);
        previous.links.swap(scene.links);
        previous.math.swap(scene.math);
    };
    exchange();
    c.retired_commands += previous.commands.size();
    c.retired_links += previous.links.size();
    try {
        return cursor_.next();
    } catch (...) {
        c.retired_commands -= previous.commands.size();
        c.retired_links -= previous.links.size();
        exchange();
        throw;
    }
}

Scene FlowCursor::take_prefix() && {
    if (!impl_ || !impl_->pages) throw std::logic_error("No confirmed Flow prefix");
    auto owner = std::move(impl_);
    return std::move(owner->scene);
}

Scene FlowCursor::finish() {
    while (next()) {}
    return std::move(impl_->scene);
}

} // namespace bookcore::html
