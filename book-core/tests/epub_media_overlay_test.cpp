#if defined(NDEBUG)
#error "Media overlay tests require assertions"
#endif
#include "book/core/epub_media_overlay.h"

#include <cassert>
#include <map>
#include <random>

namespace {
using namespace bookcore::epub;
using namespace std::chrono_literals;

struct Book final : bookcore::ResourceProvider {
    std::map<std::string, std::string, std::less<>> files;
    std::vector<std::string> reads;
    std::optional<bookcore::ResourceInfo> describe(std::string_view) const override { return {}; }
    bool read(std::string_view path, const bookcore::ResourceReadCallback& consume) override {
        reads.emplace_back(path);
        auto it = files.find(path);
        if (it == files.end()) return false;
        const auto& data = it->second;
        auto bytes = std::span(reinterpret_cast<const std::uint8_t*>(data.data()), data.size());
        return consume(bytes.first(bytes.size()/2)) && consume(bytes.subspan(bytes.size()/2));
    }
};

const std::string doc = R"(<smil xmlns="http://www.w3.org/ns/SMIL"
 xmlns:e="http://www.idpf.org/2007/ops" version="3.0"><head/><body>
 <par id="a"><text src="../one.xhtml#start"/>
   <audio src="../tape%20one.mp3" clipEnd="2.25s"/></par>
 <seq id="n" e:type="footnote sidebar" e:textref="../one.xhtml#note">
   <seq e:textref="../one.xhtml#table" e:type="table">
     <par><audio src="../tape%20one.mp3" clipBegin="0:00:03" clipEnd="00:04"/>
       <text src="../one.xhtml#%E6%B5%B7"/></par>
     <par e:type="pagebreak"><text src="../one.xhtml#pg"/></par>
   </seq>
   <par><text src="../one.xhtml#note"/><audio src="../tape%20one.mp3"
      clipBegin="1s" clipEnd="0.05min"/></par>
 </seq>
 <par><text src="../two.svg#start"/><audio src="../other.m4a" clipBegin="500ms"/></par>
</body></smil>)";

Book sample() {
    Book book;
    book.files["META-INF/container.xml"] =
        "<container><rootfiles><rootfile full-path='OPS/main.opf'/></rootfiles></container>";
    book.files["OPS/main.opf"] = R"(<package xmlns="http://www.idpf.org/2007/opf"
      prefix="mo: http://www.idpf.org/epub/vocab/overlays/#">
      <metadata>
       <meta property="media:duration">00:00:10</meta>
       <meta property="mo:duration" refines="#n%61rrated">10s</meta>
       <meta property="media:active-class">active</meta>
       <meta property="mo:playback-active-class">playing</meta>
       <meta property="mo:narrator">Sam</meta><meta property="media:narrator">Anna</meta>
      </metadata>
      <manifest>
       <item id="first" href="one.xhtml" media-type="application/xhtml+xml" media-overlay="narrated"/>
       <item id="second" href="two.svg" media-type="image/svg+xml" media-overlay="narrated"/>
       <item id="third" href="silent.xhtml" media-type="application/xhtml+xml"/>
       <item id="a" href="tape%20one.mp3" media-type="audio/mpeg"/>
       <item id="b" href="other.m4a" media-type="audio/mp4"/>
       <item id="narrated" href="timing%20files/part.smil" media-type="application/smil+xml"/>
      </manifest><spine><itemref idref="first"/><itemref idref="second"/><itemref idref="third"/></spine>
    </package>)";
    book.files["OPS/timing files/part.smil"] = doc;
    return book;
}

