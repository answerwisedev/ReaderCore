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
          <nav epub:type="landmarks"><ol><li><a href="../Text/one.xhtml">Landmark</a></li></ol></nav>
          <nav epub:type="toc"><h1>Contents</h1><ol>
            <li><span>上卷</span><ol>
              <li><a href="../Text/one.xhtml#start">第一章</a></li>
              <li><a href="../Text/two%20name.xhtml">第二章</a></li>
            </ol></li>
            <li><a href="https://example.invalid/outside">外部</a></li>
            <li><a href="../../../escape.xhtml">越界</a></li>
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
    assert(publication.table_of_contents.size() == 3);
    assert(publication.table_of_contents[0].title == "上卷");
    assert(!publication.table_of_contents[0].href);
    assert(publication.table_of_contents[0].children.size() == 2);
    assert(*publication.table_of_contents[0].children[0].href ==
        "OPS/Text/one.xhtml#start");
    assert(*publication.table_of_contents[0].children[1].href ==
        "OPS/Text/two name.xhtml");
    assert(!publication.table_of_contents[1].href);
    assert(!publication.table_of_contents[2].href);
    assert((resources.reads == std::vector<std::string>{
        "META-INF/container.xml", "OPS/package.opf", "OPS/Nav/toc.xhtml"}));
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
      </manifest><spine><itemref idref="one"/></spine></package>)XML";
    resources.files["OPS/toc.xhtml"] =
        "<html><body><nav epub:type='toc'><ol><li><a href='one.xhtml'>One</a></li></ol></nav></body></html>";
    resources.files["OPS/one.xhtml"] = "must remain lazy";
    bookcore::epub::PublicationOpenOptions options;
    options.read_navigation = false;
    const auto publication = bookcore::epub::open_publication(
        resources, "META-INF/container.xml", {}, options);
    assert(publication.metadata.title == "Fast open");
    assert(publication.spine.size() == 1);
    assert(publication.table_of_contents.empty());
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
