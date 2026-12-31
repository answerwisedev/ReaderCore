// Pictures a book writes into its own text as data: URLs.
#if defined(NDEBUG)
#error "Embedded picture tests require assertions"
#endif
#include "book/core/embedded_image.h"
#include "book/core/html_layout.h"
#include "book/core/html_plate.h"
#include "book/core/html_scene_cache.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <string_view>

namespace {
using namespace bookcore::html;
using namespace std::string_view_literals;

struct Host final : Platform {
    std::uint32_t id = 0;
    std::vector<std::string> asked;
    void note(const std::string& address) { asked.push_back(address); }
    Font font(const std::vector<std::string>&, float size, int, bool, int, float,
              const std::vector<FontFeature>&) override {
        return {++id, size * .8f, size * .2f, size / 2, size / 2};
    }
    void font_face(const FontFace&) override {}
    float measure(const std::string& text, std::uint32_t) override { return static_cast<float>(text.size()) * 8; }
    bool measures_horizontal_text() const override { return true; }
    std::string resolve(const std::string& ref, const std::string&) override { note(ref); return ref; }
    std::string read_css(const std::string&) override { return {}; }
    Box image_size(const std::string& path) override { note(path); return {0, 0, 32, 32}; }
};

std::string base64(std::string_view bytes) {
    constexpr auto digits = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"sv;
    std::string out;
    unsigned bits = 0;
    int held = 0;
    for (const unsigned char c : bytes) {
        bits = bits << 8 | c;
        for (held += 8; held >= 6;) held -= 6, out += digits[bits >> held & 63];
    }
    if (held) out += digits[bits << (6 - held) & 63];
    while (out.size() % 4) out += '=';
    return out;
}

const std::string png = std::string("\x89PNG\r\n\x1a\n\0\0\0\x0dIHDR\0\0\0\x78\0\0\0\x3c\x08\x02\0\0\0"sv);
const std::string png_url = "data:image/png;base64," + base64(png);
const std::string drawing = "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"80\" height=\"40\"/>";

Scene chapter(Host& host, const std::string& body, const std::string& css = {}) {
    return layout("<html><head><style>" + css + "</style></head><body>" + body + "</body></html>", "text/one.xhtml",
                  400, 600, host);
}

const SvgResource* resource(const Scene& scene, const std::string& key) {
    const auto it = std::ranges::find(scene.svgs, key, &SvgResource::key);
    return it == scene.svgs.end() ? nullptr : &*it;
}

std::vector<const Command*> pictures(const Scene& scene) {
    std::vector<const Command*> out;
    for (const auto& c : scene.commands)
        if (c.kind == CommandKind::Image || c.kind == CommandKind::ImageSlice || c.kind == CommandKind::Svg)
            out.push_back(&c);
    return out;
}

void addresses() {
    assert(data_url_bytes("data:image/png;base64,aGVsbG8=") == "hello");
    assert(data_url_bytes(" DATA:image/png;charset=x; Base64 , aGVs\n bG8 ") == "hello");
    assert(data_url_bytes("data:image/png;base64,aGVsbG8%3D") == "hello");
    assert(data_url_bytes("data:,a%20b%2") == "a b%2");
    assert(data_url_bytes("data:image/png;base64,") == "");
    for (const auto* bad : {"image.png", "data:image/png;base64", "data:image/png;base64,a", "data:image/png;base64,a@==",
                            "data:image/png;base64,YQ==YQ=="})
        assert(!data_url_bytes(bad));
    std::string all;
    for (int i = 0; i < 256; ++i) {
        all += static_cast<char>(i);
        assert(data_url_bytes("data:x;base64," + base64(all)) == all);
    }
}

// Every format gives the size its header states, whatever type is claimed.
void formats() {
    const std::string gif("GIF89a\x78\0\x3c\0\0\0\0"sv);
    const std::string bmp = std::string("BM\0\0\0\0\0\0\0\0\0\0\0\0\x28\0\0\0\x78\0\0\0\xc4\xff\xff\xff"sv); // top down
    const std::string jpeg("\xff\xd8\xff\xe0\0\x04\0\0\xff\xc4\0\x03\0\xff\xff\xc2\0\x11\x08\0\x3c\0\x78\x03\0\0\0"sv);
    const std::string lossy("RIFF\0\0\0\0WEBPVP8 \0\0\0\0\0\0\0\x9d\x01\x2a\x78\0\x3c\0"sv);
    const std::string wide("RIFF\0\0\0\0WEBPVP8X\x0a\0\0\0\0\0\0\0\x77\0\0\x3b\0\0"sv);
    // 14 bits each of width - 1 and height - 1.
    const std::string lossless("RIFF\0\0\0\0WEBPVP8L\0\0\0\0\x2f\x77\xc0\x0e\0\0\0\0\0\0"sv);
    for (const auto& [bytes, type] : {std::pair{png, "png"}, {gif, "gif"}, {bmp, "bmp"}, {jpeg, "jpeg"},
                                      {lossy, "webp"}, {wide, "webp"}, {lossless, "webp"}}) {
        Host host;
        const auto scene = chapter(host, "<p><img src=\"data:image/x;base64," + base64(bytes) + "\"/></p>");
        const auto shown = pictures(scene);
        assert(shown.size() == 1 && shown[0]->box.width == 120 && shown[0]->box.height == 60);
        const auto* found = resource(scene, shown[0]->text);
        assert(found && found->source == std::string("data:image/") + type + ";base64," + base64(bytes));
        assert(host.asked.empty() && scene.warnings.empty());
    }
}

void drawings() {
    Host host;
    const auto scene = chapter(host, "<p><svg xmlns=\"http://www.w3.org/2000/svg\" width=\"10\" height=\"10\"></svg></p>"
        "<p><img src=\"data:image/svg+xml;base64," + base64(drawing) + "\"/></p>"
        "<p><img alt=\"x\" src=\"" + png_url + "\"/><img alt=\"y\" src=\"" + png_url + "\"/></p>");
    const auto shown = pictures(scene);
    assert(shown.size() == 4 && scene.svgs.size() == 3);
    assert(scene.svgs[0].key == "inline-svg:0" && shown[0]->text == "inline-svg:0");
    assert(shown[1]->box.width == 80 && shown[1]->box.height == 40);
    const auto* image = resource(scene, shown[1]->text);
    assert(image && image->source == drawing && image->base == "text/one.xhtml");
    assert(shown[2]->text == shown[3]->text); // kept once
    assert(host.asked.empty());
}

void styles() {
    Host host;
    const auto scene = chapter(host, "<div class=\"a\">a</div><ul><li>b</li></ul><div class=\"c\">c</div>",
        ".a{background:url(" + png_url + ") no-repeat}li{list-style-image:url('" + png_url + "')}"
        ".c{border:9px solid;border-image:url(\"" + png_url + "\") 5}");
    assert(host.asked.empty() && scene.warnings.empty() && scene.svgs.size() == 1);
    const auto shown = pictures(scene);
    assert(shown.size() > 3);
    for (const auto* c : shown) assert(c->text == scene.svgs[0].key);
}

// Pictures that cannot be read stand as their alternative text, and warnings
// quote no more than the start of an address.
void unreadable() {
    Host host;
    const std::string junk(5000, 'A');
    const auto scene = chapter(host, "<p><img alt=\"gone\" src=\"data:image/png;base64," + junk + "\"/></p><p>next</p>",
                               "p{background:url(data:image/avif;base64," + junk + ")}");
    assert(pictures(scene).empty() && scene.svgs.empty() && host.asked.empty());
    assert(std::ranges::any_of(scene.commands, [](const auto& c) { return c.text == "gone"; }));
    assert(!scene.warnings.empty());
    for (const auto& warning : scene.warnings) assert(warning.size() < 400);
}

// Everything else is still the host's.
void others() {
    Host host;
    const auto scene = chapter(host, "<p><img src=\"a.png\"/></p>");
    assert(pictures(scene).size() == 1 && scene.svgs.empty());
    assert(std::ranges::find(host.asked, "a.png") != host.asked.end());
}

void replay() {
    Host host;
    const auto scene = chapter(host, "<p><img src=\"" + png_url + "\"/></p>");
    const auto copy = deserialize_scene(serialize_scene(scene));
    assert(copy.svgs.size() == 1 && copy.svgs[0].source == scene.svgs[0].source);
    const auto window = project_scene_window(scene, 0, 100);
    assert(pictures(window).size() == 1 && resource(window, pictures(window)[0]->text));
    assert(project_scene_window(scene, scene.height + 50, scene.height + 60).svgs.empty());
    (void)fit_standalone_plate(scene, 600, host);
    assert(host.asked.empty()); // the scene has the size
    const auto nodes = extract_text_nodes("<p>a<img src=\"" + png_url + "\"/>b</p>", "a.xhtml", host);
    assert(nodes.size() == 2 && host.asked.empty());
}
} // namespace

int main() {
    addresses();
    formats();
    drawings();
    styles();
    unreadable();
    others();
    replay();
}