void clocks() {
    assert(parse_media_clock(" 123:23:11.68 ") == 123h + 23min + 11680ms);
    assert(parse_media_clock("59:59.9999995") == 1h);
    assert(parse_media_clock("0.5h") == 30min && parse_media_clock("1.125min") == 67500ms);
    assert(parse_media_clock("0.0004999ms") == 0us && parse_media_clock("0.000500ms") == 1us);
    assert(parse_media_clock("0.00000000014h") == 1us);
    assert(parse_media_clock("1.9") == 1900ms && parse_media_clock("0") == 0us);
    assert(parse_media_clock("9223372036854.775807s") == MediaTime::max());
    for (auto invalid : {"", "-1", "-0", "+1s", "1.2.3", "1.", ".1s", "nan", "3.5 s", "4e2",
                         "1:22", "0:1:01", "00:60", "60:01", "1:22:33s", "00:04.4ms", "2:0:2:2",
                         "00:00:90", "1.5seconds", "9223372036854.7758075", "9223372036854775808h"})
        assert(!parse_media_clock(invalid));
}

void package() {
    auto book = sample();
    auto pub = open_publication(book);
    const auto& metadata = pub.media_overlays;
    assert(metadata.duration == "00:00:10" && metadata.durations.at("narrated") == "10s");
    assert(metadata.active_class == "active" && metadata.playback_active_class == "playing");
    assert(metadata.narrators == (std::vector<std::string>{"Sam","Anna"}));
    assert(!read_media_overlay(book, pub, 2) && book.reads.size() == 2);
    pub.manifest[3].media_type = "AUDIO/MPEG";
    pub.manifest.back().media_type = "Application/SMIL+XML; charset=utf-8";
    auto overlay = read_media_overlay(book, pub, 1).value();
    assert(overlay.href == "OPS/timing files/part.smil" && book.reads.back() == overlay.href);
    assert(book.reads.size() == 3 && overlay.groups.size() == 3 && overlay.cues.size() == 5);
    const auto& group = overlay.groups[1];
    assert(group.id == "n" && group.first == 1 && group.last == 4 && group.parent == 0);
    assert(group.types == (std::vector<std::string>{"footnote","sidebar"}));
    assert(overlay.groups[2].parent == 1 && overlay.groups[2].text->fragment == "table");
    assert(overlay.cues[1].group == 2 && overlay.cues[1].text.fragment == "海");
    assert(overlay.cues[0].audio->begin == 0us && overlay.cues[1].audio->end == 4s);
    assert(!overlay.cues[2].audio && !overlay.cues[4].audio->end);

    const OverlayTimeline lazy(overlay);
    assert(!lazy.duration() && !lazy.seek(3250ms) && lazy.seek(2250ms)->cue == 1);
    assert(lazy.position(2)->elapsed == 3250ms && !lazy.position(2)->recording);
    assert(!lazy.position(3)->elapsed && lazy.position(3)->recording == 1s);
    assert(lazy.start_of("OPS/two.svg")->cue == 4 && !lazy.start_of("OPS/silent.xhtml"));
    assert(lazy.escape(1,"table")->cue == 3 && lazy.escape(2,"footnote")->cue == 4);
    assert(!lazy.escape(0,"table") && !lazy.position(1, 1s));
    assert(lazy.at_audio("OPS/other.m4a", 1h).at(0).cue == 4);

    PlaybackOptions options;
    options.recordings = {{"OPS/tape one.mp3", 3500ms}, {"OPS/other.m4a", 2s}};
    options.text[2] = 1500ms;
    const OverlayTimeline full(overlay, options);
    assert(full.duration() == 7750ms && full.seek(2750ms)->cue == 2);
    assert(!full.seek(-1us) && !full.seek(7750ms));
    assert(full.seek(4250ms)->recording == 1s && full.seek(6250ms)->recording == 500ms);
    assert(full.at_audio("OPS/tape one.mp3", 3500ms).empty());
    const auto overlap = full.at_audio("OPS/tape one.mp3", 2s);
    assert(overlap.size() == 2 && overlap[0].cue == 0 && overlap[1].cue == 3);
    assert(overlap[1].elapsed == 5250ms && overlap[1].offset == 1s);
    for (auto t = 0ms; t < 7750ms; t += 7ms) {
        auto p = full.seek(t).value();
        assert(p.elapsed == t && full.position(p.cue, p.offset) == p);
    }
    options.skip_types = {"footnote"};
    const OverlayTimeline filtered(overlay, options);
    assert(filtered.steps().size() == 2 && filtered.duration() == 3750ms);
    assert(filtered.seek(2250ms)->cue == 4 && !filtered.position(3));
    options.skip_types = {"pagebreak"};
    options.recordings["OPS/other.m4a"] = 500ms;
    assert(OverlayTimeline(overlay, options).duration() == 4750ms);
    assert(!OverlayTimeline(overlay, options).position(4));
}

