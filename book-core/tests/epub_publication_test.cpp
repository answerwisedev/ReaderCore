#include "book/core/epub_publication.h"

#include <cassert>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace {

class MemoryResources final : public bookcore::ResourceProvider {
public:
    std::map<std::string, std::string> files;
    std::vector<std::string> reads;

    std::optional<bookcore::ResourceInfo> describe(
        std::string_view href) const override {
        const auto found = files.find(std::string(href));
        if (found == files.end()) return std::nullopt;
        return bookcore::ResourceInfo{{found->first, "application/xml"},
            bookcore::ResourceType::Text, found->second.size(), true};
    }

    bool read(std::string_view href,
              const bookcore::ResourceReadCallback& callback) override {
        const auto found = files.find(std::string(href));
        if (found == files.end()) return false;
        reads.emplace_back(href);
        const auto bytes = std::span(
            reinterpret_cast<const std::uint8_t*>(found->second.data()),
            found->second.size());
        return callback(bytes);
    }
};

std::string container() {
    return R"XML(<?xml version="1.0"?>
      <container xmlns="urn:oasis:names:tc:opendocument:xmlns:container">
        <rootfiles><rootfile full-path="OPS/package.opf"/></rootfiles>
      </container>)XML";
}

void expect_target(const bookcore::epub::NavigationNode& node,
                   std::string_view resource, std::string_view fragment = {}) {
    assert(node.target);
    assert(node.target->resource == resource);
    assert(node.target->fragment == fragment);
}

void epub3_navigation_is_lazy_and_normalized() {
    MemoryResources resources;
    resources.files["META-INF/container.xml"] = container();
    resources.files["OPS/package.opf"] = R"XML(
      <package xmlns="http://www.idpf.org/2007/opf"
               xmlns:dc="http://purl.org/dc/elements/1.1/"
               unique-identifier="uid" version="3.0">
        <metadata><dc:title>A &amp; B</dc:title><dc:title>副标题</dc:title>
          <dc:language>zh-CN</dc:language><dc:language>en</dc:language>
          <dc:identifier id="other">wrong</dc:identifier>
          <dc:identifier id="uid">urn:test:1</dc:identifier><dc:creator>作<em>者</em>甲</dc:creator>
          <dc:creator>作者乙</dc:creator><dc:publisher>出版社</dc:publisher>
          <dc:subject>技术</dc:subject><dc:description>说明一</dc:description>
        </metadata>
        <manifest>
          <item id="one" href="Text/one.xhtml" media-type="application/xhtml+xml"/>
          <item id="two" href="Text/two%20name.xhtml" media-type="application/json"
                fallback="one" media-overlay="overlay"/>
          <item id="cover" href="Images/cover.jpg" media-type="image/jpeg"
                properties="cover-image"/>
          <item id="nav" href="Nav/toc.xhtml" media-type="application/xhtml+xml"
                properties="scripted nav remote-resources"/>
          <item id="ncx" href="toc.ncx" media-type="application/x-dtbncx+xml"/>
        </manifest>
        <spine toc="ncx" page-progression-direction="rtl">
          <itemref idref="one"/><itemref idref="two" linear="no" properties="page-spread-left"/>
        </spine>
      </package>)XML";
    resources.files["OPS/Nav/toc.xhtml"] = R"XML(
      <html xmlns="http://www.w3.org/1999/xhtml" xmlns:epub="http://www.idpf.org/2007/ops">
        <body>
          <nav epub:type="landmarks"><ol><li><a href="../Text/one.xhtml"
            epub:type="bodymatter chapter" role="doc-chapter region">Landmark</a></li></ol></nav>
          <nav epub:type="toc"><h1>Contents</h1><ol>
            <li><span>上卷</span><ol>
              <li><a href="../Text/one.xhtml#start">第一章</a></li>
              <li><a href="../Text/two%20name.xhtml">第二章</a></li>
            </ol></li>
            <li><a href="https://example.invalid/outside">外部</a></li>
            <li><a href="../../../escape.xhtml">越界</a></li>
          </ol></nav>
          <nav epub:type="page-list"><ol>
            <li><a href="../Text/one.xhtml#p1">i</a></li>
            <li><a href="../Text/two%20name.xhtml#%E9%A0%81-2">2</a></li>
          </ol></nav>
        </body>
      </html>)XML";
    resources.files["OPS/toc.ncx"] = "<ncx/>";
    resources.files["OPS/Text/one.xhtml"] = "must remain lazy";

    const auto publication = bookcore::epub::open_publication(resources);
    assert(publication.package_href == "OPS/package.opf");
    assert(publication.metadata.title == "A & B");
    assert(publication.metadata.language == "zh-CN");
    assert(publication.metadata.identifier == "urn:test:1");
    assert(publication.metadata.author == "作者甲");
    assert((publication.titles == std::vector<std::string>{"A & B", "副标题"}));
    assert((publication.languages == std::vector<std::string>{"zh-CN", "en"}));
    assert((publication.authors == std::vector<std::string>{"作者甲", "作者乙"}));
    assert((publication.publishers == std::vector<std::string>{"出版社"}));
    assert((publication.subjects == std::vector<std::string>{"技术"}));
    assert((publication.descriptions == std::vector<std::string>{"说明一"}));
    assert(publication.cover_href && *publication.cover_href == "OPS/Images/cover.jpg");
    assert(publication.page_progression == bookcore::PageProgression::RightToLeft);
    assert(publication.spine.size() == 2);
    const auto& second_manifest = publication.manifest[1];
    assert(second_manifest.fallback_id && *second_manifest.fallback_id == "one");
    assert(second_manifest.media_overlay_id && *second_manifest.media_overlay_id == "overlay");
    const auto fallback = bookcore::epub::resolve_manifest_fallback(
        publication, "two", [](const auto& item) {
            return item.media_type == "application/xhtml+xml";
        });
    assert(fallback.status == bookcore::epub::ManifestFallbackStatus::Resolved);
    assert((fallback.chain == std::vector<std::size_t>{1, 0}));
    assert(fallback.manifest_index && *fallback.manifest_index == 0);
    assert(publication.spine[0].href == "OPS/Text/one.xhtml");
    assert(publication.spine[1].href == "OPS/Text/two name.xhtml");
    assert(!publication.spine[1].linear);
    assert(publication.rendition == bookcore::epub::Rendition{});
    assert(publication.spine[0].rendition == bookcore::epub::Rendition{});
    assert(publication.spine[1].rendition.side == bookcore::epub::PageSpread::Left);
    assert(publication.table_of_contents.size() == 3);
    assert(publication.table_of_contents[0].title == "上卷");
    assert(!publication.table_of_contents[0].href);
    assert(!publication.table_of_contents[0].target);
    assert(publication.table_of_contents[0].children.size() == 2);
    assert(*publication.table_of_contents[0].children[0].href ==
        "OPS/Text/one.xhtml#start");
    assert(*publication.table_of_contents[0].children[1].href ==
        "OPS/Text/two name.xhtml");
    expect_target(publication.table_of_contents[0].children[0], "OPS/Text/one.xhtml", "start");
    expect_target(publication.table_of_contents[0].children[1], "OPS/Text/two name.xhtml");
    assert(!publication.table_of_contents[1].href);
    assert(!publication.table_of_contents[2].href);
    assert(!publication.table_of_contents[1].target && !publication.table_of_contents[2].target);
    assert(publication.landmarks.size() == 1);
    const auto& start = publication.landmarks.front();
    assert(start.title == "Landmark");
    assert((start.types == std::vector<std::string>{"bodymatter", "chapter"}));
    assert((start.roles == std::vector<std::string>{"doc-chapter", "region"}));
    expect_target(start, "OPS/Text/one.xhtml");
    assert(publication.page_list.size() == 2);
    assert(publication.page_list[0].title == "i" && publication.page_list[1].title == "2");
    expect_target(publication.page_list[0], "OPS/Text/one.xhtml", "p1");
    expect_target(publication.page_list[1], "OPS/Text/two name.xhtml", "頁-2");
    assert(publication.page_list[1].href == "OPS/Text/two name.xhtml#%E9%A0%81-2");
    assert((resources.reads == std::vector<std::string>{
        "META-INF/container.xml", "OPS/package.opf", "OPS/Nav/toc.xhtml"}));
}

