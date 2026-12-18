#include "resources.h"
#include "text_platform.h"

#include "book/core/html_interaction.h"
#include "book/core/html_layout.h"
#include "book/core/html_math.h"
#include "book/core/html_pagination.h"
#include "book/core/html_renderer.h"
#include "book/core/html_scene_cache.h"
#if BOOKCORE_ENABLE_MOBI
#include "book/core/mobi_publication.h"
#endif

#include <emscripten/bind.h>
#include <emscripten/val.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
using namespace bookcore::html;
using bookcore::WritingMode;

std::vector<std::uint8_t> read_js_bytes(const emscripten::val& arr) {
    const auto len = arr["byteLength"].as<std::size_t>();
    std::vector<std::uint8_t> out(len);
    if (len > 0) {
        emscripten::val view(emscripten::typed_memory_view(len, out.data()));
        view.call<void>("set", arr);
    }
    return out;
}

std::string json_escape(std::string_view input) {
    std::string out;
    out.reserve(input.size() + 8);
    for (unsigned char c : input) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
                out += buf;
            } else {
                out.push_back(static_cast<char>(c));
            }
            break;
        }
    }
    return out;
}

std::string q(std::string_view s) {
    return "\"" + json_escape(s) + "\"";
}

std::string to_hex(std::span<const std::uint8_t> bytes) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (std::uint8_t b : bytes) {
        out.push_back(digits[(b >> 4) & 0xF]);
        out.push_back(digits[b & 0xF]);
    }
    return out;
}

std::vector<std::uint8_t> from_hex(std::string_view hex) {
    if (hex.size() % 2 != 0) return {};
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    std::vector<std::uint8_t> out;
    out.reserve(hex.size() / 2);
    for (std::size_t i = 0; i < hex.size(); i += 2) {
        int hi = nibble(hex[i]);
        int lo = nibble(hex[i + 1]);
        if (hi < 0 || lo < 0) return {};
        out.push_back(static_cast<std::uint8_t>((hi << 4) | lo));
    }
    return out;
}

std::string lower_ext(const std::string& filename) {
    std::string ext = fs::path(filename).extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext;
}

std::string sanitize_filename(const std::string& raw) {
    std::string base = fs::path(raw).filename().string();
    if (base.empty()) base = "document.epub";
    for (char& c : base) {
        if (c == '/' || c == '\\' || c == '\0') c = '_';
    }
    return base;
}

std::string writing_mode_name(WritingMode mode) {
    switch (mode) {
    case WritingMode::VerticalRl: return "vertical-rl";
    case WritingMode::VerticalLr: return "vertical-lr";
    default: return "horizontal-tb";
    }
}

std::string command_kind_name(CommandKind kind) {
    switch (kind) {
    case CommandKind::Text: return "Text";
    case CommandKind::Fill: return "Fill";
    case CommandKind::Image: return "Image";
    case CommandKind::Clip: return "Clip";
    case CommandKind::Restore: return "Restore";
    case CommandKind::Ellipse: return "Ellipse";
    case CommandKind::Svg: return "Svg";
    case CommandKind::FillPath: return "FillPath";
    case CommandKind::StrokePath: return "StrokePath";
    case CommandKind::ClipPath: return "ClipPath";
    case CommandKind::LinearGradient: return "LinearGradient";
    case CommandKind::RadialGradient: return "RadialGradient";
    case CommandKind::ConicGradient: return "ConicGradient";
    case CommandKind::TextShadow: return "TextShadow";
    case CommandKind::BoxShadow: return "BoxShadow";
    case CommandKind::ImageSlice: return "ImageSlice";
    case CommandKind::OpacityBegin: return "OpacityBegin";
    case CommandKind::OpacityEnd: return "OpacityEnd";
    case CommandKind::TextDecoration: return "TextDecoration";
    case CommandKind::TextDecorationShadow: return "TextDecorationShadow";
    }
    return "Other";
}

std::string match_kind_name(TextQuoteMatch match) {
    switch (match) {
    case TextQuoteMatch::Hint: return "Hint";
    case TextQuoteMatch::Exact: return "Exact";
    case TextQuoteMatch::Context: return "Context";
    }
    return "Unknown";
}

