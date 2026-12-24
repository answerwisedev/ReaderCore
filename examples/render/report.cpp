#include "fixed.h"
#include "report.h"
#include "../../book-core/tests/scene_words.h"
#include "book/core/epub_overlay_index.h"
#include "book/core/html_scene_cache.h"
#include "book/core/html_math.h"
#include "book/core/html_reading.h"

#include <algorithm>
#include <fstream>
#include <iomanip>
#include <limits>
#include <span>
#include <stdexcept>
#include <streambuf>
#include <string_view>
#include <type_traits>
#include <unordered_map>

namespace reader_render {
namespace {
using namespace bookcore::html;
void string(std::ostream& out, std::string_view s) {
    constexpr char hex[] = "0123456789abcdef";
    out << '"';
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') out << '\\' << c;
        else if (c < 32) out << "\\u00" << hex[c / 16] << hex[c % 16];
        else out << c;
    }
    out << '"';
}

void box(std::ostream& out, const Box& b) {
    out << R"("x":)" << b.x << R"(,"y":)" << b.y << R"(,"width":)" << b.width
        << R"(,"height":)" << b.height;
}

const char* side_name(FragmentationPageSide side) {
    switch (side) {
    case FragmentationPageSide::Any: return "any";
    case FragmentationPageSide::Left: return "left";
    case FragmentationPageSide::Right: return "right";
    case FragmentationPageSide::Recto: return "recto";
    case FragmentationPageSide::Verso: return "verso";
    }
    throw std::logic_error("Unknown page side");
}

const char* fill_name(ColumnFill fill) {
    switch (fill) {
    case ColumnFill::Auto: return "auto";
    case ColumnFill::Balance: return "balance";
    case ColumnFill::BalanceAll: return "balance-all";
    }
    throw std::logic_error("Unknown column fill");
}

const char* axis_name(TextAxis axis) {
    switch (axis) {
    case TextAxis::Horizontal: return "horizontal";
    case TextAxis::VerticalUpright: return "upright";
    case TextAxis::VerticalSideways: return "sideways";
    case TextAxis::VerticalCombined: return "combined";
    case TextAxis::MathStretch: return "math-stretch";
    }
    throw std::logic_error("Unknown text axis");
}

template<class T, class Write>
void array(std::ostream& out, const T& items, Write write) {
    out << '[';
    bool first = true;
    for (const auto& item : items) {
        if (!first) out << ',';
        first = false;
        write(item);
    }
    out << ']';
}

// Borrow the exact document rendered in this run, which may be a fallback.
// Keep the first box for an ID, just as SceneInteractionIndex does.
struct NavigationDocument {
    std::size_t spine;
    std::string_view resource;
    std::unordered_map<std::string_view, Box> anchors;