void ncx_fills_only_the_missing_toc() {
    MemoryResources resources;
    resources.files["META-INF/container.xml"] = container();
    resources.files["OPS/package.opf"] = R"XML(
      <package version="3.0"><manifest>
        <item id="intro" href="Text/intro.xhtml" media-type="application/xhtml+xml"/>
        <item id="nav" href="Nav/index.xhtml" media-type="application/xhtml+xml" properties="nav"/>
        <item id="ncx" href="old.ncx" media-type="application/x-dtbncx+xml"/>
      </manifest><spine toc="ncx"><itemref idref="intro"/></spine></package>)XML";
    resources.files["OPS/Nav/index.xhtml"] = R"XML(
      <html xmlns="http://www.w3.org/1999/xhtml" xmlns:epub="http://www.idpf.org/2007/ops"><body>
        <nav role="doc-pagelist"><ol>
          <li><a href="../Text/intro.xhtml#leaf%20iv">iv</a></li>
        </ol></nav>
        <nav epub:type="landmarks"><ol>
          <li><a epub:type="preface" href="../Text/intro.xhtml#pre">Preface</a></li>
        </ol></nav>
      </body></html>)XML";
    resources.files["OPS/old.ncx"] = R"XML(
      <ncx><navMap><navPoint id="one"><navLabel><text>Opening</text></navLabel>
        <content src="Text/intro.xhtml#%C3%A9tude"/></navPoint></navMap></ncx>)XML";
    resources.files["OPS/Text/intro.xhtml"] = "must remain lazy";

    const auto publication = bookcore::epub::open_publication(resources);
    assert(publication.navigation_href == "OPS/old.ncx");
    assert(publication.table_of_contents.size() == 1);
    const auto& opening = publication.table_of_contents.front();
    assert(opening.title == "Opening" && opening.href == "OPS/Text/intro.xhtml#%C3%A9tude");
    expect_target(opening, "OPS/Text/intro.xhtml", "étude");
    assert(publication.landmarks.size() == 1 && publication.landmarks[0].title == "Preface");
    assert((publication.landmarks[0].types == std::vector<std::string>{"preface"}));
    expect_target(publication.landmarks[0], "OPS/Text/intro.xhtml", "pre");
    assert(publication.page_list.size() == 1 && publication.page_list[0].title == "iv");
    assert(publication.page_list[0].roles.empty() && publication.page_list[0].types.empty());
    expect_target(publication.page_list[0], "OPS/Text/intro.xhtml", "leaf iv");
    assert((resources.reads == std::vector<std::string>{
        "META-INF/container.xml", "OPS/package.opf", "OPS/Nav/index.xhtml", "OPS/old.ncx"}));
}

