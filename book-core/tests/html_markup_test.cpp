#if defined(NDEBUG)
#error "Markup tests require assertions"
#endif
#include "../src/html_markup.h"
#include "book/core/html_document.h"

#include <cassert>
#include <string>

namespace {
using namespace bookcore::html;
using detail::html_from_xhtml;

const std::string head = "<html xmlns=\"http://www.w3.org/1999/xhtml\" xmlns:m='http://www.w3.org/1998/Math/MathML' "
                         "xmlns:s=\"http://www.w3.org/2000/svg\" xmlns:epub=\"http://www.idpf.org/2007/ops\">";

std::string rewritten(const std::string& body) {
    const auto out = html_from_xhtml(head + body, "a.html");
    if (!out) return body;
    assert(out->starts_with(head));
    return out->substr(head.size());
}

struct Host final : Platform {
    std::uint32_t id = 0;
    Font font(const std::vector<std::string>&, float size, int, bool, int, float,
              const std::vector<FontFeature>&) override {
        return {++id, size * .8f, size * .2f, size / 2, size / 2};
    }
    void font_face(const FontFace&) override {}
    float measure(const std::string& s, std::uint32_t) override { return 8.f * s.size(); }
    std::string resolve(const std::string& ref, const std::string&) override { return ref; }
    std::string read_css(const std::string&) override { return {}; }
    Box image_size(const std::string&) override { return {}; }
};

void markup() {
    // Empty elements end where they are written, except those HTML ends itself.
    assert(rewritten("<p>a<b/>c<a id='x>' />d<br/><img src='i'/></p>") ==
           "<p>a<b></b>c<a id='x>' ></a>d<br/><img src='i'/></p>");
    assert(rewritten("<title/><script src='x'/><div class=\"a\"/>") ==
           "<title></title><script src='x'></script><div class=\"a\"></div>");
    assert(rewritten("a<br></br>b") == "a<br>b");
    // Foreign content keeps its own empty elements.
    assert(rewritten("<svg><path d=''/><g/></svg><i/>") == "<svg><path d=''/><g/></svg><i></i>");
    assert(rewritten("<m:math><m:mi>x</m:mi><m:mrow/></m:math><s:svg><s:g/></s:svg><epub:switch/>") ==
           "<math><mi>x</mi><mrow/></math><svg><g/></svg><epub:switch></epub:switch>");
    // Text that only looks like markup.
    assert(rewritten("<!-- <b/> --><script>if (a<b/>c) '<i/>'</script>") == "<!-- <b/> --><script>if (a<b/>c) '<i/>'</script>");
    assert(rewritten("<p><![CDATA[1 < 2 & <b/>]]></p>") == "<p>1 &lt; 2 &amp; &lt;b/&gt;</p>");
    assert(rewritten("<style><![CDATA[a > b{}]]></style>") == "<style>a > b{}</style>");
    assert(rewritten("<style>a &gt; b{content:'&amp;'}</style>") == "<style>a > b{content:'&'}</style>");
    assert(rewritten("<style>&lt;/style&gt;</style>") == "<style>&lt;/style&gt;</style>");
    assert(html_from_xhtml("<?xml version='1.0'?><!DOCTYPE html [<!ENTITY a \"]>\">]><p/>", "a") ==
           "<?xml version='1.0'?><!DOCTYPE html ><p></p>");
    // HTML keeps its own rules, and damaged markup is passed on.
    assert(!html_from_xhtml("<p>a<b/>c</p>", "a.html") && html_from_xhtml("<p>a<b/>c</p>", "a.xhtml"));
    for (const auto* broken : {"<", "<b", "<b title='/>", "<!", "<![CDATA[", "<!DOCTYPE [", "<style>", "<script></x>", "</", "<!--"})
        assert(rewritten(broken) == broken);
}

void text() {
    Host host;
    const auto nodes = extract_text_nodes(head + "<head><title/><script src='a.js'/></head><body><p>One<a id='n'/></p>"
        "<iframe src='x'/><p><m:math><m:mi>x</m:mi></m:math>two</p></body></html>", "a.html", host);
    std::string all;
    for (const auto& n : nodes) all += n.text;
    assert(all == "Onextwo");
}
} // namespace

int main() {
    markup();
    text();
}