    NavigationDocument(std::size_t number, std::string_view href, const Scene& scene)
        : spine(number), resource(href) {
        anchors.reserve(scene.anchors.size());
        for (const auto& a : scene.anchors) anchors.try_emplace(a.id, a.bounds);
    }
};

void write_navigation(std::ostream& out, const bookcore::epub::Publication& book,
                      std::span<const NavigationDocument> documents) {
    using namespace bookcore::epub;
    const NavigationIndex index(book);
    // A small document can repeat a link to a resource that itself occurs
    // thousands of times in the spine. Bound the expanded report.
    std::size_t remaining = 1'000'000;
    const auto label = [&](const auto& value) { string(out, value); };
    const auto list = [&](auto&& self, const std::vector<NavigationNode>& nodes) -> void {
        array(out, nodes, [&](const NavigationNode& node) {
            out << R"({"title":)"; string(out, node.title);
            out << R"(,"types":)"; array(out, node.types, label);
            out << R"(,"roles":)"; array(out, node.roles, label);
            const auto& target = node.target;
            out << R"(,"resource":)";
            if (target) string(out, target->resource); else out << "null";
            out << R"(,"fragment":)";
            if (target) string(out, target->fragment); else out << "null";
            const auto spines = target ? index.spine_indices(*target) : std::span<const std::size_t>{};
            if (spines.size() > remaining) throw std::length_error("Navigation report exceeds spine match budget");
            remaining -= spines.size();
            out << R"(,"spines":)";
            array(out, spines, [&](std::size_t i) { out << i + 1; });
            out << R"(,"matches":[)";
            bool first = true;
            for (const auto& doc : documents) {
                if (!target || doc.resource != target->resource) continue;
                if (!first) out << ',';
                first = false;
                out << R"({"spine":)" << doc.spine << R"(,"status":)";
                const auto found = doc.anchors.find(target->fragment);
                const bool start = target->fragment.empty();
                const bool hit = !start && found != doc.anchors.end();
                string(out, start ? "start" : hit ? "anchor" : "missing");
                out << R"(,"box":)";
                if (hit) { out << '{'; box(out, found->second); out << '}'; }
                else out << "null";
                out << '}';
            }
            out << R"(],"children":)"; self(self, node.children);
            out << '}';
        });
    };
    out << R"(,"navigation":{"toc":)"; list(list, book.table_of_contents);
    out << R"(,"landmarks":)"; list(list, book.landmarks);
    out << R"(,"pageList":)"; list(list, book.page_list);
    out << '}';
}

// Limit the actual encoded bytes including escapes and all projected boxes.
// Forward each write so long chapters need no second copy of the report.
class ReadingBuffer final : public std::streambuf {
public:
    explicit ReadingBuffer(std::ostream& out) : destination_(out.rdbuf()) {}
private:
    std::streambuf* destination_;
    std::streamsize remaining_ = 64 * 1024 * 1024;
    void charge(std::streamsize n) {
        if (n > remaining_) throw std::length_error("Reading order report exceeds 64 MiB");
        remaining_ -= n;
    }
    std::streamsize xsputn(const char* p, std::streamsize n) override {
        charge(n);
        return destination_->sputn(p, n);
    }
    int_type overflow(int_type c) override {
        if (traits_type::eq_int_type(c, traits_type::eof())) return traits_type::not_eof(c);
        charge(1);
        return destination_->sputc(traits_type::to_char_type(c));
    }
};

Box intersect(Box a, Box b) {
    const float x = std::max(a.x, b.x), y = std::max(a.y, b.y);
    return {x, y, std::max(0.f, std::min(a.x + a.width, b.x + b.width) - x),
                  std::max(0.f, std::min(a.y + a.height, b.y + b.height) - y)};
}

// The CLI paints scroll regions at offset zero. A physical page can contain
// several disjoint source bands and a spread can repeat a table header.
template<class Placement>
struct ReadingProjection {
    const Scene& scene;
    const Placement& placement;
    std::size_t budget = 8'000'000;

    // Also bound work on clipped boxes that produce no report bytes.
    void charge(std::size_t count = 1) {
        if (count > budget) throw std::length_error("Reading order projection budget exceeded");
        budget -= count;
    }

