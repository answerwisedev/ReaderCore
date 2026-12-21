#include "book/core/reader.h"
#include "book/core/html_interaction.h"
#include "book/core/text_engine.h"

#include <cassert>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace bookcore::html;
using bookcore::WritingMode;

struct Cancelled {};

struct TestPlatform final : Platform {
    std::uint32_t next_id = 1;
    bool cancelled = false;
    void check_cancelled() const override { if (cancelled) throw Cancelled{}; }
    void font_face(const FontFace&) override {}
    Font font(const std::vector<std::string>&, float size, int, bool, int, float,
              const std::vector<FontFeature>&) override {
        return {next_id++, size * 0.8f, size * 0.2f, size * 0.5f, size * 0.5f};
    }
    float measure(const std::string& text, std::uint32_t) override {
        return static_cast<float>(text.size()) * 8.f;
    }
    std::string resolve(const std::string& ref, const std::string&) override { return ref; }
    std::string read_css(const std::string&) override { return {}; }
    Box image_size(const std::string&) override { return {0, 0, 64, 64}; }
};

} // namespace

int main(int argc, char** argv) {
    assert(argc == 2);
    std::ifstream file(argv[1], std::ios::binary);
    assert(file);
    const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(file), {}};
    bookcore::text::TextEngine engine;
    const auto face = engine.load_font(bytes);
    const FlowFontResolver resolve = [&](std::uint32_t) {
        return FlowFonts{{face}, {GlyphFont{"FieldJP", 0, 400, false, {}}}};
    };

    {
        namespace api = bookcore::reader;
        TestPlatform host;
        api::Options options;
        bool called = false;
        options.fonts = [&](uint32_t id,const Scene& seed) {
            called = true;
            assert(!seed.text_nodes.empty());
            return resolve(id);
        };
        const auto rich = api::layout("<style>.unused{writing-mode:vertical-rl}body{column-count:2}</style>"
            "<body><p>plain</p><div style='display:none'><math><mi>x</mi></math></div></body>",
            "plain.xhtml",300,480,host,options);
        assert(rich.diagnostics.engine == api::Engine::Rich && !called);
        assert(rich.diagnostics.requested.columns && !rich.diagnostics.requested.math);
        // Text nodes keep default column properties; ordinary text must not
        // report a multi-column request (regression: every text node did).
        for (const char* plain : {"<body><p></p></body>", "<body><p>plain English text</p></body>",
                                  "<body><p>普通中文正文</p></body>"}) {
            const auto single = api::layout(plain,"single.xhtml",300,480,host);
            assert(!single.diagnostics.requested.columns);
        }
        const auto authored = api::layout("<body><div style='column-count:2'><p>a</p><p>b</p></div></body>",
            "columns.xhtml",300,480,host);
        assert(authored.diagnostics.requested.columns);
        const auto by_width = api::layout("<body style='column-width:10em'><p>a</p></body>",
            "width.xhtml",300,480,host);
        assert(by_width.diagnostics.requested.columns);
        const std::string doc = "<style>html,body{writing-mode:vertical-lr}</style><body><p>春</p></body>";
        const auto pending = api::layout(doc,"vertical.xhtml",300,480,host);
        assert(pending.diagnostics.needs_fonts && pending.diagnostics.requested.vertical_lr);
        const auto vertical = api::layout(doc,"vertical.xhtml",300,480,host,options);
        assert(called && vertical.diagnostics.engine == api::Engine::Flow);
        options.fonts = [](uint32_t,const Scene&) -> FlowFonts { throw FlowUnsupported("no font"); };
        const auto rejected = api::layout(doc,"vertical.xhtml",300,480,host,options);
        assert(rejected.diagnostics.engine==api::Engine::Rich && !rejected.diagnostics.fallback.empty());
        assert(std::find(rejected.scene.warnings.begin(),rejected.scene.warnings.end(),
                         rejected.diagnostics.fallback)==rejected.scene.warnings.end());
    }

    {
        TestPlatform host;
        bookcore::reader::Options options;
        options.project_fixed = true;
        options.fixed_media = "application/xhtml+xml";
        const auto projected = bookcore::reader::layout(
            "<html><head><meta name='viewport' content='width=600,height=400'/></head>"
            "<body><a href='next.xhtml'>next</a></body></html>","page.xhtml",300,400,host,options);
        assert(projected.diagnostics.engine == bookcore::reader::Engine::Fixed);
        assert(!projected.placement && projected.scene.width==300 && projected.scene.height==400);
        assert(!projected.scene.links.empty() && projected.scene.links.front().bounds.y>=100);
    }
    // 1. Flow-eligible chapters (including vertical-rl + ruby + backgrounds) resolve to Flow.
    {
        TestPlatform host;
        const std::string doc =
            "<style>html{writing-mode:vertical-rl}body,p{margin:0;font:16px/22px serif;background:#fafafa}</style>"
            "<body><p>縦組<ruby>春<rt>はる</rt></ruby>の朝</p></body>";
        const auto res = layout_auto(doc, "v.xhtml", 240, 240, host, resolve);
        assert(res.diagnostics.engine == ResolvedLayoutEngine::Flow);
        assert(res.diagnostics.fallback_reason.empty());
        assert(res.diagnostics.writing_mode == WritingMode::VerticalRl);
        assert(!res.scene.commands.empty());
    }

    // 2. Unsupported Flow construct (position: absolute) falls back to Rich with diagnostics.
    {
        TestPlatform host;
        const std::string doc =
            "<style>body,p{margin:0;font:16px/20px serif}</style>"
            "<body><p style='position:absolute;top:10px;left:10px'>Floating badge</p><p>Body line</p></body>";
        const auto res = layout_auto(doc, "abs.xhtml", 240, 240, host, resolve);
        assert(res.diagnostics.engine == ResolvedLayoutEngine::Rich);
        assert(!res.diagnostics.fallback_reason.empty());
        const SceneTextIndex idx(res.scene);
        assert(idx.find_text("Floating badge").size() == 1);
        assert(idx.find_text("Body line").size() == 1);

        // FlowOnly still throws explicitly.
        bool threw = false;
        try {
            AutoLayoutOptions opt;
            opt.engine = LayoutEnginePreference::FlowOnly;
            (void)layout_auto(doc, "abs.xhtml", 240, 240, host, resolve, opt);
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        assert(threw);

        // try_open_flow reports unsupported cleanly without throwing.
        const auto probe = try_open_flow(doc, "abs.xhtml", 240, 240, host, resolve);
        assert(!probe.supported() && probe.rich_eligible && !probe.fallback_reason.empty());
    }

    // 3. Nested table triggers automatic Rich fallback; simple table stays in Flow.
    {
        TestPlatform host;
        const std::string nested =
            "<body><table><tr><td><table><tr><td>Inner</td></tr></table></td></tr></table></body>";
        const auto res = layout_auto(nested, "nested-table.xhtml", 300, 300, host, resolve);
        assert(res.diagnostics.engine == ResolvedLayoutEngine::Rich);
        assert(!res.diagnostics.fallback_reason.empty());
        assert(SceneTextIndex(res.scene).find_text("Inner").size() == 1);
    }

    // 4. RichOnly bypasses Flow directly with no fallback reason.
    {
        TestPlatform host;
        AutoLayoutOptions opt;
        opt.engine = LayoutEnginePreference::RichOnly;
        const auto res = layout_auto("<body><p>Plain prose</p></body>", "plain.xhtml", 240, 240, host, resolve, opt);
        assert(res.diagnostics.engine == ResolvedLayoutEngine::Rich);
        assert(res.diagnostics.fallback_reason.empty());
        assert(SceneTextIndex(res.scene).find_text("Plain prose").size() == 1);
    }

    // 5. Host cancellation propagates directly without triggering Rich fallback.
    {
        TestPlatform host;
        host.cancelled = true;
        bool cancelled = false;
        try {
            (void)layout_auto("<body><p>Text</p></body>", "cancel.xhtml", 240, 240, host, resolve);
        } catch (const Cancelled&) {
            cancelled = true;
        }
        assert(cancelled);
    }

    // Auto and the probe must propagate bad options and resource limits.
    {
        TestPlatform host;
        AutoLayoutOptions bad;
        bad.flow.columns = FlowColumns{};
        bad.flow.columns->count = 65;
        for (bool probe : {false, true}) {
            bool rejected = false;
            try {
                if (probe) (void)try_open_flow("<p>A</p>", "a", 200, 300, host, resolve, bad.flow);
                else (void)layout_auto("<p>A</p>", "a", 200, 300, host, resolve, bad);
            } catch (const std::invalid_argument&) { rejected = true; }
            assert(rejected);
            const FlowFontResolver limited = [](std::uint32_t) -> FlowFonts {
                throw std::length_error("font budget");
            };
            bool limited_out = false;
            try {
                if (probe) {
                    auto r = try_open_flow("<p>A</p>", "a", 200, 300, host, limited);
                    assert(r.supported());
                    (void)r.cursor->finish();
                } else (void)layout_auto("<p>A</p>", "a", 200, 300, host, limited);
            } catch (const std::length_error& e) { limited_out = std::string(e.what()) == "font budget"; }
            assert(limited_out);
        }
    }

    {
        TestPlatform host;
        // The first unsupported node precedes a vertical sibling.
        const std::string mixed = "<p style='position:absolute'>A</p>"
                                  "<p style='writing-mode:vertical-lr'>B</p>";
        const auto r = try_open_flow(mixed, "mixed", 220, 330, host, resolve);
        assert(!r.supported() && !r.rich_eligible);
        bool rejected = false;
        try { (void)layout_auto(mixed, "mixed", 220, 330, host, resolve); }
        catch (const FlowUnsupported& e) { rejected = !e.rich_eligible; }
        assert(rejected);
        const std::string tight = "<p style='padding:0 200px'>A</p>";
        for (bool probe : {false, true}) {
            bool limited = false;
            try {
                if (probe) (void)try_open_flow(tight, "tight", 200, 300, host, resolve);
                else (void)layout_auto(tight, "tight", 200, 300, host, resolve);
            } catch (const std::length_error&) { limited = true; }
            assert(limited);
        }
    }

    return 0;
}
