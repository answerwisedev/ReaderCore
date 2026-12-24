#if defined(NDEBUG)
#error "Footnote DOM tests require assertions"
#endif
#include "../src/html_page_input.h"
#include "../src/html_page_model.h"

#include <algorithm>
#include <cassert>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>

namespace {
using namespace bookcore::html;
using namespace bookcore::html::typeset;

struct Host final : Platform {
    std::uint32_t id = 0;
    Font font(const std::vector<std::string>&, float size, int, bool, int, float,
              const std::vector<FontFeature>&) override {
        return {++id, size * .8f, size * .2f, size / 2, size / 2};
    }
    void font_face(const FontFace&) override {}
    float measure(const std::string&, std::uint32_t) override { return 0; }
    std::string resolve(const std::string& ref, const std::string&) override { return ref; }
    std::string read_css(const std::string&) override { return {}; }
    Box image_size(const std::string&) override { return {}; }
};

struct Input {
    Model model;
    Scene scene;

    const LinkInfo& link(const std::string& label) const {
        const auto it = std::find_if(scene.text_nodes.begin(), scene.text_nodes.end(),
                                     [&](const auto& n) { return n.text == label; });
        assert(it != scene.text_nodes.end());
        return model.links.at(it->id);
    }
};

Input parse(const std::string& html, bool continuous = false) {
    Host host;
    Input out;
    PageOptions options;
    options.continuous = continuous;
    detail::with_styled_document(html, "notes.xhtml", 360, 420, host, "", "en", {},
        [&](const auto& root, Scene&& scene, const auto&) {
            out.model = read_model(root, scene, host, "notes.xhtml", options, 360, 420, detail::PageSetup{});
            out.scene = std::move(scene);
        });
    return out;
}

void publication(const std::string& source) {
    const auto paged = parse(source);
    const auto scroll = parse(source, true);
    assert(paged.model.notes.size() == 1 && scroll.model.notes.empty());
    const auto& note = paged.model.notes.front();
    assert(note.id == "note" && note.text == "[1] One fathom is six feet.");
    assert(note.blocks.size() == 1 && note.blocks.front().id.empty());
    assert(note.blocks.front().footnote_id.empty() && note.blocks.front().footnote_text.empty());
    assert(paged.model.blocks.size() == 4 && scroll.model.blocks.size() == 5);
    const auto& source_note = scroll.model.blocks.back();
    assert(source_note.footnote_id == note.id && source_note.footnote_text == note.text);
    assert(note.blocks.front().ordinal == 4 && source_note.ordinal == 4);
    const auto& style = note.blocks.front().pieces.front().base.front().style;
    assert(style.color == 0xff754a32 && style.size == 16 && style.leading == 22);
    for (const auto* input : {&paged, &scroll}) {
        assert(input->model.links.size() == 1);
        const auto& ref = input->link("[1]");
        assert(ref.href == "#note" && ref.footnote && ref.id.empty());
    }
}

void paragraphs() {
    const auto html = "<html><body><p>Before</p>"
        "<aside role='note doc-footnote' id='n' lang='fr' style='color:#123456'>"
        "<p id='part'>Un <em>deux</em>.</p>\n<p>Trois. <a href='#ref'>Back</a></p></aside>"
        "<table><tr><td>Cell</td></tr></table>"
        "<p><a id='ref' href='#n' role='doc-noteref'><span>[</span><b>1</b>]</a>"
        "<a epub:type='other noteref' href='#n'>Again</a>"
        "<a href='../Path?q=1&amp;v=2#ID'>Here</a></p>"
        "<aside epub:type='footnote' id='orphan'>Orphan.</aside>"
        "<p>After</p></body></html>";
    const auto paged = parse(html);
    const auto scroll = parse(html, true);
    const auto& model = paged.model;
    assert(model.notes.size() == 1 && model.blocks.size() == 5);
    const auto& note = model.notes[0];
    assert(note.id == "n" && note.text == "Un deux.\nTrois. Back");
    assert(note.blocks.size() == 2 && note.blocks[0].id == "part" && note.blocks[1].id.empty());
    assert(note.blocks[0].language == "fr" && note.blocks[1].language == "fr");
    const auto& spans = note.blocks[0].pieces.front().base;
    assert(spans.size() == 3 && spans[1].style.color == 0xff123456);
    assert(model.blocks[0].ordinal == 0 && note.blocks[0].ordinal == 1 && note.blocks[1].ordinal == 2);
    assert(model.blocks[1].table->rows[0].cells[0].content.ordinal == 3);
    assert(model.blocks[2].ordinal == 4 && model.blocks[3].ordinal == 5 && model.blocks[4].ordinal == 6);
    assert(model.blocks[3].footnote_id == "orphan" && model.blocks[3].footnote_text == "Orphan.");
    assert(scroll.model.notes.empty() && scroll.model.blocks.size() == 7);
    const auto& first = scroll.model.blocks[1];
    assert(first.id == "part" && first.footnote_id == "n" && first.footnote_text == note.text);
    assert(scroll.model.blocks[2].footnote_id.empty());
    assert(scroll.scene.text_nodes.size() == paged.scene.text_nodes.size());
    for (std::size_t i = 0; i < paged.scene.text_nodes.size(); ++i) {
        const auto& a = scroll.scene.text_nodes[i];
        const auto& b = paged.scene.text_nodes[i];
        assert(a.id == b.id && a.text == b.text && a.html_source_begin == b.html_source_begin &&
               a.html_source_end == b.html_source_end);
    }
    for (const auto* input : {&paged, &scroll}) {
        for (const auto* label : {"[", "1", "]"}) {
            const auto& ref = input->link(label);
            assert(ref.id == "ref" && ref.href == "#n" && ref.footnote);
        }
        assert(input->link("Again").footnote);
        assert(input->link("Back").href == "#ref" && !input->link("Back").footnote);
        assert(input->link("Here").href == "../Path?q=1&v=2#ID");
    }
}

void boundaries() {
    const auto input = parse("<p><a href='#n'>Ordinary</a>"
        "<a role='doc-noteref' href='other.xhtml#n'>Remote</a>"
        "<a role='doc-noteref' href='#n' style='display:none'>Hidden</a>"
        "<a role='doc-noteref' href='#n'>&#173;&#8203;</a>"
        "<a role='doc-noteref' href='#n'> </a></p>"
        "<aside role='doc-footnote' id='n'>Local.</aside>");
    assert(input.model.notes.empty() && input.model.blocks.back().footnote_id == "n");
    assert(!input.link("Ordinary").footnote && input.link("Remote").footnote);
    assert(input.link("Remote").href == "other.xhtml#n");
    const auto prefix = std::string(65535, 'a');
    const auto long_note = parse("<p><a href='#n' role='doc-noteref'>1</a></p>"
        "<aside id='n' role='doc-footnote'>" + prefix + "海</aside>");
    assert(long_note.model.notes.size() == 1 && long_note.model.notes[0].text == prefix);
    const auto& body = long_note.model.notes[0].blocks.front();
    assert(body.pieces.front().base.front().end == prefix.size() + 3);

    const std::string ref = "<a role='doc-noteref' href='#n'>Ref</a>";
    const auto empty_first = "<p>" + ref + "</p><aside role='doc-footnote' id='n' "
        "style='border-top:2px solid red;padding:3px 0'><p></p><p>   </p>"
        "<p id='body'>Data</p><p></p></aside>";
    const auto scroll = parse(empty_first, true);
    assert(scroll.model.blocks[3].footnote_id == "n" && scroll.model.blocks[3].id == "body");
    const auto paged = parse(empty_first);
    assert(paged.model.notes.size() == 1 && paged.model.notes[0].text.starts_with("Data"));
    const auto& visible = paged.model.notes[0].blocks[2];
    assert(visible.footnote_id.empty() && visible.pad_top == 5 && visible.pad_bottom == 3);
    assert(visible.top_rule.size == 2);
    // A note no page can take, or one referred to only from a table or a
    // caption, stays where it stands; every text of the chapter is kept.
    const auto in_place = [](const std::string& source, std::initializer_list<const char*> texts) {
        const auto input = parse(source);
        assert(input.model.notes.empty() && !input.model.blocks.empty() && input.scene.warnings.empty());
        for (const auto* text : texts) {
            const auto shown = [&](const auto& nodes) {
                return std::ranges::any_of(nodes, [&](const auto& n) { return n.text.find(text) != std::string::npos; });
            };
            assert(shown(input.scene.text_nodes));
        }
    };
    in_place("<aside role='doc-footnote' id='n'>" + ref + "</aside>", {"Ref"});
    in_place("<table><tr><td>" + ref + "</td></tr></table><aside role='doc-footnote' id='n'>A</aside>", {"Ref", "A"});
    in_place("<figure><img src='map.png'/><figcaption>" + ref + "</figcaption></figure>", {"Ref"});
    for (const std::string direction : {"vertical-rl", "vertical-lr"}) {
        const auto vertical = parse("<body style='writing-mode:" + direction + "'><p>" + ref +
                                    "</p><aside id='n' role='doc-footnote'>Note</aside></body>");
        assert(vertical.model.axes.vertical() && vertical.model.notes.size() == 1);
        assert(vertical.link("Ref").footnote && vertical.model.notes.front().text == "Note");
    }
    in_place("<p>" + ref + "</p><aside role='doc-footnote' id='n'>A</aside><aside role='doc-footnote' id='n'>B</aside>", {"A", "B"});
    in_place("<p id='n'>" + ref + "</p><aside role='doc-footnote' id='n'>A</aside>", {"Ref", "A"});
    in_place("<p>" + ref + "</p><aside role='doc-footnote' id='n'><p style='break-before:page'>A</p></aside>", {"A"});
}
} // namespace

int main(int argc, char** argv) {
    assert(argc == 2);
    std::ifstream file(argv[1], std::ios::binary);
    assert(file);
    publication({std::istreambuf_iterator<char>(file), {}});
    paragraphs();
    boundaries();
}