    void project(const std::vector<TextGeometry>& geometry, const auto& emit) {
        for (const auto& g : geometry) {
            auto b = g.bounds;
            for (auto id = g.scroll_region; id;) {
                charge();
                const auto& scroll = scene.horizontal_scroll_regions.at(id - 1);
                b = intersect(b, scroll.viewport);
                id = scroll.parent;
            }
            if constexpr (std::is_same_v<Placement, PageComposition>) {
                for (const auto& f : placement.fragments) {
                    charge();
                    if (f.source_scene) continue;
                    auto visible = intersect(b, f.source);
                    if (!(visible.width > 0 && visible.height > 0)) continue;
                    visible.x += f.destination.x - f.source.x;
                    visible.y += f.destination.y - f.source.y;
                    visible = intersect(intersect(visible, f.destination), placement.content_clip);
                    if (visible.width > 0 && visible.height > 0) emit(visible);
                }
            } else if (const auto screen = placement.project(b)) emit(*screen);
        }
    }
};

void range(std::ostream& out, TextRange r) {
    out << R"("start":[)" << r.start.node << ',' << r.start.offset
        << R"(],"end":[)" << r.end.node << ',' << r.end.offset << ']';
}

void write_ranges(std::ostream& out, const std::vector<TextRange>& ranges) {
    out << R"(,"ranges":)";
    array(out, ranges, [&](auto r) { out << '{'; range(out, r); out << '}'; });
}

void write_speech(std::ostream& out, const Options& opt, const Scene& scene, auto& projection) {
    out << R"(,"readingOrder":)";
    if (!scene.reading_order) {
        out << "null";
        return;
    }
    const ReadingIndex index(scene);
    const ReadingOptions options{opt.read_footnotes, opt.read_ruby};
    out << R"({"includeNotes":)" << options.include_notes << R"(,"includeRuby":)" << options.include_ruby
        << R"(,"nodes":)";
    std::uint32_t number = 0;
    array(out, scene.reading_order->nodes, [&](const ReadingNode& node) {
        out << R"({"node":)" << ++number << R"(,"parent":)" << node.parent << R"(,"level":)" << node.level;
        out << R"(,"role":)"; string(out, reading_role_name(node.role));
        out << R"(,"block":)" << node.block << R"(,"spaceBefore":)" << node.space_before;
        out << R"(,"id":)"; string(out, node.id);
        out << R"(,"language":)"; string(out, node.language);
        out << R"(,"label":)"; string(out, node.label);
        out << R"(,"href":)"; string(out, node.href);
        out << ','; range(out, node.source); out << '}';
    });
    out << R"(,"speech":)";
    array(out, index.sequence(options), [&](const ReadingStep& step) {
        out << R"({"node":)" << step.node << R"(,"text":)"; string(out, step.text);
        out << R"(,"separator":)"; string(out, step.separator);
        write_ranges(out, index.ranges(step.node));
        out << R"(,"highlights":[)";
        bool first = true;
        projection.project(index.highlights(step.node), [&](Box b) {
            if (!first) out << ',';
            first = false;
            out << '{'; box(out, b); out << '}';
        });
        out << "]}";
    });
    out << '}';
}

void write_overlay(std::ostream& out, const bookcore::epub::MediaOverlay& overlay,
                   std::string_view chapter, const Scene& scene, auto& projection) {
    using namespace bookcore::epub;
    std::optional<OverlayTextIndex> index;
    if (scene.reading_order) index.emplace(overlay, chapter, scene);
    const OverlayTimeline timeline(overlay);
    const auto steps = timeline.steps();
    if (steps.size() != overlay.cues.size()) throw std::logic_error("Incomplete overlay timeline");
    const auto time = [&](std::optional<MediaTime> value) {
        if (value) out << value->count(); else out << "null";
    };
    const auto target = [&](const auto& item, const NavigationTarget* text) {
        out << R"({"id":)"; string(out, item.id);
        out << R"(,"types":)"; array(out, item.types, [&](const auto& t) { string(out, t); });
        out << R"(,"resource":)";
        if (text) string(out, text->resource); else out << "null";
        out << R"(,"fragment":)";
        if (text) string(out, text->fragment); else out << "null";
    };
    out << R"({"href":)"; string(out, overlay.href);
    out << R"(,"durationUs":)"; time(timeline.duration());
    out << R"(,"groups":)";
    array(out, overlay.groups, [&](const OverlayGroup& group) {
        target(group, group.text ? &*group.text : nullptr);
        out << R"(,"parent":)";
        if (group.parent) out << *group.parent; else out << "null";
        out << R"(,"first":)" << group.first << R"(,"last":)" << group.last << '}';
    });
    // Different clips may address the same phrase or even the whole book
    // chapter. Keep SMIL order while projecting a target only once per view.
    struct Location {
        std::vector<TextRange> ranges;
        std::vector<Box> highlights;
    };
    std::unordered_map<std::uint32_t, Location> locations;
    std::size_t remaining = 1'000'000;
    const auto reserve = [&](std::size_t n) {
        if (n > remaining) throw std::length_error("Media overlay geometry budget exceeded");
        remaining -= n;
    };
    std::size_t number = 0;
    out << R"(,"cues":)";
    array(out, overlay.cues, [&](const OverlayCue& cue) {
        const auto i = number++;
        target(cue, &cue.text);
        out << R"(,"startUs":)"; time(steps[i].start);
        out << R"(,"durationUs":)"; time(steps[i].duration);
        out << R"(,"group":)" << cue.group << R"(,"audio":)";
        if (const auto& audio = cue.audio) {
            out << R"({"resource":)"; string(out, audio->resource);
            out << R"(,"beginUs":)" << audio->begin.count() << R"(,"endUs":)"; time(audio->end);
            out << '}';
        } else out << "null";
        const auto node = index ? index->node(i) : std::nullopt;
        out << R"(,"node":)";
        if (!node) {
            out << R"(null,"ranges":[],"highlights":[]})";
            return;
        }
        out << *node;
        const auto [it, fresh] = locations.try_emplace(*node);
        auto& location = it->second;
        if (fresh) {
            projection.charge(index->target_size(i));
            location.ranges = index->ranges(i);
            reserve(location.ranges.size());
            projection.project(index->highlights(i), [&](Box b) {
                reserve(1);
                location.highlights.push_back(b);
            });
        }
        write_ranges(out, location.ranges);
        out << R"(,"highlights":)";
        array(out, location.highlights, [&](Box b) { out << '{'; box(out, b); out << '}'; });
        out << '}';
    });
    out << '}';
}

template<class Placement>
void write_reading_order(std::ostream& report, const Options& opt, const Scene& scene,
                         const Placement& placement, std::string_view chapter,
                         const std::optional<bookcore::epub::MediaOverlay>& overlay) {
    if (!opt.reading_order) return;
    ReadingBuffer buffer(report);
    std::ostream out(&buffer);
    out.copyfmt(report);
    ReadingProjection<Placement> projection{scene, placement};
    write_speech(out, opt, scene, projection);
    if (opt.media_overlay) {
        out << R"(,"mediaOverlay":)";
        if (overlay) write_overlay(out, *overlay, chapter, scene, projection);
        else out << "null";
    }
}
} // namespace

