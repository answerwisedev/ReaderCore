#include "options.h"
#include "painter.h"
#include "report.h"
#include "resources.h"
#include "text_platform.h"
#include "book/core/html_plate.h"
#include "book/core/html_interaction.h"
#include "book/core/html_scene_cache.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <optional>
#include <set>
#include <stdexcept>
#include <vector>

namespace reader_render {
namespace {
using namespace bookcore::html;
using bookcore::WritingMode;
using Progression = PaginationConfig::Progression;
using PhysicalSide = PaginationConfig::PhysicalSide;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

constexpr auto usage =
    "reader-render INPUT [--output page.png] [--json layout.json [--navigation]] [--font FONT]...\n"
    "  [--width 720] [--height 960] [--spine 1] [--page 1 | --continuous]\n"
    "  [--mode publisher | --mode reader [--font-size 20] | --mode custom --styles reader.css]\n"
    "  [--highlight TEXT [--occurrence N] [--save-quote FILE] | --load-quote FILE]\n"
    "  [--reading-order] [--media-overlay] [--read-footnotes] [--read-ruby]\n"
    "  [--writing-mode auto|horizontal-tb|vertical-rl|vertical-lr] [--paragraph greedy|optimized]\n"
    "  [--columns N] [--column-width PX] [--column-gap PX] [--column-fill auto|balance|balance-all]\n"
    "  [--progression ltr|rtl] [--first-side left|right] [--spread ltr|rtl]\n"
    "  [--fixed-spread publisher|single|facing] [--hit X Y] [--drag X1 Y1 X2 Y2]  (fixed EPUB)\n"
    "  [--first-page] [--resume] [--fit-plate] [--cache-replay] [--preview first.png]\n"
    "INPUT accepts HTML, XHTML, an EPUB file or an unpacked EPUB directory.\n"
    "--navigation includes the EPUB table of contents, landmarks and page list in the JSON report.\n"
    "--reading-order requires --json and exports document semantics and speech highlights.\n"
    "--media-overlay requires an EPUB and --json. It includes --reading-order and SMIL cue targets.\n"
    "Page numbers include blank pages and are local to the selected spine item.\n"
    "Progression defaults to the EPUB spine direction or ltr, first side to recto.\n"
    "Column options select Flow. A zero count or width means auto.\n"
    "--continuous draws the first viewport without Flow columns.\n";

void validate_paths(const Options& opt) {
    std::vector<fs::path> paths = opt.fonts;
    paths.push_back(opt.input);
    if (!opt.css.empty()) paths.push_back(opt.css);
    if (!opt.load_quote.empty()) paths.push_back(opt.load_quote);
    for (auto& path : paths) path = fs::weakly_canonical(fs::absolute(path));

    const bool unpacked = fs::is_directory(opt.input);
    for (const auto& output : {opt.output, opt.json, opt.preview, opt.save_quote}) {
        if (output.empty()) continue;
        const auto path = fs::weakly_canonical(fs::absolute(output));
        const bool exists = fs::exists(path);
        // Compare new names lexically and existing files by identity too.
        // Hard links and case-insensitive aliases can have different names.
        for (const auto& previous : paths)
            if (path == previous || (exists && fs::exists(previous) && fs::equivalent(path, previous)))
                throw std::invalid_argument("Use separate input and output paths");
        if (exists && unpacked) {
            // Every existing member belongs to the book, including chapters
            // outside the selected spine item. An outside hard link could
            // identify one of them without appearing under the book root.
            if (fs::is_regular_file(path) && fs::hard_link_count(path) > 1)
                throw std::invalid_argument("Choose a single-link output for an unpacked EPUB");
            for (auto dir = path.parent_path(); !dir.empty(); dir = dir.parent_path()) {
                if (fs::equivalent(dir, opt.input))
                    throw std::invalid_argument("Cannot overwrite a file inside the unpacked EPUB");
                if (dir == dir.root_path()) break;
            }
        }
        paths.push_back(path);
    }
}

Options parse(int argc, char** argv) {
    Options opt;
    bool page_given = false;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        const auto next = [&]() -> std::string {
            if (++i == argc) throw std::invalid_argument("Missing argument for " + arg);
            return argv[i];
        };
        const auto number = [&](int low, int high) {
            const auto raw = next();
            int n = 0;
            const auto [ptr, ec] = std::from_chars(raw.data(), raw.data() + raw.size(), n);
            if (ec != std::errc{} || ptr != raw.data() + raw.size() || n < low || n > high)
                throw std::invalid_argument("Invalid value for " + arg);
            return n;
        };
        if (arg == "--hit" || arg == "--drag") {
            const auto coordinate = [&] {
                const auto raw = next();
                float value = 0;
                const auto [end, ec] = std::from_chars(raw.data(), raw.data() + raw.size(), value);
                if (ec != std::errc{} || end != raw.data() + raw.size() || !std::isfinite(value))
                    throw std::invalid_argument("Invalid hit coordinate");
                return value;
            };
            const auto point = [&] { return bookcore::epub::FixedPoint{coordinate(), coordinate()}; };
            if (arg == "--hit") opt.hit = point();
            else opt.drag = std::array{point(), point()};
        } else if (arg == "--fixed-spread") {
            using bookcore::epub::SpreadPreference;
            const auto mode = next();
            if (mode == "publisher") opt.fixed_spread = SpreadPreference::Publisher;
            else if (mode == "single") opt.fixed_spread = SpreadPreference::Single;
            else if (mode == "facing") opt.fixed_spread = SpreadPreference::Facing;
            else throw std::invalid_argument("Unknown fixed spread mode");
        } else if (arg == "--width") opt.width = number(32, 8192);
        else if (arg == "--height") opt.height = number(32, 8192);
        else if (arg == "--spine") opt.spine = number(1, 100000);
        else if (arg == "--page") { opt.page = number(1, 100000); page_given = true; }
        else if (arg == "--paragraph") opt.paragraph = next();
        else if (arg == "--writing-mode") opt.writing = next();
        else if (arg == "--columns" || arg == "--column-width" || arg == "--column-gap" || arg == "--column-fill") {
            auto& columns = opt.columns ? *opt.columns : opt.columns.emplace();
            const auto raw = next();
            const auto invalid = [&] { return std::invalid_argument("Invalid value for " + arg); };
            if (arg == "--column-fill") {
                if (raw == "auto") columns.fill = ColumnFill::Auto;
                else if (raw == "balance") columns.fill = ColumnFill::Balance;
                else if (raw == "balance-all") columns.fill = ColumnFill::BalanceAll;
                else throw invalid();
            } else if (arg == "--columns") {
                const auto [ptr, ec] = std::from_chars(raw.data(), raw.data() + raw.size(), columns.count);
                if (ec != std::errc{} || ptr != raw.data() + raw.size()) throw invalid();
            } else {
                float pixels = 0;
                const auto [ptr, ec] = std::from_chars(raw.data(), raw.data() + raw.size(), pixels);
                if (ec != std::errc{} || ptr != raw.data() + raw.size() || !std::isfinite(pixels) || pixels < 0)
                    throw invalid();
                if (arg == "--column-width") columns.width = pixels;
                else columns.gap = pixels;
            }
        } else if (arg == "--progression") {
            const auto direction = next();
            if (direction == "ltr") opt.progression = Progression::LeftToRight;
            else if (direction == "rtl") opt.progression = Progression::RightToLeft;
            else throw std::invalid_argument("--progression requires ltr or rtl");
        } else if (arg == "--first-side") {
            const auto side = next();
            if (side == "left") opt.first_side = PhysicalSide::Left;
            else if (side == "right") opt.first_side = PhysicalSide::Right;
            else throw std::invalid_argument("--first-side requires left or right");
        } else if (arg == "--spread") opt.spread = next();
        else if (arg == "--fit-plate") opt.fit_plate = true;
        else if (arg == "--first-page") opt.first_page = true;
        else if (arg == "--resume") opt.resume = true;
        else if (arg == "--continuous") opt.continuous = true;
        else if (arg == "--cache-replay") opt.replay = true;
        else if (arg == "--font") opt.fonts.emplace_back(next());
        else if (arg == "--output") opt.output = next();
        else if (arg == "--json") opt.json = next();
        else if (arg == "--navigation") opt.navigation = true;
        else if (arg == "--reading-order") opt.reading_order = true;
        else if (arg == "--media-overlay") opt.media_overlay = true;
        else if (arg == "--read-footnotes") opt.read_footnotes = true;
        else if (arg == "--read-ruby") opt.read_ruby = true;
        else if (arg == "--preview") opt.preview = next();
        else if (arg == "--highlight") opt.query = next();
        else if (arg == "--mode") opt.mode = next();
        else if (arg == "--font-size") opt.font_size = number(8, 128);
        else if (arg == "--occurrence") opt.occurrence = number(1, 1024);
        else if (arg == "--save-quote") opt.save_quote = next();
        else if (arg == "--load-quote") opt.load_quote = next();
        else if (arg == "--styles") opt.css = next();
        else if (!arg.starts_with('-') && opt.input.empty()) opt.input = arg;
        else throw std::invalid_argument("Unknown argument " + arg);
    }
    if (opt.input.empty() || opt.output.empty()) throw std::invalid_argument(usage);
    if (opt.navigation && opt.json.empty()) throw std::invalid_argument("--navigation requires --json");
    if (opt.media_overlay) {
        if (opt.json.empty()) throw std::invalid_argument("--media-overlay requires --json");
        opt.reading_order = true;
    }
    if (opt.reading_order && opt.json.empty()) throw std::invalid_argument("--reading-order requires --json");
    if ((opt.read_footnotes || opt.read_ruby) && !opt.reading_order)
        throw std::invalid_argument("--read-footnotes and --read-ruby require --reading-order");
    if (opt.first_page) {
        if (page_given || opt.continuous || opt.resume || !opt.preview.empty() || !opt.spread.empty() ||
            opt.navigation || opt.media_overlay || !opt.query.empty() || !opt.load_quote.empty())
            throw std::invalid_argument("--first-page requires a single Flow page without full chapter operations");
        if (opt.writing.empty()) opt.writing = "auto";
    }
    if (opt.continuous && page_given) throw std::invalid_argument("Choose --page or --continuous");
    if (!opt.paragraph.empty() && opt.paragraph != "greedy" && opt.paragraph != "optimized")
        throw std::invalid_argument("Unknown paragraph strategy");
    if (opt.writing.empty() && (!opt.paragraph.empty() || opt.columns)) opt.writing = "auto";
    if (opt.fit_plate && (!opt.preview.empty() || !opt.writing.empty() || opt.continuous))
        throw std::invalid_argument("--fit-plate needs a complete paginated illustration chapter");
    if (!opt.spread.empty() && (opt.continuous || (opt.spread != "ltr" && opt.spread != "rtl")))
        throw std::invalid_argument("A spread needs paged mode and ltr or rtl");
    if (opt.width * opt.height * (opt.spread.empty() ? 1 : 2) > 16000000) throw std::invalid_argument("Viewport exceeds 16 MP");
    if (opt.mode.empty()) opt.mode = opt.css.empty() ? "publisher" : "custom";
    if (opt.mode != "reader" && opt.mode != "publisher" && opt.mode != "custom")
        throw std::invalid_argument("Unknown reading mode");
    if ((opt.mode == "custom") != !opt.css.empty())
        throw std::invalid_argument("Use --styles only with custom mode");
    if (opt.font_size && opt.mode != "reader")
        throw std::invalid_argument("--font-size requires reader mode");
    if ((!opt.save_quote.empty() || opt.occurrence) && opt.query.empty())
        throw std::invalid_argument("--save-quote and --occurrence require --highlight");
    if (!opt.load_quote.empty() && !opt.query.empty())
        throw std::invalid_argument("Choose --highlight or --load-quote");
    if (opt.drag && (!opt.query.empty() || !opt.load_quote.empty()))
        throw std::invalid_argument("Choose a pointer selection or a text selection");
    if (opt.fonts.empty()) opt.fonts.emplace_back(READER_DEFAULT_FONT);
    validate_paths(opt);
    return opt;
}

PageComposition viewport(int width, int height) {
    PageComposition page;
    page.width = static_cast<float>(width);
    page.height = static_cast<float>(height);
    page.content_clip = {0, 0, page.width, page.height};
    page.fragments.push_back({PageFragmentKind::Body, 0, 0, page.content_clip, page.content_clip});
    return page;
}

const char* stage_name(LayoutStage stage) {
    switch (stage) {
    case LayoutStage::HtmlParsed: return "HtmlParsed";
    case LayoutStage::DomCreated: return "DomCreated";
    case LayoutStage::MasterStylesApplied: return "MasterStylesApplied";
    case LayoutStage::AttributesParsed: return "AttributesParsed";
    case LayoutStage::AuthorStylesParsed: return "AuthorStylesParsed";
    case LayoutStage::AuthorStylesApplied: return "AuthorStylesApplied";
    case LayoutStage::ReaderStylesApplied: return "ReaderStylesApplied";
    case LayoutStage::ComputedValuesResolved: return "ComputedValuesResolved";
    case LayoutStage::FirstLettersPrepared: return "FirstLettersPrepared";
    case LayoutStage::StylesComputed: return "StylesComputed";
    case LayoutStage::RenderTreeCreated: return "RenderTreeCreated";
    case LayoutStage::DocumentCreated: return "DocumentCreated";
    case LayoutStage::PreviewDeferredFirstLine: return "PreviewDeferredFirstLine";
    case LayoutStage::PreviewDeferredPositioned: return "PreviewDeferredPositioned";
    case LayoutStage::PreviewDeferredColumns: return "PreviewDeferredColumns";
    case LayoutStage::PreviewDeferredNegativeMargins: return "PreviewDeferredNegativeMargins";
    case LayoutStage::PreviewDeferredRootBackground: return "PreviewDeferredRootBackground";
    case LayoutStage::PreviewLayoutFrontier: return "PreviewLayoutFrontier";
    case LayoutStage::LayoutComplete: return "LayoutComplete";
    case LayoutStage::InteractionsComplete: return "InteractionsComplete";
    case LayoutStage::PreviewPaintComplete: return "PreviewPaintComplete";
    case LayoutStage::FullPaintComplete: return "FullPaintComplete";
    }
    throw std::logic_error("Unknown layout stage");
}

} // namespace