void navigation_targets_decode_once_and_isolate_bad_links() {
    MemoryResources resources;
    resources.files["META-INF/container.xml"] = container();
    resources.files["OPS/package.opf"] = R"XML(
      <package><manifest>
        <item id="one" href="Text/a%23b.xhtml" media-type="application/xhtml+xml"/>
        <item id="nav" href="Nav/list%2520A.xhtml" media-type="application/xhtml+xml" properties="nav"/>
      </manifest><spine><itemref idref="one"/><itemref idref="nav" linear="no"/></spine></package>)XML";
    resources.files["OPS/Nav/list%20A.xhtml"] = R"XML(
      <html xmlns="http://www.w3.org/1999/xhtml"><body>
        <nav role="doc-toc"><ol>
          <li><a href="#index%252F1+2">This document</a></li>
          <li><a href="//example.invalid/one.xhtml">Network</a></li>
          <li><a href="../Text/bad%GG.xhtml#id">Bad path</a></li>
          <li><a href="../Text/a%23b.xhtml#bad%2">Truncated escape</a></li>
          <li><a href="#bad%C3%28">Invalid UTF-8</a></li>
          <li><a href="#bad%00id">NUL</a></li>
          <li><a href="../Text/a%23b.xhtml#part%23one">After malformed links</a></li>
        </ol></nav>
      </body></html>)XML";
    const auto publication = bookcore::epub::open_publication(resources);
    const auto& toc = publication.table_of_contents;
    assert(toc.size() == 7);
    // The base is already decoded. A literal percent in it must survive.
    expect_target(toc.front(), "OPS/Nav/list%20A.xhtml", "index%2F1+2");
    for (std::size_t i = 1; i + 1 < toc.size(); ++i) assert(!toc[i].target);
    // Split the source reference before decoding either part. A decoded
    // resource path can itself contain the fragment delimiter.
    expect_target(toc.back(), "OPS/Text/a#b.xhtml", "part#one");
    assert(toc.back().href == "OPS/Text/a#b.xhtml#part%23one");
    assert((resources.reads == std::vector<std::string>{
        "META-INF/container.xml", "OPS/package.opf", "OPS/Nav/list%20A.xhtml"}));
}