void Report::write(const Options& opt, const Scene& painted,
                   const PaginationConfig& config,
                   const std::vector<PageSlice>& pages, const PageComposition& composition,
                   const std::set<std::string>& warnings, const bookcore::epub::Publication* navigation) const {
    // The report lists words, however many of them one command paints.
    const auto scene = test::by_words(painted);
    std::ofstream out(opt.json, std::ios::binary);
    out.exceptions(std::ios::badbit | std::ios::failbit);
    out << std::setprecision(std::numeric_limits<float>::max_digits10) << std::boolalpha;
    out << R"({"schema":1,"width":)" << width << R"(,"height":)" << height
        << R"(,"sceneWidth":)" << scene.width << R"(,"sceneHeight":)" << scene.height
        << R"(,"page":)" << page << R"(,"spine":)" << spine << R"(,"chapter":)";
    string(out, chapter);
    if (navigation) {
        const NavigationDocument doc(spine, chapter, scene);
        write_navigation(out, *navigation, {&doc, 1});
    }
    write_reading_order(out, opt, scene, composition, chapter, overlay);
    out << R"(,"writingMode":)"; string(out, writing_mode);
    const bool rtl = config.progression == PaginationConfig::Progression::RightToLeft;
    bool left = config.first_page_side == PaginationConfig::PhysicalSide::Left;
    out << R"(,"progression":)"; string(out, rtl ? "rtl" : "ltr");
    out << R"(,"firstSide":)"; string(out, left ? "left" : "right");
    out << R"(,"openingSide":)";
    string(out, side_name(config.opening_side == FragmentationPageSide::Any ?
        scene.fragmentation_breaks.front().page_side : config.opening_side));
    if (columns) {
        out << R"(,"columns":{"count":)" << columns->count << R"(,"width":)" << columns->width
            << R"(,"gap":)" << columns->gap << R"(,"fill":)";
        string(out, fill_name(columns->fill));
        out << R"(,"reverse":)" << columns->reverse << '}';
    }
    // Where the surface may be cut: 0 allowed, 1 avoid, 2 forced, 3 never.
    out << R"(,"stops":)";
    array(out, scene.fragmentation_breaks, [&](const auto& stop) {
        out << '[' << stop.y << ',' << int(stop.rule) << ']';
    });
    out << R"(,"columnFragments":)";
    array(out, scene.column_fragments, [&](const auto& track) {
        out << R"({"page":)" << track.page << R"(,"column":)" << track.column
            << R"(,"begin":)" << track.command_begin << R"(,"end":)" << track.command_end << ',';
        box(out, track.bounds);
        out << R"(,"used":)" << track.used << R"(,"vertical":)" << track.vertical << '}';
    });
    if (!strategy.empty()) {
        out << R"(,"paragraphStrategy":)"; string(out, strategy);
        out << R"(,"paragraphStats":)";
        array(out, paragraphs, [&](const auto& stats) {
            out << R"({"lines":)" << stats.lines << R"(,"hyphens":)" << stats.hyphens
                << R"(,"candidates":)" << stats.candidates << R"(,"fallback":)";
            switch (stats.fallback) {
                case ParagraphFallback::None: out << "null"; break;
                case ParagraphFallback::BreakpointLimit: string(out, "breakpoint-limit"); break;
                case ParagraphFallback::CandidateLimit: string(out, "candidate-limit"); break;
                case ParagraphFallback::NoPath: string(out, "no-path"); break;
            }
            out << '}';
        });
    }
    if (opt.first_page) out << R"(,"firstPageOnly":true,"layoutComplete":)" << layout_complete;
    out << R"(,"pageResumes":)" << page_resumes;
    if (checkpoint_bytes) out << R"(,"checkpointBytes":)" << checkpoint_bytes;
    out << R"(,"commands":)" << painted.commands.size() << R"(,"previewCommands":)" << preview_commands << R"(,"resumes":)" << resumes;
    out << R"(,"mode":)"; string(out, mode);
    out << R"(,"footnotesInFlow":)" << scene.footnotes_in_flow;
    out << R"(,"anchors":)";
    array(out, scene.anchors, [&](const auto& a) {
        out << R"({"id":)"; string(out, a.id);
        out << R"(,"footnote":)" << a.footnote << R"(,"footnoteText":)";
        string(out, a.footnote_text);
        out << ','; box(out, a.bounds); out << '}';
    });
    out << R"(,"scrollRegions":)";
    array(out, scene.horizontal_scroll_regions, [&](const auto& region) {
        out << R"({"id":)" << region.id << R"(,"parent":)" << region.parent << R"(,"x":)" << region.viewport.x
            << R"(,"y":)" << region.viewport.y << R"(,"width":)" << region.viewport.width
            << R"(,"height":)" << region.viewport.height << R"(,"contentWidth":)" << region.content_width << '}';
    });
    out << R"(,"links":)";
    array(out, scene.links, [&](const auto& link) {
        out << R"({"href":)"; string(out, link.href);
        out << R"(,"footnote":)" << link.footnote;
        out << ','; box(out, link.bounds); out << '}';
    });
    out << R"(,"images":[)";
    bool first = true;
    using K = CommandKind;
    for (const auto& c : scene.commands) {
        if (c.kind != K::Image && c.kind != K::ImageSlice && c.kind != K::Svg) continue;
        if (!first) out << ',';
        first = false;
        out << R"({"src":)"; string(out, c.text);
        out << ','; box(out, c.box); out << '}';
    }
    out << R"(],"math":)";
    array(out, scene.math, [&](const MathExpression& formula) {
        const auto& root = formula.nodes.front();
        const MathNavigator nav(scene, &formula - scene.math.data());
        out << R"({"id":)"; string(out, root.id);
        out << R"(,"display":)" << formula.display << R"(,"mathFont":)" << formula.math_font
            << R"(,"scale":)" << formula.scale << R"(,"altText":)";
        string(out, formula.alt_text);
        out << R"(,"nodes":)";
        array(out, formula.nodes, [&](const MathBox& node) {
            const auto& visit = nav.visits()[&node - formula.nodes.data()];
            out << R"({"role":)"; string(out, math_role_name(node.role));
            out << R"(,"operand":)"; string(out, math_operand_name(visit.operand));
            out << R"(,"row":)" << visit.row << R"(,"column":)" << visit.column
                << R"(,"start":[)" << visit.source.start.node << ',' << visit.source.start.offset
                << R"(],"end":[)" << visit.source.end.node << ',' << visit.source.end.offset << ']';
            out << R"(,"id":)"; string(out, node.id);
            out << R"(,"parent":)" << node.parent << R"(,"commandBegin":)" << node.command_begin
                << R"(,"commandEnd":)" << node.command_end << R"(,"baseline":)" << node.baseline << ',';
            box(out, node.bounds);
            out << '}';
        });
        const auto decorations = [&](K kind) {
            bool start = true;
            for (auto i = root.command_begin; i < root.command_end; ++i) {
                const auto& command = scene.commands[i];
                if (command.kind != kind) continue;
                if (!start) out << ',';
                start = false;
                out << R"({"command":)" << i << ',';
                box(out, command.box);
                out << '}';
            }
        };
        out << R"(,"rules":[)";
        decorations(K::Fill);
        out << R"(],"paths":[)";
        decorations(K::FillPath);
        out << "]}";
    });
    out << R"(,"text":[)";
    std::size_t glyphs = 0, missing = 0;
    first = true;
    for (const auto& c : scene.commands) {
        if (c.kind != K::Text) continue;
        if (!first) out << ',';
        first = false;
        out << R"({"text":)"; string(out, c.text);
        out << R"(,"command":)" << (&c - scene.commands.data());
        out << ','; box(out, c.box);
        out << R"(,"axis":)"; string(out, axis_name(c.text_axis));
        out << R"(,"scaleX":)" << c.text_scale_x;
        out << R"(,"size":)" << (c.shaped_text ? c.shaped_text->font_size : 0);
        out << R"(,"baseline":)" << c.text_baseline << R"(,"originX":)" << c.text_x + c.text_offset_x
            << R"(,"node":)" << c.text_node << R"(,"begin":)" << c.source_begin
            << R"(,"end":)" << c.source_end << R"(,"runs":)";
        if (c.shaped_text) array(out, c.shaped_text->runs, [&](const auto& run) {
            out << R"({"face":)"; string(out, run.font.source);
            out << R"(,"rtl":)" << run.right_to_left << R"(,"glyphs":)";
            array(out, run.glyphs, [&](const auto& g) {
                ++glyphs;
                missing += g.id == 0;
                out << '[' << g.id << ',' << g.source_begin << ',' << g.source_end
                    << ',' << g.x << ',' << g.y << ',' << g.x_advance << ',' << g.y_advance << ']';
            });
            out << '}';
        });
        else out << "[]";
        out << '}';
    }
    out << R"(],"glyphs":)" << glyphs << R"(,"missingGlyphs":)" << missing << R"(,"pages":)";
    array(out, pages, [&](const auto& p) {
        out << R"({"side":)"; string(out, left ? "left" : "right");
        out << R"(,"logicalSide":)"; string(out, left == rtl ? "recto" : "verso");
        out << R"(,"nextPageSide":)"; string(out, side_name(p.next_page_side));
        out << R"(,"top":)" << p.source_top << R"(,"bottom":)" << p.source_bottom
            << R"(,"blank":)" << p.blank << R"(,"forced":)" << p.forced
            << R"(,"required":)" << p.required << R"(,"footnotes":)" << p.footnotes.size() << '}';
        left = !left;
    });
    out << R"(,"fragments":)";
    array(out, composition.fragments, [&](const auto& f) {
        out << R"({"kind":)" << static_cast<int>(f.kind) << R"(,"source":{)";
        box(out, f.source); out << R"(},"destination":{)"; box(out, f.destination); out << "}}";
    });
    out << R"(,"selection":)";
    if (selected.empty()) out << "null";
    else {
        out << R"({"text":)"; string(out, selected);
        out << R"(,"start":[)" << selection.start.node << ',' << selection.start.offset
            << R"(],"end":[)" << selection.end.node << ',' << selection.end.offset << "]}";
    }
    out << R"(,"highlights":)";
    array(out, highlights, [&](const auto& b) { out << '{'; box(out, b); out << '}'; });
    out << R"(,"warnings":)";
    array(out, warnings, [&](const auto& s) { string(out, s); });
    out << R"(,"milestonesMs":)";
    array(out, milestones, [&](const auto& stage) {
        out << '['; string(out, stage.first); out << ',' << stage.second << ']';
    });
    out << R"(,"cacheVersion":)" << scene_cache_version << R"(,"cacheBytes":)" << cache_bytes
        << R"(,"earlyPreview":)" << preview_early << R"(,"timingsMs":{)";
    first = true;
    for (const auto& [key, value] : milliseconds) {
        if (!first) out << ',';
        first = false;
        string(out, key); out << ':' << value;
    }
    out << "}}\n";
    out.close();
}
} // namespace reader_render