void select_text(const Options& opt, const Scene& scene, Report& report, bool fixed) {
    const SceneTextIndex index(scene);
    const auto ranges = fixed ? index.painted_ranges({0, 0, scene.width, scene.height}) :
                                std::vector<TextRange>{};
    const auto on_page = [&](const TextRange& range) {
        if (!fixed) return !index.selection_geometry(range.start, range.end).empty();
        const auto key = [](auto a) { return std::pair{a.node, a.offset}; };
        const auto it = std::lower_bound(ranges.begin(), ranges.end(), key(range.end),
            [&](const auto& candidate, auto end) { return key(candidate.end) < end; });
        return it != ranges.end() && key(it->start) <= key(range.start);
    };
    if (!opt.load_quote.empty()) {
        if (fs::file_size(opt.load_quote) > 1024 * 1024)
            throw std::runtime_error("Quote too large");
        std::ifstream in(opt.load_quote, std::ios::binary);
        const std::vector<std::uint8_t> bytes(std::istreambuf_iterator<char>(in), {});
        const auto quote = deserialize_text_quote_selector(bytes);
        if (!quote) throw std::runtime_error("Invalid quote");
        const auto match = index.resolve_selector_detailed(*quote);
        if (match.status == TextQuoteStatus::Ambiguous)
            throw std::runtime_error("Ambiguous quote");
        if (!match.resolution) throw std::runtime_error("Quote not found");
        report.selection = match.resolution->range;
        if (fixed && !on_page(report.selection)) throw std::runtime_error("Quote outside fixed page");
    } else {
        // Search includes non-painting nodes (e.g. the document title).
        int visible = 0;
        for (const auto& match : index.find_text(opt.query, 4096)) {
            if (!on_page(match)) continue;
            if (++visible != std::max(1, opt.occurrence)) continue;
            report.selection = match;
            break;
        }
        if (!visible || visible < opt.occurrence)
            throw std::runtime_error("Highlight text not found in first 4096 matches");
    }
    const auto [start, end] = report.selection;
    report.selected = index.selected_text(start, end);
    report.highlights = selection_boxes(scene, start, end);
    if (report.highlights.empty()) throw std::runtime_error("No drawable selection");
    if (!opt.save_quote.empty()) {
        const auto selector = index.capture_selector(report.selection);
        if (!selector) throw std::runtime_error("Cannot capture quote");
        const auto bytes = serialize_text_quote_selector(*selector);
        std::ofstream out(opt.save_quote, std::ios::binary);
        out.exceptions(std::ios::badbit | std::ios::failbit);
        out.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        out.close();
    }
}