void fixed_layout_metadata_is_lazy_and_overrides_are_per_itemref() {
    using namespace bookcore::epub;
    MemoryResources resources;
    resources.files["META-INF/container.xml"] = container();
    resources.files["OPS/package.opf"] = R"XML(
      <package version="3.0" xmlns="http://www.idpf.org/2007/opf"
        prefix="x: https://example.invalid/ r: http://www.idpf.org/vocab/rendition/#
          item: http://idpf.org/epub/vocab/package/itemref/#">
        <metadata>
          <other:meta xmlns:other="urn:other" property="r:layout">reflowable</other:meta>
          <meta property="x:layout">reflowable</meta>
          <meta refines="#p" property="rendition:layout">reflowable</meta>
          <meta property="r:layout"> pre-paginated </meta>
          <meta property="rendition:orientation">portrait</meta>
          <meta property="rendition:spread">portrait</meta>
        </metadata>
        <manifest>
          <item id="p" href="p.xhtml" media-type="application/xhtml+xml"/>
          <item id="s" href="s.svg" media-type="image/svg+xml"/>
        </manifest>
        <spine page-progression-direction="rtl">
          <itemref idref="p" properties="x:layout-reflowable"/>
          <itemref idref="p" properties="r:layout-reflowable rendition:layout-pre-paginated
            rendition:orientation-auto r:spread-landscape r:page-spread-left"/>
          <itemref idref="s" properties="rendition:orientation-landscape
            rendition:spread-auto page-spread-right"/>
          <itemref idref="s" properties="rendition:page-spread-center"/>
          <itemref idref="p" properties="rendition:spread-none"/>
          <itemref idref="p" properties="rendition:spread-portrait rendition:page-spread-right"/>
          <itemref idref="p" properties="item:page-spread-left rendition:spread-both"/>
          <itemref idref="p" properties="page-spread-center"/>
        </spine>
      </package>)XML";
    resources.files["OPS/p.xhtml"] = resources.files["OPS/s.svg"] = "must remain lazy";
    const auto publication = open_publication(resources, "META-INF/container.xml", {}, {false});
    assert((resources.reads == std::vector<std::string>{"META-INF/container.xml", "OPS/package.opf"}));
    assert(publication.spine.size() == 8);
    const auto& spine = publication.spine;
    assert((publication.rendition == Rendition{RenditionLayout::PrePaginated, RenditionSpread::Both,
        RenditionOrientation::Portrait, PageSpread::Auto}));
    assert(spine[0].rendition == publication.rendition);
    assert((spine[1].rendition == Rendition{RenditionLayout::Reflowable, RenditionSpread::Landscape,
        RenditionOrientation::Auto, PageSpread::Left}));
    assert(spine[1].properties.front() == "r:layout-reflowable");
    assert((spine[2].rendition == Rendition{RenditionLayout::PrePaginated, RenditionSpread::Auto,
        RenditionOrientation::Landscape, PageSpread::Right}));
    assert(spine[3].rendition.side == PageSpread::Center);
    assert(spine[3].rendition.spread == RenditionSpread::None);
    assert(spine[4].rendition.spread == RenditionSpread::None);
    assert(spine[5].rendition.spread == RenditionSpread::Both);
    assert(spine[5].rendition.side == PageSpread::Right);
    assert(spine[6].rendition.side == PageSpread::Left);
    assert(spine[7].rendition == spine[3].rendition);
    assert(open_publication(resources).rendition == publication.rendition);

    // Author vocabulary mappings take precedence over the reserved prefix.
    resources.files["OPS/package.opf"] = R"XML(
      <package prefix="rendition: https://example.invalid/ fx: http://www.idpf.org/vocab/rendition/#">
        <metadata><meta property="rendition:layout">pre-paginated</meta></metadata>
        <manifest><item id="p" href="p.xhtml" media-type="application/xhtml+xml"/></manifest>
        <spine><itemref idref="p" properties="fx:layout-pre-paginated rendition:spread-none"/></spine>
      </package>)XML";
    const auto custom = open_publication(resources);
    assert(custom.rendition == Rendition{});
    assert(custom.spine.front().rendition.layout == RenditionLayout::PrePaginated);
    assert(custom.spine.front().rendition.spread == RenditionSpread::Auto);
}

// Some exporters list a chapter twice. The book still opens, once per chapter.
void repeated_manifest_items() {
    MemoryResources resources;
    resources.files["META-INF/container.xml"] =
        "<container><rootfiles><rootfile full-path='p.opf'/></rootfiles></container>";
    resources.files["p.opf"] = R"XML(
      <package><metadata/><manifest>
        <item id="a" href="a.xhtml" media-type="application/xhtml+xml"/>
        <item id="a" href="a.xhtml" media-type="application/xhtml+xml"/>
        <item id="a" href="b.xhtml" media-type="application/xhtml+xml"/>
        <item id="c" href="c.xhtml" media-type="application/xhtml+xml"/>
      </manifest><spine><itemref idref="a"/><itemref idref="c"/></spine></package>)XML";
    const auto book = bookcore::epub::open_publication(resources);
    assert(book.manifest.size() == 3 && book.manifest[1].href == "b.xhtml");
    assert(book.spine.size() == 2 && book.spine[0].href == "a.xhtml" && book.spine[1].href == "c.xhtml");
}

void fixed_viewports_follow_document_order_and_are_bounded() {
    using namespace bookcore::epub;
    constexpr auto html = "application/xhtml+xml";
    constexpr auto svg = "image/svg+xml";
    const auto rejected = [](std::string_view source, std::string_view media_type,
                             PublicationLimits limits = {}) {
        try { (void)fixed_viewport(source, media_type, limits); }
        catch (const PublicationError&) { return true; }
        return false;
    };
    const auto document = R"XML(
      <html xmlns="http://www.w3.org/1999/xhtml">
        <head>
          <meta name="other" content="width=1,height=2"/>
          <meta name="VIEWPORT" content="height=600mm, other; width = 900px, width=50, height=20"/>
          <meta name="viewport" content="width=30,height=40"/>
        </head>
        <body><svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 1 2"/></body>
      </html>)XML";
    assert((fixed_viewport(document, html) == FixedViewport{900, 600}));
    assert((fixed_viewport("<html><head><meta name='viewport' content='width:320.5 height=6e2px'/>"
                           "</head></html>", "application/xhtml+xml; charset=utf-8") ==
            FixedViewport{320.5f, 600}));
    for (const auto* content : {"width=device-width,height=5", "height=1", "width=1",
             "width=oops,width=10,height=5", "width=0,width=1,height=5",
             "height=-2,width=5", "width=1e1000,height=5", "width=1,height=NaN"}) {
        assert(rejected(std::string("<html><head><meta name='viewport' content='") + content +
            "'/><meta name='viewport' content='width=3,height=4'/></head></html>", html));
    }
    assert(rejected("<html><body><meta name='viewport' content='width=1,height=2'/></body></html>", html));
    assert(rejected(document, "image/jpeg"));
    assert(rejected(document, svg));

    assert((fixed_viewport("<s:svg xmlns:s='http://www.w3.org/2000/svg' width='10' height='20'"
                           " viewBox='-20, +5.25  600.5,8e2'/>", svg) == FixedViewport{600.5f, 800}));
    assert(rejected("<svg width='10' height='20'><svg viewBox='0 0 5 10'/></svg>", svg));
    for (const auto* box : {"0 0 1", "0 0 1 2 3", "0 0 1 2px", "x 0 1 2", "0 0 -1 2",
                            "0 0 1 0", "0 0 1 2,", "0,,0,1,2", "0 0 1+2", "0 0 1 inf"})
        assert(rejected(std::string("<svg viewBox='") + box + "'/>", svg));
    PublicationLimits limits;
    limits.maximum_fixed_document_bytes = 20;
    assert(rejected(document, html, limits));
    limits = {};
    limits.maximum_xml_depth = 2;
    assert(rejected(document, html, limits));
    limits = {};
    limits.maximum_attributes_per_node = 1;
    assert(rejected(document, html, limits));
}