namespace reader_render {
namespace {
using namespace bookcore::epub;
const char* side_name(PageSpread side) {
    if (side == PageSpread::Left) return "left";
    if (side == PageSpread::Right) return "right";
    return side == PageSpread::Center ? "center" : "auto";
}

const char* spread_name(RenditionSpread value) {
    if (value == RenditionSpread::Both) return "both";
    if (value == RenditionSpread::None) return "none";
    return value == RenditionSpread::Landscape ? "landscape" : "auto";
}

const char* orientation_name(RenditionOrientation value) {
    if (value == RenditionOrientation::Portrait) return "portrait";
    return value == RenditionOrientation::Landscape ? "landscape" : "auto";
}

void fixed_box(std::ostream& out, const FixedPlacement& place, const Box& b) {
    out << R"(,"author":{)";
    box(out, b);
    out << R"(},"display":)";
    if (auto screen = place.project(b)) {
        out << '{'; box(out, *screen); out << '}';
    } else out << "null";
}

void fixed_hit(std::ostream& out, const std::vector<FixedSheet>& sheets, FixedPoint test) {
    for (const auto& sheet : sheets) {
        const auto& place = sheet.placement;
        const auto position = place.unproject(test.x, test.y);
        if (!position) continue;
        const auto [x,y] = *position;
        out << R"({"spine":)" << place.page.spine_index + 1 << R"(,"x":)" << x << R"(,"y":)" << y;
        const auto link = SceneInteractionIndex(sheet.scene).hit_test_link(x, y);
        out << R"(,"href":)";
        if (link) string(out, link->href); else out << "null";
        const SceneTextIndex index(sheet.scene);
        out << R"(,"cluster":)";
        if (const auto hit = index.hit_test(x, y, 0)) {
            out << R"({"start":[)" << hit->cluster_begin.node << ',' << hit->cluster_begin.offset
                << R"(],"end":[)" << hit->cluster_end.node << ',' << hit->cluster_end.offset << R"(],"text":)";
            string(out, index.selected_text(hit->cluster_begin, hit->cluster_end));
            fixed_box(out, place, hit->cluster);
            out << '}';
        } else out << "null";
        out << '}';
        return;
    }
    out << "null";
}

void fixed_sheet(std::ostream& out, const Options& opt, const FixedSheet& sheet, std::size_t& missing) {
    const auto& f = sheet.placement;
    const auto& scene = sheet.scene;
    out << R"({"spine":)" << f.page.spine_index + 1 << R"(,"chapter":)"; string(out, sheet.href);
    out << R"(,"mediaType":)"; string(out, sheet.media);
    out << R"(,"side":)"; string(out, side_name(f.page.side));
    out << R"(,"requestedSide":)"; string(out, side_name(sheet.rendition.side));
    out << R"(,"spread":)"; string(out, spread_name(sheet.rendition.spread));
    out << R"(,"orientation":)"; string(out, orientation_name(sheet.rendition.orientation));
    out << R"(,"scale":)" << f.scale << R"(,"width":)" << f.source.width << R"(,"height":)" << f.source.height
        << R"(,"cacheBytes":)" << sheet.cache_bytes << R"(,"destination":{)";
    box(out, f.destination);
    out << '}';
    write_reading_order(out, opt, scene, f, sheet.href, sheet.overlay);
    out << R"(,"anchors":)";
    array(out, scene.anchors, [&](const auto& a) {
        out << R"({"id":)"; string(out, a.id); fixed_box(out, f, a.bounds); out << '}';
    });
    out << R"(,"links":)";
    array(out, scene.links, [&](const auto& l) {
        out << R"({"href":)"; string(out, l.href); fixed_box(out, f, l.bounds); out << '}';
    });
    out << R"(,"text":[)";
    bool first = true;
    for (const auto& c : scene.commands) {
        if (c.kind != CommandKind::Text) continue;
        if (!first) out << ',';
        first = false;
        out << R"({"text":)"; string(out, c.text);
        out << R"(,"node":)" << c.text_node << R"(,"begin":)" << c.source_begin << R"(,"end":)" << c.source_end;
        out << R"(,"faces":)";
        if (c.shaped_text) array(out, c.shaped_text->runs, [&](const auto& run) { string(out, run.font.source); });
        else out << "[]";
        fixed_box(out, f, c.box);
        out << '}';
        if (c.shaped_text) for (const auto& run : c.shaped_text->runs)
            for (const auto& g : run.glyphs) if (!g.id) ++missing;
    }
    out << R"(],"images":[)";
    first = true;
    for (const auto& c : scene.commands) {
        if (c.kind != CommandKind::Image && c.kind != CommandKind::ImageSlice && c.kind != CommandKind::Svg) continue;
        if (!first) out << ',';
        first = false;
        out << R"({"src":)"; string(out, c.text); fixed_box(out, f, c.box); out << '}';
    }
    out << "]}";
}
} // namespace

void write_fixed_report(const Options& opt, const Report& report, const SpineView& view,
                        const std::vector<FixedSheet>& sheets, const std::set<std::string>& warnings,
                        const Publication& book) {
    std::ofstream out(opt.json, std::ios::binary);
    out.exceptions(std::ios::badbit | std::ios::failbit);
    out << std::setprecision(std::numeric_limits<float>::max_digits10) << std::boolalpha;
    out << R"({"schema":1,"layoutEngine":"fixed","width":)" << opt.width << R"(,"height":)" << opt.height
        << R"(,"page":1,"spine":)" << report.spine << R"(,"chapter":)"; string(out, report.chapter);
    out << R"(,"progression":)";
    string(out, book.page_progression == bookcore::PageProgression::RightToLeft ? "rtl" : "ltr");
    if (opt.navigation) {
        std::vector<NavigationDocument> documents;
        for (const auto& sheet : sheets)
            documents.emplace_back(sheet.placement.page.spine_index + 1, sheet.href, sheet.scene);
        write_navigation(out, book, documents);
    }
    out << R"(,"mode":"publisher","requestedMode":)"; string(out, opt.mode);
    const auto spine = [&](auto index) { if (index) out << *index + 1; else out << "null"; };
    out << R"(,"previousSpine":)"; spine(view.previous);
    out << R"(,"nextSpine":)"; spine(view.next);
    out << R"(,"pages":)";
    std::size_t missing = 0;
    array(out, sheets, [&](const auto& sheet) { fixed_sheet(out, opt, sheet, missing); });
    out << R"(,"missingGlyphs":)" << missing << R"(,"cacheVersion":)" << scene_cache_version
        << R"(,"cacheBytes":)" << report.cache_bytes << R"(,"resumes":)" << report.resumes;
    out << R"(,"selection":)";
    std::vector<Box> highlights;
    if (report.selected.empty()) out << "null";
    else {
        out << R"({"spine":)" << report.spine << R"(,"text":)"; string(out, report.selected);
        out << R"(,"start":[)" << report.selection.start.node << ',' << report.selection.start.offset
            << R"(],"end":[)" << report.selection.end.node << ',' << report.selection.end.offset << "]}";
        for (const auto& sheet : sheets)
            if (sheet.placement.page.spine_index + 1 == report.spine)
                highlights = sheet.placement.selection(SceneTextIndex(sheet.scene), report.selection);
    }
    out << R"(,"highlights":)";
    array(out, highlights, [&](const auto& b) { out << '{'; box(out, b); out << '}'; });
    out << R"(,"warnings":)";
    array(out, warnings, [&](const auto& s) { string(out, s); });
    if (opt.hit) {
        out << R"(,"hit":)";
        fixed_hit(out, sheets, *opt.hit);
    }
    if (opt.drag) {
        out << R"(,"drag":[)";
        bool first = true;
        for (const auto& sheet : sheets) if (sheet.drag) {
            const auto& segment = *sheet.drag;
            if (!first) out << ',';
            first = false;
            out << R"({"spine":)" << segment.spine_index + 1 << R"(,"text":)";
            string(out, segment.text);
            out << R"(,"start":[)" << segment.range.start.node << ',' << segment.range.start.offset
                << R"(],"end":[)" << segment.range.end.node << ',' << segment.range.end.offset
                << R"(],"ranges":)";
            array(out, segment.visible_ranges, [&](const auto& r) {
                out << "[[" << r.start.node << ',' << r.start.offset << "],[" << r.end.node << ','
                    << r.end.offset << "]]";
            });
            out << R"(,"highlights":)";
            array(out, segment.highlights, [&](const auto& b) { out << '{'; box(out, b); out << '}'; });
            out << '}';
        }
        out << ']';
    }
    out << "}\n";
    out.close();
}
} // namespace reader_render