void collect_toc_labels(const std::vector<bookcore::epub::NavigationNode>& entries,
                        std::unordered_map<std::string, std::string>& labels) {
    for (const auto& entry : entries) {
        if (entry.href && !entry.href->empty() && !entry.title.empty()) {
            const auto hash = entry.href->find('#');
            const std::string path = hash == std::string::npos ? *entry.href : entry.href->substr(0, hash);
            if (!path.empty() && labels.find(path) == labels.end()) {
                labels.emplace(path, entry.title);
            }
        }
        collect_toc_labels(entry.children, labels);
    }
}

struct LayoutRequest {
    int width = 390;
    int height = 640;
    int fontSize = 0; // 0 = publisher stylesheet
    std::string writingMode = "auto";
    std::string paragraph = "optimized";
    int columns = 1;
    std::string engine = "auto"; // auto | flow | rich
    std::string theme = "publisher"; // publisher | paper | sepia | dark
    std::string activeQuoteHex;
};

struct RenderResult {
    int width = 0;
    int height = 0;
    double paintMs = 0.0;
    int fragmentCount = 0;
    emscripten::val pixels = emscripten::val::null();
};

class PlaygroundEngine {
public:
    PlaygroundEngine() {
        fs::create_directories("/fonts");
        fs::create_directories("/work");
    }

