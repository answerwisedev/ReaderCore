#include "book/core/epub_publication.h"
#include "book/core/html_document.h"
#include "book/core/html_interaction.h"
#include "book/core/html_pagination.h"
#include "reader/domain/record_merge.h"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace {

// 1. Minimal in-memory ResourceProvider (production apps back this with a ZIP reader or filesystem).
class MemoryResourceProvider final : public bookcore::ResourceProvider {
public:
    std::unordered_map<std::string, std::string> files;

    [[nodiscard]] std::optional<bookcore::ResourceInfo> describe(
        std::string_view href) const override {
        auto it = files.find(std::string(href));
        if (it == files.end()) return std::nullopt;
        bookcore::ResourceInfo info;
        info.id.href = it->first;
        info.byte_size = it->second.size();
        info.seekable = true;
        return info;
    }

    bool read(std::string_view href,
              const bookcore::ResourceReadCallback& callback) override {
        auto it = files.find(std::string(href));
        if (it == files.end()) return false;
        const auto* ptr = reinterpret_cast<const std::uint8_t*>(it->second.data());
        return callback(bookcore::ResourceChunk(ptr, it->second.size()));
    }
};

// 2. Minimal width-only Platform host for HTML/CSS layout.
//    Production hosts back `font()`/`measure()`/`shape()` with BookCore's
//    HarfBuzz+FreeType `TextEngine` (`book/core/text_engine.h`) or native platform fonts.
class DemoPlatform final : public bookcore::html::Platform {
public:
    std::unordered_map<std::string, std::string> stylesheets;
    std::unordered_map<std::uint32_t, float> font_sizes;
    std::uint32_t next_font_id = 1;

    void font_face(const bookcore::html::FontFace&) override {}

    bookcore::html::Font font(const std::vector<std::string>&, float size, int, bool,
                              int, float, const std::vector<bookcore::html::FontFeature>&) override {
        const std::uint32_t id = next_font_id++;
        font_sizes[id] = size;
        return {id, size * 0.8f, size * 0.2f, size * 0.5f, size * 0.55f};
    }

    float measure(const std::string& text, std::uint32_t font_id) override {
        const float px = font_sizes.count(font_id) ? font_sizes[font_id] : 16.0f;
        // Approximate advance for demo purposes; real hosts shape UTF-8 via TextEngine.
        return static_cast<float>(text.size()) * px * 0.52f;
    }

    std::string resolve(const std::string& reference, const std::string& base) override {
        if (reference.find("://") != std::string::npos || reference.empty()) return reference;
        const auto slash = base.rfind('/');
        return slash == std::string::npos ? reference : base.substr(0, slash + 1) + reference;
    }

    std::string read_css(const std::string& path) override {
        auto it = stylesheets.find(path);
        return it == stylesheets.end() ? std::string{} : it->second;
    }

    bookcore::html::Box image_size(const std::string&) override { return {}; }
};

const char* command_kind_name(bookcore::html::CommandKind kind) {
    using K = bookcore::html::CommandKind;
    switch (kind) {
        case K::Text: return "Text";
        case K::Fill: return "Fill";
        case K::Image: return "Image";
        case K::Clip: return "Clip";
        case K::Restore: return "Restore";
        case K::Svg: return "Svg";
        case K::TextDecoration: return "TextDecoration";
        default: return "Other";
    }
}

}  // namespace

int main() {
    // -------------------------------------------------------------------------
    // Step 1: Parse an EPUB 3 package via ResourceProvider
    // -------------------------------------------------------------------------
    MemoryResourceProvider epub_files;
    epub_files.files["META-INF/container.xml"] = R"(<?xml version="1.0" encoding="UTF-8"?>
<container version="1.0" xmlns="urn:oasis:names:tc:opendocument:xmlns:container">
  <rootfiles>
    <rootfile full-path="OEBPS/package.opf" media-type="application/oebps-package+xml"/>
  </rootfiles>
</container>)";

    epub_files.files["OEBPS/package.opf"] = R"(<?xml version="1.0" encoding="UTF-8"?>
<package xmlns="http://www.idpf.org/2007/opf" version="3.0" unique-identifier="uid">
  <metadata xmlns:dc="http://purl.org/dc/elements/1.1/">
    <dc:identifier id="uid">urn:uuid:12345678-1234-1234-1234-123456789abc</dc:identifier>
    <dc:title>ReaderCore Quickstart Sample</dc:title>
    <dc:creator>AnswerWise</dc:creator>
    <dc:language>en</dc:language>
  </metadata>
  <manifest>
    <item id="nav" href="nav.xhtml" media-type="application/xhtml+xml" properties="nav"/>
    <item id="css" href="style.css" media-type="text/css"/>
    <item id="ch1" href="ch1.xhtml" media-type="application/xhtml+xml"/>
  </manifest>
  <spine>
    <itemref idref="ch1"/>
  </spine>
</package>)";

    epub_files.files["OEBPS/nav.xhtml"] = R"(<?xml version="1.0" encoding="UTF-8"?>