void fallback_resolution_reports_unsupported_missing_and_cycles() {
    bookcore::epub::Publication publication;
    publication.manifest = {
        {"plain", "plain.bin", "application/octet-stream", {}, std::nullopt, std::nullopt},
        {"missing", "missing.bin", "application/octet-stream", {}, "absent", std::nullopt},
        {"cycle-a", "a.bin", "application/octet-stream", {}, "cycle-b", std::nullopt},
        {"cycle-b", "b.bin", "application/octet-stream", {}, "cycle-a", std::nullopt},
    };
    const auto unsupported = bookcore::epub::resolve_manifest_fallback(
        publication, "plain", [](const auto&) { return false; });
    assert(unsupported.status == bookcore::epub::ManifestFallbackStatus::Unsupported);
    assert((unsupported.chain == std::vector<std::size_t>{0}));
    const auto missing = bookcore::epub::resolve_manifest_fallback(
        publication, "missing", [](const auto&) { return false; });
    assert(missing.status == bookcore::epub::ManifestFallbackStatus::MissingTarget);
    assert((missing.chain == std::vector<std::size_t>{1}));
    const auto cycle = bookcore::epub::resolve_manifest_fallback(
        publication, "cycle-a", [](const auto&) { return false; });
    assert(cycle.status == bookcore::epub::ManifestFallbackStatus::Cycle);
    assert((cycle.chain == std::vector<std::size_t>{2, 3}));
}

void epub2_cover_metadata_and_guide_fallback_are_normalized() {
    MemoryResources resources;
    resources.files["META-INF/container.xml"] = container();
    resources.files["OPS/package.opf"] = R"XML(
      <package><metadata><title>Legacy cover</title>
        <meta name="cover" content="cover-id"/></metadata><manifest>
        <item id="one" href="one.xhtml" media-type="application/xhtml+xml"/>
        <item id="cover-id" href="images/cover.jpg" media-type="image/jpeg"/>
      </manifest><spine><itemref idref="one"/></spine>
      <guide><reference type="cover" href="fallback/cover.xhtml"/></guide></package>)XML";
    const auto metadata_cover = bookcore::epub::open_publication(resources);
    assert(metadata_cover.cover_href && *metadata_cover.cover_href == "OPS/images/cover.jpg");

    resources.files["OPS/package.opf"] = R"XML(
      <package><metadata><title>Guide cover</title></metadata><manifest>
        <item id="one" href="one.xhtml" media-type="application/xhtml+xml"/>
      </manifest><spine><itemref idref="one"/></spine>
      <guide><reference type="cover title-page" href="cover.xhtml"/></guide></package>)XML";
    const auto guide_cover = bookcore::epub::open_publication(resources);
    assert(guide_cover.cover_href && *guide_cover.cover_href == "OPS/cover.xhtml");
}

void package_open_can_defer_navigation_without_touching_spine_content() {
    MemoryResources resources;
    resources.files["META-INF/container.xml"] = container();
    resources.files["OPS/package.opf"] = R"XML(
      <package><metadata><title>Fast open</title></metadata><manifest>
        <item id="one" href="one.xhtml" media-type="application/xhtml+xml"/>
        <item id="nav" href="toc.xhtml" media-type="application/xhtml+xml" properties="nav"/>
        <item id="ncx" href="old.ncx" media-type="application/x-dtbncx+xml"/>
      </manifest><spine toc="ncx"><itemref idref="one"/></spine></package>)XML";
    resources.files["OPS/toc.xhtml"] = R"XML(
      <html><body>
        <nav epub:type="toc"><ol><li><a href="one.xhtml">One</a></li></ol></nav>
        <nav epub:type="landmarks"><ol><li><a href="one.xhtml">Start</a></li></ol></nav>
        <nav epub:type="page-list"><ol><li><a href="one.xhtml#i">i</a></li></ol></nav>
      </body></html>)XML";
    resources.files["OPS/old.ncx"] = "<ncx/>";
    resources.files["OPS/one.xhtml"] = "must remain lazy";
    bookcore::epub::PublicationOpenOptions options;
    options.read_navigation = false;
    const auto publication = bookcore::epub::open_publication(
        resources, "META-INF/container.xml", {}, options);
    assert(publication.metadata.title == "Fast open");
    assert(publication.spine.size() == 1);
    assert(publication.table_of_contents.empty());
    assert(publication.landmarks.empty() && publication.page_list.empty());
    assert(!publication.navigation_href);
    assert((resources.reads == std::vector<std::string>{
        "META-INF/container.xml", "OPS/package.opf"}));
}