    void registerFont(const std::string& filename, emscripten::val bytesVal, bool prepend) {
        const auto bytes = read_js_bytes(bytesVal);
        if (bytes.empty()) throw std::invalid_argument("Empty font buffer");
        const fs::path target = fs::path("/fonts") / sanitize_filename(filename);
        std::ofstream out(target, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        out.close();

        fonts_.erase(std::remove(fonts_.begin(), fonts_.end(), target), fonts_.end());
        if (prepend) fonts_.insert(fonts_.begin(), target);
        else fonts_.push_back(target);
    }

    std::string loadDocument(const std::string& filename, emscripten::val bytesVal) {
        const auto bytes = read_js_bytes(bytesVal);
        if (bytes.empty()) throw std::invalid_argument("Empty document");

        // Reset previous state cleanly before rewriting /work.
        reset_chapter_state();
        std::error_code ec;
        fs::remove_all("/work", ec);
        fs::create_directories("/work");

        const std::string clean_name = sanitize_filename(filename);
        const fs::path input_path = fs::path("/work") / clean_name;
        {
            std::ofstream out(input_path, std::ios::binary | std::ios::trunc);
            out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        }

        std::string format = "epub";
        const std::string ext = lower_ext(clean_name);
        if (ext == ".mobi" || ext == ".azw" || ext == ".azw3") {
#if BOOKCORE_ENABLE_MOBI
            format = ext.substr(1);
            const fs::path unpacked = "/work/mobi_unpacked";
            fs::create_directories(unpacked);
            const auto res = bookcore::mobi::extract_publication_directory(input_path.string(), unpacked.string());
            if (!res.ok()) {
                throw std::runtime_error("MOBI extraction failed: " + res.message);
            }
            // Look for OPF/EPUB structure or first extracted XHTML/HTML part.
            fs::path resolved_target;
            if (fs::exists(unpacked / "META-INF/container.xml")) {
                resolved_target = unpacked;
            } else {
                // Collect extracted HTML/XHTML parts sorted lexicographically.
                mobi_parts_.clear();
                for (const auto& entry : fs::recursive_directory_iterator(unpacked)) {
                    if (!entry.is_regular_file()) continue;
                    const auto pe = lower_ext(entry.path().filename().string());
                    if (pe == ".xhtml" || pe == ".html" || pe == ".htm") {
                        mobi_parts_.push_back(entry.path());
                    }
                }
                std::sort(mobi_parts_.begin(), mobi_parts_.end());
                if (mobi_parts_.empty()) {
                    throw std::runtime_error("MOBI archive contained no readable HTML parts");
                }
                resolved_target = mobi_parts_.front();
            }
            document_path_ = resolved_target;
#else
            throw std::runtime_error("MOBI support is disabled in this build");
#endif
        } else {
            mobi_parts_.clear();
            if (ext == ".xhtml" || ext == ".html" || ext == ".htm") format = "xhtml";
            document_path_ = input_path;
        }

        // Probe publication metadata / spine / navigation.
        reader_render::Resources probe(document_path_, 0, /*read_navigation=*/true);
        const auto* pub = probe.publication();

        std::ostringstream js;
        js << "{";
        js << "\"format\":" << q(format) << ",";
        js << "\"language\":" << q(probe.language()) << ",";
        js << "\"progression\":" << q(probe.progression() == bookcore::PageProgression::RightToLeft ? "rtl" : "ltr") << ",";

        if (pub) {
            std::string title = pub->metadata.title.empty() ? clean_name : pub->metadata.title;
            js << "\"title\":" << q(title) << ",";
            js << "\"author\":" << q(pub->metadata.author) << ",";
            js << "\"spineCount\":" << pub->spine.size() << ",";
            std::unordered_map<std::string, std::string> toc_labels;
            collect_toc_labels(pub->table_of_contents, toc_labels);

            js << "\"chapters\":[";
            for (std::size_t i = 0; i < pub->spine.size(); ++i) {
                if (i > 0) js << ",";
                const auto& item = pub->spine[i];
                const auto& res = probe.spine_resource(i);
                std::string label;
                if (auto it = toc_labels.find(res.href); it != toc_labels.end()) {
                    label = it->second;
                } else {
                    label = fs::path(res.href).stem().string();
                    if (label.empty()) label = "Chapter " + std::to_string(i + 1);
                }
                js << "{\"index\":" << i
                   << ",\"href\":" << q(res.href)
                   << ",\"title\":" << q(label)
                   << ",\"fixed\":" << (reader_render::uses_fixed_page(item) ? "true" : "false")
                   << "}";
            }
            js << "]";
        } else if (!mobi_parts_.empty()) {
            js << "\"title\":" << q(fs::path(clean_name).stem().string()) << ",";
            js << "\"author\":\"\",";
            js << "\"spineCount\":" << mobi_parts_.size() << ",";
            js << "\"chapters\":[";
            for (std::size_t i = 0; i < mobi_parts_.size(); ++i) {
                if (i > 0) js << ",";
                const std::string name = mobi_parts_[i].filename().string();
                js << "{\"index\":" << i
                   << ",\"href\":" << q(name)
                   << ",\"title\":" << q("Part " + std::to_string(i + 1) + " (" + name + ")")
                   << ",\"fixed\":false}";
            }
            js << "]";
        } else {
            js << "\"title\":" << q(fs::path(clean_name).stem().string()) << ",";
            js << "\"author\":\"\",";
            js << "\"spineCount\":1,";
            js << "\"chapters\":[{\"index\":0,\"href\":" << q(probe.source_path())
               << ",\"title\":" << q(clean_name) << ",\"fixed\":false}]";
        }

        js << "}";
        return js.str();
    }

    std::string layoutChapter(int spineIndex, const LayoutRequest& req) {
        if (document_path_.empty()) throw std::runtime_error("No document loaded");
        if (fonts_.empty()) throw std::runtime_error("No fonts registered");

        const int width = std::clamp(req.width, 240, 2048);
        const int height = std::clamp(req.height, 240, 2048);
        const std::size_t spine = spineIndex < 0 ? 0 : static_cast<std::size_t>(spineIndex);

        reset_chapter_state();
        viewport_w_ = width;
        viewport_h_ = height;

        const fs::path chapter_input = !mobi_parts_.empty()
            ? mobi_parts_.at(std::min(spine, mobi_parts_.size() - 1))
            : document_path_;
        const std::size_t effective_spine = !mobi_parts_.empty() ? 0 : spine;

        const auto t0 = Clock::now();
        resources_ = std::make_unique<reader_render::Resources>(chapter_input, effective_spine, false);
        platform_ = std::make_unique<reader_render::TextPlatform>(*resources_, fonts_, false);
        const std::string chapter_path = resources_->source_path();
        const std::string source = resources_->read(chapter_path);
        if (source.empty()) throw std::runtime_error("Chapter is empty or unreadable");

        // Build optional reader/theme stylesheet.
        std::string css;
        if (req.fontSize > 0) {
            const int fs_px = std::clamp(req.fontSize, 10, 48);
            css += "html, body, p, li, blockquote, dd, dt { font-size:" + std::to_string(fs_px) +
                   "px !important; line-height:1.6 !important; } "
                   "body { margin:0 !important; padding:1.1em !important; } "
                   "img, svg, figure { max-width:100% !important; } ";
        }
        if (req.theme == "paper") {
            css += "html, body { background:#fcfbf8 !important; color:#1d242b !important; } ";
        } else if (req.theme == "sepia") {
            css += "html, body { background:#f4ecd8 !important; color:#3b2f21 !important; } "
                   "a { color:#7a4b20 !important; } ";
        } else if (req.theme == "dark") {
            css += "html, body { background:#16191e !important; color:#dce2ea !important; } "
                   "a { color:#7ab8ff !important; } "
                   "th, td { border-color:#3a424e !important; } ";
        }

        AutoLayoutOptions opts;
        if (req.engine == "flow") opts.engine = LayoutEnginePreference::FlowOnly;
        else if (req.engine == "rich") opts.engine = LayoutEnginePreference::RichOnly;
        else opts.engine = LayoutEnginePreference::Auto;

        opts.reader_styles = css;
        opts.document_language = resources_->language();
        opts.flow.paragraph = (req.paragraph == "greedy") ? ParagraphStrategy::Greedy : ParagraphStrategy::Optimized;

        if (req.writingMode == "horizontal-tb") opts.flow.writing_mode = WritingMode::HorizontalTb;
        else if (req.writingMode == "vertical-rl") opts.flow.writing_mode = WritingMode::VerticalRl;
        else if (req.writingMode == "vertical-lr") opts.flow.writing_mode = WritingMode::VerticalLr;

        if (req.columns >= 2) {
            FlowColumns cols;
            cols.count = static_cast<std::uint32_t>(std::min(req.columns, 3));
            cols.gap = 28.0f;
            cols.fill = ColumnFill::Balance;
            opts.flow.columns = cols;
        }

        const auto layout_res = layout_auto(
            source, chapter_path,
            static_cast<float>(width), static_cast<float>(height),
            *platform_,
            [this](auto id) { return platform_->flow_fonts(id); },
            opts);

        scene_ = layout_res.scene;
        diagnostics_ = layout_res.diagnostics;

        config_ = PaginationConfig{};
        config_.viewport_height = static_cast<float>(height);
        config_.progression = resources_->progression() == bookcore::PageProgression::RightToLeft
            ? PaginationConfig::Progression::RightToLeft
            : PaginationConfig::Progression::LeftToRight;
        config_.first_page_side = config_.progression == PaginationConfig::Progression::RightToLeft
            ? PaginationConfig::PhysicalSide::Left
            : PaginationConfig::PhysicalSide::Right;

        pages_ = paginate_continuous_scene(scene_, config_);
        if (pages_.empty()) {
            PageSlice fallback;
            fallback.source_top = 0.0f;
            fallback.source_bottom = static_cast<float>(height);
            pages_.push_back(fallback);
        }

        text_index_ = std::make_unique<SceneTextIndex>(scene_);
        interaction_index_ = std::make_unique<SceneInteractionIndex>(scene_);
        math_navs_.clear();
        math_navs_.reserve(scene_.math.size());
        for (std::size_t i = 0; i < scene_.math.size(); ++i) {
            math_navs_.emplace_back(scene_, i);
        }

        const double layout_ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();

        // Optional cross-reflow TextQuoteSelector relocation.
        int relocated_page = -1;
        std::string relocated_match;
        std::string relocated_exact;
        if (!req.activeQuoteHex.empty()) {
            const auto quote_bytes = from_hex(req.activeQuoteHex);
            if (const auto quote = deserialize_text_quote_selector(quote_bytes)) {
                const auto resolved = text_index_->resolve_selector_detailed(*quote);
                if (resolved.resolution) {
                    active_selection_ = resolved.resolution->range;
                    active_highlights_ = selection_boxes(scene_, active_selection_->start, active_selection_->end);
                    active_quote_hex_ = req.activeQuoteHex;
                    relocated_match = match_kind_name(resolved.resolution->match);
                    relocated_exact = text_index_->selected_text(active_selection_->start, active_selection_->end);
                    if (!active_highlights_.empty()) {
                        relocated_page = find_page_for_box(active_highlights_.front());
                    }
                }
            }
        }

        // Command kind histogram across scene.
        std::unordered_map<std::string, std::size_t> cmd_hist;
        for (const auto& cmd : scene_.commands) {
            cmd_hist[command_kind_name(cmd.kind)]++;
        }

        std::ostringstream js;
        js << std::fixed << std::setprecision(2);
        js << "{";
        js << "\"engine\":" << q(diagnostics_.engine == ResolvedLayoutEngine::Flow ? "flow" : "rich") << ",";
        js << "\"fallbackReason\":" << q(diagnostics_.fallback_reason) << ",";
        js << "\"writingMode\":" << q(writing_mode_name(diagnostics_.writing_mode)) << ",";
        js << "\"pageCount\":" << pages_.size() << ",";
        js << "\"commandCount\":" << scene_.commands.size() << ",";
        js << "\"textNodeCount\":" << scene_.text_nodes.size() << ",";
        js << "\"mathCount\":" << scene_.math.size() << ",";
        js << "\"linkCount\":" << interaction_index_->link_count() << ",";
        js << "\"layoutMs\":" << layout_ms << ",";
        js << "\"relocatedPage\":" << relocated_page << ",";
        js << "\"relocatedMatch\":" << q(relocated_match) << ",";
        js << "\"relocatedExact\":" << q(relocated_exact) << ",";
        js << "\"commandBreakdown\":{";
        bool first = true;
        for (const auto& [k, v] : cmd_hist) {
            if (!first) js << ",";
            first = false;
            js << q(k) << ":" << v;
        }
        js << "}}";
        return js.str();
    }

    RenderResult renderPage(int pageIndex) {
        if (!resources_ || !platform_ || pages_.empty()) {
            throw std::runtime_error("No chapter laid out");
        }
        const std::size_t idx = static_cast<std::size_t>(
            std::clamp(pageIndex, 0, static_cast<int>(pages_.size()) - 1));

        const auto t0 = Clock::now();
        const PageComposition comp = compose_page(scene_, pages_[idx], config_);
        Painter painter(viewport_w_, viewport_h_, *resources_, *platform_);

        std::vector<Box> highlights = active_highlights_;
        if (math_highlight_) highlights.push_back(*math_highlight_);
        if (!search_highlights_.empty()) {
            highlights.insert(highlights.end(), search_highlights_.begin(), search_highlights_.end());
        }

        painter.paint(scene_, comp, highlights);
        const auto raster = painter.pixels();
        const double paint_ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();

        const std::size_t px_count = static_cast<std::size_t>(raster.width) * static_cast<std::size_t>(raster.height);
        rgba_buffer_.resize(px_count * 4);
        for (std::size_t i = 0; i < px_count; ++i) {
            const std::uint32_t argb = raster.pixels[i];
            const std::uint8_t a = static_cast<std::uint8_t>((argb >> 24) & 0xFF);
            std::uint8_t r = static_cast<std::uint8_t>((argb >> 16) & 0xFF);
            std::uint8_t g = static_cast<std::uint8_t>((argb >> 8) & 0xFF);
            std::uint8_t b = static_cast<std::uint8_t>(argb & 0xFF);
            if (a > 0 && a < 255) {
                r = static_cast<std::uint8_t>(std::min<int>(255, (r * 255 + a / 2) / a));
                g = static_cast<std::uint8_t>(std::min<int>(255, (g * 255 + a / 2) / a));
                b = static_cast<std::uint8_t>(std::min<int>(255, (b * 255 + a / 2) / a));
            }
            rgba_buffer_[i * 4 + 0] = r;
            rgba_buffer_[i * 4 + 1] = g;
            rgba_buffer_[i * 4 + 2] = b;
            rgba_buffer_[i * 4 + 3] = a;
        }

        RenderResult out;
        out.width = raster.width;
        out.height = raster.height;
        out.paintMs = paint_ms;
        out.fragmentCount = static_cast<int>(comp.fragments.size());
        out.pixels = emscripten::val(emscripten::typed_memory_view(rgba_buffer_.size(), rgba_buffer_.data()));
        return out;
    }

    std::string hitTest(int pageIndex, float x, float y) {
        if (!text_index_ || !interaction_index_ || pages_.empty()) return "{\"kind\":\"none\"}";
        const auto pt = page_to_scene(pageIndex, x, y);
        if (!pt) return "{\"kind\":\"none\"}";
        const float sx = pt->first;
        const float sy = pt->second;

        // 1. Check MathML operands first (great interactive inspection for formulas!).
        for (std::size_t mi = 0; mi < math_navs_.size(); ++mi) {
            if (auto visit_num = math_navs_[mi].hit_test(sx, sy)) {
                const auto& visit = math_navs_[mi].visits()[*visit_num - 1];
                math_highlight_ = visit.bounds;
                active_selection_.reset();
                active_highlights_.clear();
                active_quote_hex_.clear();
                const std::string src_text = text_index_->selected_text(visit.source.start, visit.source.end);
                std::ostringstream js;
                js << std::fixed << std::setprecision(1);
                js << "{\"kind\":\"math\""
                   << ",\"expressionIndex\":" << mi
                   << ",\"visitNumber\":" << *visit_num
                   << ",\"role\":" << q(math_role_name(visit.role))
                   << ",\"operand\":" << q(math_operand_name(visit.operand))
                   << ",\"row\":" << visit.row
                   << ",\"column\":" << visit.column
                   << ",\"sourceText\":" << q(src_text)
                   << ",\"node\":" << visit.source.start.node
                   << ",\"offset\":" << visit.source.start.offset
                   << ",\"box\":{\"x\":" << visit.bounds.x << ",\"y\":" << visit.bounds.y
                   << ",\"w\":" << visit.bounds.width << ",\"h\":" << visit.bounds.height << "}"
                   << "}";
                return js.str();
            }
        }

        // 2. Check links (e.g. footnote callouts & return links).
        if (auto link = interaction_index_->hit_test_link(sx, sy)) {
            int target_page = -1;
            if (!link->href.empty() && link->href[0] == '#') {
                if (auto anchor = interaction_index_->element_anchor(link->href.substr(1))) {
                    target_page = find_page_for_box(anchor->bounds);
                }
            }
            std::ostringstream js;
            js << "{\"kind\":\"link\""
               << ",\"href\":" << q(link->href)
               << ",\"targetPage\":" << target_page
               << "}";
            return js.str();
        }

        // 3. Check text hit + UAX #29 word selection + portable TextQuoteSelector capture.
        if (auto hit = text_index_->hit_test(sx, sy, 18.0f)) {
            TextRange range{hit->cluster_begin, hit->cluster_end};
            if (auto word = text_index_->word_range(hit->cluster_begin, hit->cluster_end)) {
                range = *word;
            }
            return commit_text_selection(range);
        }

        math_highlight_.reset();
        return "{\"kind\":\"none\"}";
    }

    std::string selectDrag(int pageIndex, float x1, float y1, float x2, float y2) {
        if (!text_index_ || pages_.empty()) return "{\"kind\":\"none\"}";
        const auto p1 = page_to_scene(pageIndex, x1, y1);
        const auto p2 = page_to_scene(pageIndex, x2, y2);
        if (!p1 || !p2) return "{\"kind\":\"none\"}";

        const auto h1 = text_index_->hit_test(p1->first, p1->second, 24.0f);
        const auto h2 = text_index_->hit_test(p2->first, p2->second, 24.0f);
        if (!h1 || !h2) return "{\"kind\":\"none\"}";

        auto key = [](TextAnchor a) { return std::pair{a.node, a.offset}; };
        TextAnchor start = h1->cluster_begin;
        TextAnchor end = h2->cluster_end;
        if (key(h2->cluster_begin) < key(h1->cluster_begin)) {
            start = h2->cluster_begin;
            end = h1->cluster_end;
        }
        if (key(end) <= key(start)) {
            if (auto w = text_index_->word_range(h1->cluster_begin, h1->cluster_end)) {
                return commit_text_selection(*w);
            }
            return "{\"kind\":\"none\"}";
        }
        return commit_text_selection(TextRange{start, end});
    }

    std::string searchText(const std::string& query) {
        search_highlights_.clear();
        if (!text_index_ || query.empty()) {
            return "{\"count\":0,\"firstPage\":-1}";
        }
        const auto matches = text_index_->find_text(query, 128);
        int first_page = -1;
        for (const auto& m : matches) {
            const auto boxes = selection_boxes(scene_, m.start, m.end);
            if (!boxes.empty()) {
                if (first_page < 0) first_page = find_page_for_box(boxes.front());
                search_highlights_.insert(search_highlights_.end(), boxes.begin(), boxes.end());
            }
        }
        std::ostringstream js;
        js << "{\"count\":" << matches.size() << ",\"firstPage\":" << first_page << "}";
        return js.str();
    }

    void clearSelection() {
        active_selection_.reset();
        active_highlights_.clear();
        active_quote_hex_.clear();
        math_highlight_.reset();
        search_highlights_.clear();
    }

    std::string inspectPage(int pageIndex) {
        if (pages_.empty()) return "{}";
        const std::size_t idx = static_cast<std::size_t>(
            std::clamp(pageIndex, 0, static_cast<int>(pages_.size()) - 1));
        const PageComposition comp = compose_page(scene_, pages_[idx], config_);

        std::ostringstream js;
        js << std::fixed << std::setprecision(1);
        js << "{";
        js << "\"pageIndex\":" << idx << ",";
        js << "\"width\":" << comp.width << ",";
        js << "\"height\":" << comp.height << ",";
        js << "\"sceneWidth\":" << scene_.width << ",";
        js << "\"sceneHeight\":" << scene_.height << ",";
        js << "\"fragments\":[";
        for (std::size_t i = 0; i < comp.fragments.size(); ++i) {
            if (i > 0) js << ",";
            const auto& f = comp.fragments[i];
            js << "{\"kind\":" << static_cast<int>(f.kind)
               << ",\"src\":{\"x\":" << f.source.x << ",\"y\":" << f.source.y
               << ",\"w\":" << f.source.width << ",\"h\":" << f.source.height << "}"
               << ",\"dst\":{\"x\":" << f.destination.x << ",\"y\":" << f.destination.y
               << ",\"w\":" << f.destination.width << ",\"h\":" << f.destination.height << "}}";
        }
        js << "],\"fontsLoaded\":[";
        for (std::size_t i = 0; i < fonts_.size(); ++i) {
            if (i > 0) js << ",";
            js << q(fonts_[i].filename().string());
        }
        js << "]}";
        return js.str();
    }

private:
    void reset_chapter_state() {
        math_navs_.clear();
        text_index_.reset();
        interaction_index_.reset();
        pages_.clear();
        scene_ = Scene{};
        diagnostics_ = LayoutDiagnostics{};
        platform_.reset();
        resources_.reset();
        active_selection_.reset();
        active_highlights_.clear();
        active_quote_hex_.clear();
        math_highlight_.reset();
        search_highlights_.clear();
    }

    std::optional<std::pair<float, float>> page_to_scene(int pageIndex, float x, float y) const {
        if (pages_.empty()) return std::nullopt;
        const std::size_t idx = static_cast<std::size_t>(
            std::clamp(pageIndex, 0, static_cast<int>(pages_.size()) - 1));
        const PageComposition comp = compose_page(scene_, pages_[idx], config_);
        for (auto it = comp.fragments.rbegin(); it != comp.fragments.rend(); ++it) {
            const auto& f = *it;
            if (f.source_scene != 0) continue;
            if (x >= f.destination.x && x <= f.destination.x + f.destination.width &&
                y >= f.destination.y && y <= f.destination.y + f.destination.height) {
                return std::pair{
                    f.source.x + (x - f.destination.x),
                    f.source.y + (y - f.destination.y)
                };
            }
        }
        return std::nullopt;
    }

    int find_page_for_box(const Box& box) const {
        const float cx = box.x + box.width * 0.5f;
        const float cy = box.y + box.height * 0.5f;
        for (std::size_t i = 0; i < pages_.size(); ++i) {
            const PageComposition comp = compose_page(scene_, pages_[i], config_);
            for (const auto& f : comp.fragments) {
                if (f.source_scene != 0) continue;
                if (cx >= f.source.x && cx <= f.source.x + f.source.width &&
                    cy >= f.source.y && cy <= f.source.y + f.source.height) {
                    return static_cast<int>(i);
                }
            }
        }
        return 0;
    }

    std::string commit_text_selection(TextRange range) {
        math_highlight_.reset();
        active_selection_ = range;
        active_highlights_ = selection_boxes(scene_, range.start, range.end);
        const std::string exact = text_index_->selected_text(range.start, range.end);

        std::string prefix, suffix;
        active_quote_hex_.clear();
        if (auto sel = text_index_->capture_selector(range, 48, 2048)) {
            prefix = sel->start.prefix;
            suffix = sel->end.suffix;
            const auto serialized = serialize_text_quote_selector(*sel);
            active_quote_hex_ = to_hex(serialized);
        }

        std::ostringstream js;
        js << "{\"kind\":\"text\""
           << ",\"exact\":" << q(exact)
           << ",\"prefix\":" << q(prefix)
           << ",\"suffix\":" << q(suffix)
           << ",\"node\":" << range.start.node
           << ",\"offset\":" << range.start.offset
           << ",\"endNode\":" << range.end.node
           << ",\"endOffset\":" << range.end.offset
           << ",\"boxCount\":" << active_highlights_.size()
           << ",\"quoteHex\":" << q(active_quote_hex_)
           << "}";
        return js.str();
    }

    std::vector<fs::path> fonts_;
    fs::path document_path_;
    std::vector<fs::path> mobi_parts_;

    std::unique_ptr<reader_render::Resources> resources_;
    std::unique_ptr<reader_render::TextPlatform> platform_;
    Scene scene_;
    LayoutDiagnostics diagnostics_;
    PaginationConfig config_;
    std::vector<PageSlice> pages_;
    std::unique_ptr<SceneTextIndex> text_index_;
    std::unique_ptr<SceneInteractionIndex> interaction_index_;
    std::vector<MathNavigator> math_navs_;

    int viewport_w_ = 390;
    int viewport_h_ = 640;
    std::vector<std::uint8_t> rgba_buffer_;

    std::optional<TextRange> active_selection_;
    std::vector<Box> active_highlights_;
    std::string active_quote_hex_;
    std::optional<Box> math_highlight_;
    std::vector<Box> search_highlights_;
};

} // namespace

