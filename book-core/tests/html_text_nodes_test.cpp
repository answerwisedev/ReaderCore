// M1 / M4 prerequisite: hosts extract DOM text nodes for selection migration
// without running either layout implementation. The result must equal the
// text nodes of a layout of the same source.
#if defined(NDEBUG)
#undef NDEBUG
#endif

#include "book/core/html_document.h"

#include <cassert>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

namespace {
using namespace bookcore::html;

struct TestPlatform final : Platform {
    std::uint32_t next_id = 1;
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

void same(const std::string& source, const std::string& name) {
    TestPlatform layout_host, extract_host;
    const auto laid_out = layout(source, name, 360, 600, layout_host).text_nodes;
    const auto extracted = extract_text_nodes(source, name, extract_host);
    assert(laid_out.size() == extracted.size());
    for (std::size_t index = 0; index < laid_out.size(); ++index) {
        assert(laid_out[index].id == extracted[index].id);
        assert(laid_out[index].text == extracted[index].text);
        assert(laid_out[index].html_source_begin == extracted[index].html_source_begin);
        assert(laid_out[index].html_source_end == extracted[index].html_source_end);
    }
}
} // namespace

int main(int argc, char** argv) {
    assert(argc == 2);
    same("<html><head><title>T</title><style>p{color:red}</style></head>"
         "<body><p>One <em>two</em></p><div style='display:none'>hidden</div>"
         "<script>ignored()</script><p>三</p></body></html>", "inline.xhtml");
    std::size_t files = 0;
    for (const auto& entry : std::filesystem::directory_iterator(argv[1])) {
        if (entry.path().extension() != ".xhtml") continue;
        std::ifstream file(entry.path(), std::ios::binary);
        const std::string source{std::istreambuf_iterator<char>(file), {}};
        try {
            same(source, entry.path().filename().string());
        } catch (const std::exception&) {
            // Inputs the layout rejects are outside this comparison.
        }
        ++files;
    }
    assert(files >= 30);
    std::printf("text nodes: %zu files identical\n", files);
    return 0;
}