void manifest_urls_use_the_ocf_virtual_root_without_filesystem_escape() {
    MemoryResources resources;
    resources.files["META-INF/container.xml"] = container();
    resources.files["OPS/package.opf"] = R"XML(
      <package><metadata><title>OCF URLs</title></metadata><manifest>
        <item id="one" href="one.xhtml" media-type="application/xhtml+xml"/>
        <item id="absolute" href="/media/absolute.jpg" media-type="image/jpeg"/>
        <item id="clamped" href="../../../../media/clamped.jpg" media-type="image/jpeg"/>
      </manifest><spine><itemref idref="one"/></spine></package>)XML";
    const auto publication = bookcore::epub::open_publication(resources);
    assert(publication.manifest.size() == 3);
    assert(publication.manifest[1].href == "media/absolute.jpg");
    assert(publication.manifest[2].href == "media/clamped.jpg");
}

void ncx_fallback_preserves_nested_fragments() {
    MemoryResources resources;
    resources.files["META-INF/container.xml"] = container();
    resources.files["OPS/package.opf"] = R"XML(
      <package><metadata><title>Legacy</title></metadata><manifest>
        <item id="one" href="one.xhtml" media-type="application/xhtml+xml"/>
        <item id="ncx" href="toc.ncx" media-type="application/x-dtbncx+xml"/>
      </manifest><spine toc="ncx"><itemref idref="one"/></spine></package>)XML";
    resources.files["OPS/toc.ncx"] = R"XML(
      <ncx><navMap><navPoint id="a"><navLabel><text>第一章</text></navLabel>
        <content src="one.xhtml#p1"/><navPoint id="b"><navLabel><text>第一节</text></navLabel>
        <content src="one.xhtml#p2"/></navPoint></navPoint></navMap></ncx>)XML";
    const auto publication = bookcore::epub::open_publication(resources);
    assert(publication.table_of_contents.size() == 1);
    assert(*publication.table_of_contents[0].href == "OPS/one.xhtml#p1");
    assert(publication.table_of_contents[0].children[0].title == "第一节");
    assert(*publication.table_of_contents[0].children[0].href == "OPS/one.xhtml#p2");
    expect_target(publication.table_of_contents[0].children[0], "OPS/one.xhtml", "p2");
    assert(publication.page_list.empty() && publication.landmarks.empty());
}

void navigation_labels_budgets_and_occurrences() {
    using namespace bookcore::epub;
    MemoryResources resources;
    resources.files["META-INF/container.xml"] = container();
    resources.files["OPS/package.opf"] = R"XML(
      <package><manifest>
        <item id="story" href="story.xhtml" media-type="application/xhtml+xml"/>
        <item id="nav" href="nav.xhtml" media-type="application/xhtml+xml" properties="nav"/>
        <item id="legacy" href="toc.ncx" media-type="application/x-dtbncx+xml"/>
      </manifest><spine toc="legacy">
        <itemref idref="story"/><itemref idref="nav"/><itemref idref="story" linear="no"/>
      </spine></package>)XML";
    resources.files["OPS/nav.xhtml"] = R"XML(
      <html xmlns:ops="http://www.idpf.org/2007/ops"><body>
        <nav ops:type="landmarks" hidden="hidden"><ol>
          <li><a ops:type="bodymatter" href="story.xhtml#%E6%98%A5" aria-label="  正文  ">→</a></li>
          <li><a href="appendix.xhtml"><img alt="Appendix" src="a.svg"/></a></li>
        </ol></nav>
      </body></html>)XML";
    resources.files["OPS/toc.ncx"] = R"XML(
      <ncx><navMap><navPoint><navLabel><text>Start</text></navLabel>
        <content src="story.xhtml"/></navPoint></navMap>
        <pageList><pageTarget><navLabel><text>v</text></navLabel>
          <content src="story.xhtml#page%205"/></pageTarget></pageList>
      </ncx>)XML";
    auto publication = open_publication(resources);
    assert(publication.landmarks.size() == 2 && publication.page_list.size() == 1);
    assert(publication.landmarks.front().title == "正文");
    assert(publication.landmarks.front().types.at(0) == "bodymatter");
    assert(publication.landmarks.back().title == "Appendix");
    expect_target(publication.page_list.front(), "OPS/story.xhtml", "page 5");
    assert(publication.page_list.front().title == "v");
    const NavigationIndex index(publication);
    publication.spine.clear();
    const auto target = resolve_navigation_href(" story.xhtml#%E6%98%A5 ", "OPS/nav.xhtml");
    assert(target && target == publication.landmarks.front().target && target->fragment == "春");
    const auto destinations = index.spine_indices(*target);
    assert(destinations.size() == 2 && destinations.front() == 0 && destinations.back() == 2);
    assert(index.spine_indices(*publication.landmarks.back().target).empty());
    assert(!resolve_navigation_href("../%2E%2E/secret", "OPS/nav.xhtml"));
    assert(!resolve_navigation_href("file:///story.xhtml", "OPS/nav.xhtml"));
    assert(!resolve_navigation_href("#%ed%a0%80", "OPS/nav.xhtml"));
    assert(!resolve_navigation_href("bad%FF.xhtml#id", "OPS/nav.xhtml"));
    PublicationLimits limits;
    limits.maximum_navigation_output_bytes = 64;
    bool bounded = false;
    try { (void)open_publication(resources, "META-INF/container.xml", limits); }
    catch (const PublicationError&) { bounded = true; }
    assert(bounded);
    assert(open_publication(resources, "META-INF/container.xml", limits,
                            {.read_navigation = false}).landmarks.empty());
}