void malformed() {
    auto book = sample();
    auto pub = open_publication(book);
    auto& source = book.files["OPS/timing files/part.smil"];
    const auto rejects = [&](const MediaOverlayLimits& limits = {}) {
        try { (void)read_media_overlay(book, pub, 0, limits); }
        catch (const PublicationError&) { return true; }
        return false;
    };
    assert(rejects({.maximum_cues=4}) && rejects({.maximum_output_bytes=100}));
    assert(rejects({.maximum_document_bytes=doc.size()-1}));
    MediaOverlayLimits limits;
    limits.xml.maximum_xml_depth = 4;
    assert(rejects(limits));
    for (const auto& [find, replace] : std::map<std::string,std::string>{
            {"clipEnd=\"2.25s\"", "clipEnd=\"0s\""}, {"500ms", "-1"}, {"0.05min","0.0000001s"},
            {"../one.xhtml#start", "../../%2e%2e/foo"}, {"../other.m4a", "https://example.org/track.mp3"},
            {"../one.xhtml#note", "../silent.xhtml"}, {"../tape%20one.mp3","../one.xhtml"},
            {"../two.svg#start", "../missing.xhtml"}, {"#%E6%B5%B7","#%FE"},
            {"id=\"a\"", "id=\"n\""}, {"<text src=", "<text src='a' src="},
            {"<head/>", "<head id='a'/>"},
            {"<par id=\"a\">", "<par><audio src='../other.m4a'/>"},
            {"<body>", "<body>stray"}, {"<head/>", "<body/>"}, {"<seq id=", "<par id="},
            {"www.w3.org/ns/SMIL","example.org/SMIL"}}) {
        source = doc;
        source.replace(source.find(find), find.size(), replace);
        assert(rejects());
    }
    source = "<smil><body><par><foreign:text src='../one.xhtml#start'/></par></body></smil>";
    assert(rejects());
    source = doc;
    pub.manifest[3].media_type = "audio/";
    assert(rejects());
    pub.manifest[3].media_type = "audio/mpeg";
    pub.manifest[0].media_overlay_id = "unknown";
    assert(rejects());
    pub.manifest[0].media_overlay_id = "b";
    assert(rejects());
}

void index_stress() {
    MediaOverlay m;
    const std::size_t count = 30000;
    m.groups = {{"", {}, {}, {}, 0, count}};
    std::mt19937 seed(110);
    for (std::size_t i = 0; i < count; ++i) {
        const auto start = MediaTime(seed() % 1000000);
        m.cues.push_back({{}, 0, {}, {"doc", ""}, MediaClip{"file", start, start + MediaTime(1+seed()%500)}});
    }
    const OverlayTimeline index(m);
    for (int i = 0; i < 150; ++i) {
        const auto t = MediaTime(seed()%1000000);
        std::vector<PlaybackPosition> expected;
        for (std::size_t j = 0; j < count; ++j) {
            const auto& clip = *m.cues[j].audio;
            if (clip.begin <= t && t < *clip.end)
                expected.push_back(index.position(j, t - clip.begin).value());
        }
        assert(index.at_audio("file", t) == expected);
    }
    m.cues[0].audio = MediaClip{"file", 0us, MediaTime::max()};
    try { const OverlayTimeline overflow(m); assert(false); }
    catch (const std::overflow_error&) {}
    m.groups[0].parent = 0;
    try { const OverlayTimeline invalid(m); assert(false); }
    catch (const std::invalid_argument&) {}
}
} // namespace

int main() {
    clocks();
    package();
    malformed();
    index_stress();
}