EMSCRIPTEN_BINDINGS(reader_core_playground) {
    emscripten::value_object<LayoutRequest>("LayoutRequest")
        .field("width", &LayoutRequest::width)
        .field("height", &LayoutRequest::height)
        .field("fontSize", &LayoutRequest::fontSize)
        .field("writingMode", &LayoutRequest::writingMode)
        .field("paragraph", &LayoutRequest::paragraph)
        .field("columns", &LayoutRequest::columns)
        .field("engine", &LayoutRequest::engine)
        .field("theme", &LayoutRequest::theme)
        .field("activeQuoteHex", &LayoutRequest::activeQuoteHex);

    emscripten::value_object<RenderResult>("RenderResult")
        .field("width", &RenderResult::width)
        .field("height", &RenderResult::height)
        .field("paintMs", &RenderResult::paintMs)
        .field("fragmentCount", &RenderResult::fragmentCount)
        .field("pixels", &RenderResult::pixels);

    emscripten::class_<PlaygroundEngine>("PlaygroundEngine")
        .constructor<>()
        .function("registerFont", &PlaygroundEngine::registerFont)
        .function("loadDocument", &PlaygroundEngine::loadDocument)
        .function("layoutChapter", &PlaygroundEngine::layoutChapter)
        .function("renderPage", &PlaygroundEngine::renderPage)
        .function("hitTest", &PlaygroundEngine::hitTest)
        .function("selectDrag", &PlaygroundEngine::selectDrag)
        .function("searchText", &PlaygroundEngine::searchText)
        .function("clearSelection", &PlaygroundEngine::clearSelection)
        .function("inspectPage", &PlaygroundEngine::inspectPage);
}