void malformed_or_oversized_metadata_is_rejected() {
    MemoryResources resources;
    resources.files["META-INF/container.xml"] =
        "<container><rootfile full-path='../escape.opf'/></container>";
    bool escaped = false;
    try { (void)bookcore::epub::open_publication(resources); }
    catch (const bookcore::epub::PublicationError&) { escaped = true; }
    assert(escaped);

    resources.files["META-INF/container.xml"] = container();
    resources.files["OPS/package.opf"] = "<package><manifest></package>";
    bool malformed = false;
    try { (void)bookcore::epub::open_publication(resources); }
    catch (const bookcore::epub::PublicationError&) { malformed = true; }
    assert(malformed);

    bookcore::epub::PublicationLimits limits;
    limits.maximum_container_bytes = 16;
    bool oversized = false;
    try { (void)bookcore::epub::open_publication(resources, "META-INF/container.xml", limits); }
    catch (const bookcore::epub::PublicationError&) { oversized = true; }
    assert(oversized);
}

void package_metadata_edit_is_surgical_and_round_trips() {
    const std::string original = R"XML(<?xml version="1.0"?>
<package xmlns="http://www.idpf.org/2007/opf"
         xmlns:dc="http://purl.org/dc/elements/1.1/" unique-identifier="uid">
  <metadata>
    <dc:title id="main-title">Original &amp; title</dc:title>
    <dc:language>zh-CN</dc:language>
    <dc:identifier id="uid">urn:test:edit</dc:identifier>
    <dc:creator id="author-one">First author</dc:creator>
    <dc:publisher>Old publisher</dc:publisher>
    <meta property="belongs-to-collection">Untouched collection</meta>
  </metadata>
  <manifest data-preserve="yes">
    <item id="one" href="one.xhtml" media-type="application/xhtml+xml"/>
  </manifest>
  <spine><itemref idref="one"/></spine>
</package>)XML";

    bookcore::epub::PublicationMetadataEdit edit;
    edit.titles = std::vector<std::string>{"新书名 <测试> & 继续"};
    edit.authors = std::vector<std::string>{"作者甲", "作者乙"};
    edit.publishers = std::vector<std::string>{};
    edit.descriptions = std::vector<std::string>{"第一段", "第二段"};
    const auto rewritten = bookcore::epub::rewrite_package_metadata(original, edit);

    assert(rewritten.find("<dc:title id=\"main-title\">新书名 &lt;测试&gt; &amp; 继续</dc:title>") !=
        std::string::npos);
    assert(rewritten.find("<dc:creator id=\"author-one\">作者甲</dc:creator>") !=
        std::string::npos);
    assert(rewritten.find("<dc:creator>作者乙</dc:creator>") != std::string::npos);
    assert(rewritten.find("<dc:publisher>") == std::string::npos);
    assert(rewritten.find("<dc:description>第一段</dc:description>") != std::string::npos);
    assert(rewritten.find("<dc:description>第二段</dc:description>") != std::string::npos);
    assert(rewritten.find("<meta property=\"belongs-to-collection\">Untouched collection</meta>") !=
        std::string::npos);
    assert(rewritten.find(R"XML(<manifest data-preserve="yes">
    <item id="one" href="one.xhtml" media-type="application/xhtml+xml"/>
  </manifest>
  <spine><itemref idref="one"/></spine>)XML") != std::string::npos);

    MemoryResources resources;
    resources.files["META-INF/container.xml"] = container();
    resources.files["OPS/package.opf"] = rewritten;
    const auto publication = bookcore::epub::open_publication(resources);
    assert((publication.titles == std::vector<std::string>{"新书名 <测试> & 继续"}));
    assert((publication.authors == std::vector<std::string>{"作者甲", "作者乙"}));
    assert(publication.publishers.empty());
    assert((publication.descriptions == std::vector<std::string>{"第一段", "第二段"}));
    assert(publication.spine.size() == 1);
}