<html xmlns="http://www.w3.org/1999/xhtml" xmlns:epub="http://www.idpf.org/2007/ops">
  <body><nav epub:type="toc"><ol><li><a href="ch1.xhtml">Chapter I</a></li></ol></nav></body>
</html>)";

    epub_files.files["OEBPS/style.css"] =
        "body { font-family: serif; font-size: 18px; line-height: 1.6; margin: 16px; }\n"
        "h1 { font-size: 26px; margin-bottom: 16px; }\n";

    epub_files.files["OEBPS/ch1.xhtml"] = R"(<?xml version="1.0" encoding="UTF-8"?>
<html xmlns="http://www.w3.org/1999/xhtml" lang="en">
  <head><link rel="stylesheet" href="style.css"/></head>
  <body>
    <h1 id="ch1-title">Chapter I</h1>
    <p>It is a truth universally acknowledged, that a portable C++20 layout engine
       in possession of clean boundaries, must be free of WebView overhead.</p>
    <p>ReaderCore lays out HTML and CSS into a host-neutral display list, slices
       that continuous scene into physical pages without reshaping glyphs, and
       resolves durable text-quote selectors for cross-device annotations.</p>
  </body>
</html>)";

    const auto pub = bookcore::epub::open_publication(epub_files);
    std::cout << "[EPUB] Title: " << pub.metadata.title
              << " | Author: " << pub.metadata.author
              << " | Spine items: " << pub.spine.size()
              << " | TOC entries: " << pub.table_of_contents.size() << "\n";

    // -------------------------------------------------------------------------
    // Step 2: Layout chapter XHTML, paginate into physical pages, inspect scene
    // -------------------------------------------------------------------------
    DemoPlatform platform;
    platform.stylesheets["OEBPS/style.css"] = epub_files.files["OEBPS/style.css"];

    const std::string& chapter_href = pub.spine.front().href;
    const auto scene = bookcore::html::layout(
        epub_files.files[chapter_href],
        chapter_href,
        /*viewport_width=*/360.0f,
        /*viewport_height=*/240.0f,
        platform,
        /*reader_styles=*/"",
        pub.metadata.language);

    bookcore::html::PaginationConfig page_cfg;
    page_cfg.viewport_height = 240.0f;
    page_cfg.inset_top = 12.0f;
    page_cfg.inset_bottom = 12.0f;
    const auto pages = bookcore::html::paginate_continuous_scene(scene, page_cfg);

    std::cout << "[Layout] Scene: " << scene.width << "x" << scene.height
              << " px | Commands: " << scene.commands.size()
              << " | Pages: " << pages.size() << "\n";

    if (!pages.empty()) {
        const auto composed = bookcore::html::compose_page(scene, pages.front(), page_cfg);
        std::cout << "[Page 1] Source Y: [" << pages.front().source_top
                  << ", " << pages.front().source_bottom << "] | Fragments: "
                  << composed.fragments.size() << "\n";
    }

    // Print first 5 paint commands that a host renderer would draw
    std::size_t shown = 0;
    for (const auto& cmd : scene.commands) {
        if (shown++ >= 5) break;
        std::cout << "  cmd[" << shown << "] " << command_kind_name(cmd.kind)
                  << " box=(" << cmd.box.x << "," << cmd.box.y << ","
                  << cmd.box.width << "x" << cmd.box.height << ")";
        if (!cmd.text.empty()) std::cout << " text=\"" << cmd.text << "\"";
        std::cout << "\n";
    }

    // -------------------------------------------------------------------------
    // Step 3: Search text & round-trip a portable TextQuoteSelector anchor
    // -------------------------------------------------------------------------
    bookcore::html::SceneTextIndex text_index(scene);
    const auto matches = text_index.find_text("host-neutral display list");
    if (!matches.empty()) {
        const auto selector = text_index.capture_selector(matches.front());
        if (selector) {
            const auto wire = bookcore::html::serialize_text_quote_selector(*selector);
            const auto restored = bookcore::html::deserialize_text_quote_selector(wire);
            const auto resolved = restored ? text_index.resolve_selector(*restored) : std::nullopt;
            if (resolved) {
                const auto boxes = text_index.selection_geometry(
                    resolved->range.start, resolved->range.end);
                std::cout << "[Anchor] Matched \"" << selector->exact << "\" ("
                          << wire.size() << " wire bytes) -> " << boxes.size()
                          << " highlight box(es)\n";
            }
        }
    }

    // -------------------------------------------------------------------------
    // Step 4: Three-way sync record merge (C++ API & C ABI)
    // -------------------------------------------------------------------------
    const std::string merged = reader::domain::merge_record(
        R"({"progress":0.25,"chapter":1,"operate":{"type":"UPDATE","time":100}})",
        R"({"progress":0.42,"chapter":1,"operate":{"type":"UPDATE","time":120}})",
        R"({"progress":0.25,"chapter":1,"bookmark":true,"operate":{"type":"UPDATE","time":110}})");
    std::cout << "[Sync Merge] " << merged << "\n";

    return 0;
}