namespace {
int render(const Options& opt) {
    const auto start = Clock::now();
    const auto elapsed = [](Clock::time_point since) {
        return std::chrono::duration<double, std::milli>(Clock::now() - since).count();
    };
    Report report;
    report.mode = opt.mode;
    report.width = opt.width;
    report.height = opt.height;
    report.page = opt.continuous ? 0 : opt.page;
    report.spine = opt.spine;
    Resources resources(opt.input, opt.spine - 1, opt.navigation);
    const auto* book = resources.publication();
    const auto* entry = book ? &book->spine.at(opt.spine - 1) : nullptr;
    if (entry && uses_fixed_page(*entry)) {
        if (opt.first_page) throw std::invalid_argument("--first-page requires reflowable text");
        return render_fixed(opt, resources);
    }
    if (opt.fixed_spread || opt.hit || opt.drag)
        throw std::invalid_argument("Expected a fixed-layout EPUB spine item");
    report.chapter = resources.source_path();
    if (opt.media_overlay) report.overlay = resources.media_overlay(opt.spine - 1);
    PaginationConfig config;
    config.viewport_height = opt.height;
    config.progression = opt.progression.value_or(resources.progression() == bookcore::PageProgression::RightToLeft
        ? Progression::RightToLeft : Progression::LeftToRight);
    config.first_page_side = opt.first_side.value_or(config.progression == Progression::RightToLeft
        ? PhysicalSide::Left : PhysicalSide::Right);
    if (entry && !opt.spread.empty()) {
        using bookcore::epub::PageSpread;
        const auto side = entry->rendition.side;
        if (side == PageSpread::Left || side == PageSpread::Right) {
            config.opening_side = side == PageSpread::Left ? FragmentationPageSide::Left :
                                                             FragmentationPageSide::Right;
            config.first_page_side = opt.first_side.value_or(opt.spread == "ltr" ?
                PhysicalSide::Left : PhysicalSide::Right);
        }
    }
    TextPlatform platform(resources, opt.fonts, opt.reading_order);
    const auto source = resources.read(report.chapter);
    if (source.empty()) throw std::runtime_error("Missing or empty chapter");
    std::string css;
    if (opt.mode == "reader") {
        const auto size = std::to_string(opt.font_size ? opt.font_size : 20);
        css = "html, body, p, li, blockquote { font-size:" + size +
              "px !important; line-height:1.6 !important; }"
              "body { margin:0 !important; padding:1em !important; }"
              "img, svg, figure { max-width:100% !important; }";
    } else if (!opt.css.empty()) {
        if (fs::file_size(opt.css) > 256 * 1024) throw std::runtime_error("Stylesheet too large");
        std::ifstream in(opt.css, std::ios::binary);
        if (!in) throw std::runtime_error("Cannot read stylesheet");
        css.assign(std::istreambuf_iterator<char>(in), {});
    }
    report.milliseconds["open"] = elapsed(start);
    auto phase = Clock::now();
    Scene scene;
    std::unique_ptr<Painter> preview;
    const auto paint_preview = [&](const Scene& prefix, const PageComposition& page, bool early) {
        report.preview_early = early;
        report.preview_commands = page.fragments.empty() ? 0 : prefix.commands.size();
        report.milliseconds["previewLayout"] = elapsed(start);
        preview = std::make_unique<Painter>(opt.width, opt.height, resources, platform);
        preview->paint(prefix, page, {});
        report.milliseconds["previewPaint"] = elapsed(start);
    };
    if (!opt.writing.empty()) {
        FlowOptions options;
        options.continuous = opt.continuous;
        options.columns = opt.columns;
        if (opt.paragraph == "optimized") options.paragraph = ParagraphStrategy::Optimized;
        report.strategy = options.paragraph == ParagraphStrategy::Optimized ? "optimized" : "greedy";
        options.paragraph_ready = [&](std::size_t index, const ParagraphStats& stats) {
            if (index >= report.paragraphs.size()) report.paragraphs.resize(index + 1);
            report.paragraphs[index] = stats;
        };
        if (opt.writing == "horizontal-tb") options.writing_mode = WritingMode::HorizontalTb;
        else if (opt.writing == "vertical-rl") options.writing_mode = WritingMode::VerticalRl;
        else if (opt.writing == "vertical-lr") options.writing_mode = WritingMode::VerticalLr;
        else if (opt.writing != "auto") throw std::invalid_argument("Unknown writing mode");
        options.stage_ready = [&](LayoutStage stage) {
            report.milestones.emplace_back(stage_name(stage), elapsed(start));
        };
        FlowCursor flow(source, report.chapter, opt.width, opt.height, platform,
                        [&](auto id) { return platform.flow_fonts(id); }, options, css, resources.language());
        report.engine = "flow";
        report.columns = flow.columns();
        report.writing_mode = flow.writing_mode() == WritingMode::VerticalRl ? "vertical-rl" :
                              flow.writing_mode() == WritingMode::VerticalLr ? "vertical-lr" : "horizontal-tb";
        if (!opt.preview.empty() || opt.resume || opt.first_page) {
            report.milliseconds["flowReady"] = elapsed(start);
            flow.next();
            report.milliseconds["firstSlot"] = elapsed(start);
            report.layout_complete = flow.done();
        }
        if (!opt.preview.empty()) {
            if (opt.continuous) {
                auto first = viewport(opt.width, opt.height);
                if (flow.writing_mode() == WritingMode::VerticalRl)
                    first.fragments.front().source.x = flow.scene().width - opt.width;
                paint_preview(flow.scene(), first, !flow.done());
            } else {
                // A committed Flow slot can be preceded by a physical blank.
                // Use the same paginator and composition as the finished book.
                const auto first = PaginationCursor(flow.scene(), config).next();
                if (!first) throw std::runtime_error("Missing first physical page");
                paint_preview(flow.scene(), compose_page(flow.scene(), *first, config), !flow.done());
            }
        }
        // This probe never reuses data across invocations. Its revision denotes
        // the current immutable CLI resource snapshot only.
        constexpr std::string_view revision = "same-run-resources";
        std::vector<std::uint8_t> checkpoint;
        if (opt.resume && !flow.done()) checkpoint = flow.checkpoint(revision);
        scene = opt.first_page ? std::move(flow).take_prefix() : flow.finish();
        if (!checkpoint.empty()) {
            options.stage_ready = {};
            options.paragraph_ready = {};
            TextPlatform fresh(resources, opt.fonts, opt.reading_order);
            FlowCursor resumed(source, report.chapter, opt.width, opt.height, fresh,
                [&](auto id) { return fresh.flow_fonts(id); }, options, css, resources.language());
            const auto reject = [](auto& cursor, const auto& bytes, auto key) {
                try { cursor.restore(bytes, key); }
                catch (const std::invalid_argument&) { return; }
                throw std::runtime_error("Invalid flow checkpoint accepted");
            };
            reject(resumed, checkpoint, "different-font-revision");
            checkpoint.back() ^= 1;
            reject(resumed, checkpoint, revision);
            checkpoint.back() ^= 1;
            TextPlatform changed(resources, opt.fonts, opt.reading_order);
            FlowCursor resized(source, report.chapter, opt.width + 1, opt.height, changed,
                [&](auto id) { return changed.flow_fonts(id); }, options, css, resources.language());
            reject(resized, checkpoint, revision);
            report.flow_checkpoint_bytes = checkpoint.size();
            // Cross every real layout boundary in a chain of cold cursors.
            // Compare the final result with the uninterrupted cursor above.
            // Only this explicit conformance probe serializes every prefix.
            auto advance = [&](FlowCursor& cursor) {
                cursor.restore(checkpoint, revision);
                if (cursor.pages_emitted() != ++report.flow_resumes || !cursor.next())
                    throw std::runtime_error("Restoring flow lost page progress");
                if (cursor.done()) {
                    if (serialize_scene(cursor.finish()) != serialize_scene(scene))
                        throw std::runtime_error("Restoring flow changed the finished scene");
                    checkpoint.clear();
                    return;
                }
                if (report.flow_resumes >= 1023)
                    throw std::length_error("Resume probe limited to 1024 pages");
                checkpoint = cursor.checkpoint(revision);
            };
            advance(resumed);
            while (!checkpoint.empty()) {
                TextPlatform next_host(resources, opt.fonts, opt.reading_order);
                FlowCursor next(source, report.chapter, opt.width, opt.height, next_host,
                    [&](auto id) { return next_host.flow_fonts(id); }, options, css, resources.language());
                advance(next);
            }
        }
    } else if (opt.preview.empty()) {
        scene = layout(source, report.chapter, opt.width, opt.height, platform, css, resources.language());
    } else {
        bool complete = false;
        const bool defer = !opt.continuous && (opt.progression || opt.first_side ||
            config.opening_side != FragmentationPageSide::Any);
        scene = layout_staged(source, report.chapter, opt.width, opt.height, platform,
            0, opt.height, [&](const Scene& first) {
                if (!defer) paint_preview(first, viewport(opt.width, opt.height), !complete);
            }, css, resources.language(), [&](LayoutStage stage) {
                report.milestones.emplace_back(stage_name(stage), elapsed(start));
                if (stage == LayoutStage::LayoutComplete) complete = true;
            });
        if (!preview && !defer) throw std::runtime_error("No staged preview");
    }
    if (opt.fit_plate) {
        auto plate = fit_standalone_plate(scene, opt.height, platform);
        if (!plate) throw std::invalid_argument("Not a standalone plate or insufficient space");
        scene = std::move(*plate);
        report.engine = "plate";
    }
    report.milliseconds["layout"] = elapsed(phase);
    if (opt.replay) {
        phase = Clock::now();
        const auto bytes = serialize_scene(scene);
        report.cache_bytes = bytes.size();
        report.milliseconds["serialize"] = elapsed(phase);
        phase = Clock::now();
        scene = deserialize_scene(bytes);
        rebind_scene_fonts(scene, platform);
        report.milliseconds["restore"] = elapsed(phase);
    }
    phase = Clock::now();
    auto pages = paginate_continuous_scene(scene, config);
    if (opt.first_page && pages.size() > 1) pages.resize(1);
    // Rich layout can publish its viewport before author boundaries exist.
    // Replace it with a confirmed physical first page for sided chapters.
    if (!opt.preview.empty() && opt.writing.empty() && !opt.continuous &&
        (!preview || std::any_of(scene.fragmentation_breaks.begin(), scene.fragmentation_breaks.end(),
            [](const auto& edge) { return edge.page_side != FragmentationPageSide::Any; }))) {
        paint_preview(scene, compose_page(scene, pages.at(0), config), false);
    }
    if (opt.resume) {
        // Reconstruct from fresh state at every boundary as a correctness
        // probe. Ordinary sequential rendering does not pay this cost.
        if (pages.size() > 1024) throw std::length_error("Resume probe limited to 1024 pages");
        PaginationCursor cursor(scene, config);
        for (const auto& expected : pages) {
            const auto page = cursor.next();
            if (!page || *page != expected) throw std::runtime_error("Restored page differs");
            const auto checkpoint = cursor.checkpoint();
            cursor = PaginationCursor(scene, config);
            cursor.restore(checkpoint);
            ++report.resumes;
        }
        if (!cursor.done() || cursor.next()) throw std::runtime_error("Resume left extra pages");
    }
    if (report.page > pages.size()) throw std::out_of_range("Page outside selected chapter");
    auto page = opt.continuous ? viewport(opt.width, opt.height)
        : compose_page(scene, pages.at(report.page - 1), config);
    if (opt.continuous && report.writing_mode == "vertical-rl")
        page.fragments.front().source.x = scene.width - opt.width;
    if (!opt.spread.empty()) {
        const bool rtl = opt.spread == "rtl";
        page.width = page.content_clip.width = 2 * opt.width;
        if (rtl) for (auto& f : page.fragments) f.destination.x += opt.width;
        if (report.page < pages.size()) {
            auto neighbor = compose_page(scene, pages.at(report.page), config);
            for (auto f : neighbor.fragments) {
                if (!rtl) f.destination.x += opt.width;
                page.fragments.push_back(f);
            }
        }
    }
    report.milliseconds["paginate"] = elapsed(phase);
    if (!opt.query.empty() || !opt.load_quote.empty()) select_text(opt, scene, report);
    phase = Clock::now();
    Painter painter(static_cast<int>(page.width), opt.height, resources, platform);
    painter.paint(scene, page, report.highlights);
    report.milliseconds["paint"] = elapsed(phase);
    report.milliseconds["toFrame"] = elapsed(start);
    painter.write_png(opt.output);
    if (preview) preview->write_png(opt.preview);
    std::set<std::string> warnings(scene.warnings.begin(), scene.warnings.end());
    warnings.insert(painter.warnings().begin(), painter.warnings().end());
    if (preview) warnings.insert(preview->warnings().begin(), preview->warnings().end());
    if (!opt.json.empty())
        report.write(opt, scene, config, pages, page, warnings, opt.navigation ? book : nullptr);
    for (const auto& warning : warnings) std::cerr << "warning: " << warning << '\n';
    std::cout << report.chapter << " | " << (opt.first_page ? "first page" : std::to_string(pages.size()) + " pages") << " | " << scene.commands.size()
              << " commands | " << opt.output << '\n';
    return 0;
}
} // namespace
} // namespace reader_render

int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string_view(argv[1]) == "--help") {
            std::cout << reader_render::usage;
            return 0;
        }
        return reader_render::render(reader_render::parse(argc, argv));
    } catch (const std::exception& error) {
        std::cerr << "reader-render: " << error.what() << '\n';
        return 1;
    }
}