void absent_metadata_edit_keeps_exact_source_and_self_closing_values_expand() {
    const std::string original = R"XML(<package><metadata><title>Keep</title><creator /></metadata>
<manifest><item id="one" href="one.xhtml" media-type="application/xhtml+xml"/></manifest>
<spine><itemref idref="one"/></spine></package>)XML";
    assert(bookcore::epub::rewrite_package_metadata(original, {}) == original);

    bookcore::epub::PublicationMetadataEdit edit;
    edit.authors = std::vector<std::string>{"A & B"};
    const auto rewritten = bookcore::epub::rewrite_package_metadata(original, edit);
    assert(rewritten.find("<creator>A &amp; B</creator>") != std::string::npos);

    edit.authors = std::vector<std::string>(300, std::string(16 * 1024, '&'));
    bool oversized = false;
    try { (void)bookcore::epub::rewrite_package_metadata(original, edit); }
    catch (const bookcore::epub::PublicationError&) { oversized = true; }
    assert(oversized);
}

}  // namespace

void font_encryption_metadata_uses_namespaces_and_distinct_identifiers() {
    MemoryResources resources;
    resources.files["META-INF/container.xml"] = container();
    resources.files["OPS/package.opf"] = R"XML(<package xmlns="http://www.idpf.org/2007/opf" unique-identifier="numeric"><metadata xmlns:d="http://purl.org/dc/elements/1.1/"><d:identifier id="numeric"> 123 </d:identifier><d:identifier>urn:uuid:95004b02-db54-4d7e-b1b2-53aca6e2b39a</d:identifier></metadata><manifest><item id="one" href="one.xhtml" media-type="application/xhtml+xml"/></manifest><spine><itemref idref="one"/></spine></package>)XML";
    assert(bookcore::epub::read_encrypted_font_resources(resources).empty());
    const auto manifest = [](std::string uri, std::string algorithm) {
        return "<encryption xmlns='urn:oasis:names:tc:opendocument:xmlns:container' xmlns:e='http://www.w3.org/2001/04/xmlenc#'><e:EncryptedData><e:EncryptionMethod Algorithm='" + algorithm + "'/><e:CipherData><e:CipherReference URI='" + uri + "'/></e:CipherData></e:EncryptedData></encryption>";
    };
    resources.files["META-INF/encryption.xml"] = manifest("OPS/a%20b.ttf", "http://www.idpf.org/2008/embedding");
    auto fonts = bookcore::epub::read_encrypted_font_resources(resources);
    assert(fonts.size() == 1 && fonts[0].href == "OPS/a b.ttf" && fonts[0].identifier == "123");
    resources.files["META-INF/encryption.xml"] = manifest("OPS/a.ttf", "http://ns.adobe.com/pdf/enc#RC");
    fonts = bookcore::epub::read_encrypted_font_resources(resources);
    assert(fonts[0].identifier == "urn:uuid:95004b02-db54-4d7e-b1b2-53aca6e2b39a");
    for (auto uri : {"../escape.ttf", "https://example.com/font", "OPS/a.ttf#fragment"}) {
        resources.files["META-INF/encryption.xml"] = manifest(uri, "http://www.idpf.org/2008/embedding");
        bool rejected = false;
        try { (void)bookcore::epub::read_encrypted_font_resources(resources); }
        catch (const bookcore::epub::PublicationError&) { rejected = true; }
        assert(rejected);
    }
    resources.files["META-INF/encryption.xml"] = "<encryption xmlns='urn:wrong'/>";
    bool rejected = false;
    try { (void)bookcore::epub::read_encrypted_font_resources(resources); }
    catch (const bookcore::epub::PublicationError&) { rejected = true; }
    assert(rejected);
}

int main() {
    font_encryption_metadata_uses_namespaces_and_distinct_identifiers();
    epub3_navigation_is_lazy_and_normalized();
    ncx_fills_only_the_missing_toc();
    navigation_targets_decode_once_and_isolate_bad_links();
    navigation_labels_budgets_and_occurrences();
    fixed_layout_metadata_is_lazy_and_overrides_are_per_itemref();
    repeated_manifest_items();
    fixed_viewports_follow_document_order_and_are_bounded();
    package_open_can_defer_navigation_without_touching_spine_content();
    manifest_urls_use_the_ocf_virtual_root_without_filesystem_escape();
    epub2_cover_metadata_and_guide_fallback_are_normalized();
    fallback_resolution_reports_unsupported_missing_and_cycles();
    ncx_fallback_preserves_nested_fragments();
    malformed_or_oversized_metadata_is_rejected();
    package_metadata_edit_is_surgical_and_round_trips();
    absent_metadata_edit_keeps_exact_source_and_self_closing_values_expand();
    return 0;
}
