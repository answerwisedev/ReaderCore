"""Check SMIL target identity and viewport projection without decoding audio."""

import json
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
from zipfile import ZipFile

sys.dont_write_bytecode = True
from test_paint import read_png


SMIL = """<smil xmlns="http://www.w3.org/ns/SMIL" xmlns:epub="http://www.idpf.org/2007/ops"
  version="3.0"><body id="book">
  <seq id="first" epub:type="chapter" epub:textref="../Text/a.xhtml">
    <par id="start"><text src="../Text/a.xhtml#caf%C3%A9"/>
      <audio src="../Audio/sea%20air.mp3" clipBegin="0.125s" clipEnd="1.5s"/></par>
    <par id="pause" epub:type="pagebreak"><text src="../Text/a.xhtml#end"/></par>
    <par id="again"><text src="../Text/a.xhtml#caf%C3%A9"/>
      <audio src="../Audio/sea%20air.mp3" clipBegin="1.5s" clipEnd="00:00:02.750"/></par>
    <par id="absent"><text src="../Text/a.xhtml#unknown"/></par>
    <par id="whole"><text src="../Text/a.xhtml"/></par>
  </seq>
  <par id="other"><text src="../Text/b.xhtml#caf%C3%A9"/>
    <audio src="../Audio/sea%20air.mp3" clipBegin="2750ms"/></par>
</body></smil>"""


def make_book(path, fixed=False, smil=SMIL):
    layout = '<meta property="rendition:layout">pre-paginated</meta>' if fixed else ""
    with ZipFile(path, "w") as book:
        book.writestr("mimetype", "application/epub+zip")
        book.writestr("META-INF/container.xml",
                      '<container xmlns="urn:oasis:names:tc:opendocument:xmlns:container">'
                      '<rootfiles><rootfile full-path="OPS/book.opf"/></rootfiles></container>')
        book.writestr("OPS/book.opf", f"""<package xmlns="http://www.idpf.org/2007/opf" version="3.0">
          <metadata>{layout}</metadata><manifest>
          <item id="a" href="Text/a.xhtml" media-type="application/xhtml+xml" media-overlay="sync"/>
          <item id="b" href="Text/b.xhtml" media-type="application/xhtml+xml" media-overlay="sync"/>
          <item id="c" href="Text/c.xhtml" media-type="application/xhtml+xml"/>
          <item id="sync" href="Sync/sea.smil" media-type="application/smil+xml"/>
          <item id="audio" href="Audio/sea%20air.mp3" media-type="audio/mpeg"/>
          <item id="shore" href="Art/shore.svg" media-type="image/svg+xml" media-overlay="plate"/>
          <item id="bay" href="Art/bay.svg" media-type="image/svg+xml"/>
          <item id="plate" href="Sync/shore.smil" media-type="application/smil+xml"/>
          </manifest><spine page-progression-direction="rtl">
          <itemref idref="a"/><itemref idref="b"/><itemref idref="c"/>
          <itemref idref="shore"/><itemref idref="bay"/>
          </spine></package>""")
        book.writestr("OPS/Sync/sea.smil", smil)
        book.writestr("OPS/Sync/shore.smil", """<smil xmlns="http://www.w3.org/ns/SMIL" version="3.0">
          <body><par><text src="../Art/shore.svg"/>
          <audio src="../Audio/sea%20air.mp3" clipEnd="2s"/></par>
          <par><text src="../Art/shore.svg#marker"/>
          <audio src="../Audio/sea%20air.mp3" clipBegin="2s" clipEnd="3s"/></par></body></smil>""")
        for landscape in ("shore", "bay"):
            book.writestr(f"OPS/Art/{landscape}.svg", f"""<svg xmlns="http://www.w3.org/2000/svg"
              viewBox="-5 10 120 60" aria-label="{landscape}">
              <rect x="-5" y="10" width="120" height="60" fill="navy"/>
              <g id="marker" transform="translate(65,40)">
                <text x="0" y="0" font-size="10" fill="white">Pier</text>
              </g></svg>""")
        # Only the manifest path and SMIL clocks matter to a geometry export.
        book.writestr("OPS/Audio/sea air.mp3", b"placeholder")
        for key, title in (("a", "<em>Été</em> marin"), ("b", "Tide"), ("c", "Appendix")):
            rule = "" if fixed else "#end { break-before:page }"
            book.writestr(f"OPS/Text/{key}.xhtml", f"""<html xmlns="http://www.w3.org/1999/xhtml">
              <head><title>Coast</title><meta name="viewport" content="width=300,height=180"/>
              <style>body,p {{ margin:0; padding:0; font:20px/28px serif }} {rule}</style></head>
              <body><p id="café">{title}</p><p id="end">Dusk</p></body></html>""")


def require(ok, detail):
    if not ok:
        raise AssertionError(detail)


def check_page(page, first, visible, left=0, right=320):
    order, sync = page["readingOrder"], page["mediaOverlay"]
    require(sync["href"] == "OPS/Sync/sea.smil" and len(sync["groups"]) == 2, sync)
    body, seq = sync["groups"]
    require(body == dict(id="book", parent=None, types=[], resource=None, fragment=None,
                         first=0, last=6), body)
    require(seq == dict(id="first", parent=0, types=["chapter"], resource="OPS/Text/a.xhtml",
                        fragment="", first=0, last=5), seq)
    cues = sync["cues"]
    require([c["id"] for c in cues] == ["start", "pause", "again", "absent", "whole", "other"], cues)
    start, pause, again, absent, whole, other = cues
    require([c["group"] for c in cues] == [1, 1, 1, 1, 1, 0], cues)
    require(sync["durationUs"] is None, sync["durationUs"])
    require([c["startUs"] for c in cues] == [0, 1375000, None, None, None, None], cues)
    require([c["durationUs"] for c in cues] == [1375000, None, 1250000, None, None, None], cues)
    audio = "OPS/Audio/sea air.mp3"
    for cue, begin, end in ((start, 125000, 1500000), (again, 1500000, 2750000), (other, 2750000, None)):
        require(cue["audio"] == dict(resource=audio, beginUs=begin, endUs=end), cue)
        require(cue["fragment"] == "café", cue)
    require(pause["types"] == ["pagebreak"] and pause["audio"] is None, pause)
    require(whole["fragment"] == "" and absent["fragment"] == "unknown", sync)
    for cue in cues:
        if cue is absent or cue["resource"] != page["chapter"]:
            require(cue["node"] is None and not cue["highlights"] and not cue["ranges"], cue)
            continue
        if cue is whole:
            require(cue["node"] == 1, cue)
        else:
            node = order["nodes"][cue["node"] - 1]
            require(node["id"] == cue["fragment"] and node["role"] == "paragraph", (node, cue))
        steps = [s for s in order["speech"] if cue is whole or (s["text"] == "Dusk") == (cue is pause)]
        for key in ("ranges", "highlights"):
            expected = [part for step in steps for part in step[key]]
            require(cue[key] == expected, (cue, key, expected))
        require(cue["ranges"] and bool(cue["highlights"]) == (cue["id"] in visible), cue)
        for b in cue["highlights"]:
            require(left <= b["x"] < b["x"] + b["width"] <= right + .001, (cue, left, right))
    local = start if first else other
    require(local["resource"] == page["chapter"] and len(local["ranges"]) == (2 if first else 1), local)
    require(all(start[key] == again[key] for key in ("node", "ranges", "highlights")), cues)


def check(exe, folder):
    path = folder / "sea.epub"
    make_book(path)
    output, report = folder / "screen.png", folder / "screen.json"

    def run(*flags, source=path, reject=None, with_json=True):
        output.unlink(missing_ok=True)
        report.unlink(missing_ok=True)
        args = ["--json", report] if with_json else []
        result = subprocess.run([exe, source, "--output", output, *args, *flags],
                                capture_output=True, text=True, timeout=30)
        if reject is not None:
            require(result.returncode > 0 and reject in result.stderr and not output.exists(),
                    (flags, result.stderr))
            return
        require(result.returncode == 0, (flags, result.stderr))
        return json.loads(report.read_bytes())

    html = folder / "page.xhtml"
    html.write_text("<p>Coast</p>", encoding="utf-8")
    run("--media-overlay", reject="--json", with_json=False)
    run("--media-overlay", source=html, reject="EPUB")
    for engine in ((), ("--paragraph", "optimized")):
        opts = (*engine, "--width", "320", "--height", "240")
        plain = run(*opts, "--reading-order")
        original = output.read_bytes()
        require("mediaOverlay" not in plain, plain.keys())
        opts += ("--media-overlay",)
        first = run(*opts)
        require(first["readingOrder"] == plain["readingOrder"] and output.read_bytes() == original,
                "Overlay export changed speech or rendered ink")
        check_page(first, True, {"start", "again", "whole"})
        cold = run(*opts, "--cache-replay", "--resume")
        require(cold["cacheBytes"] and cold["resumes"] > 1 and cold["mediaOverlay"] == first["mediaOverlay"],
                "SMIL targets changed after replay")
        if engine:
            require(cold["flowResumes"] > 0, "Missing cold Flow restore")
        check_page(run(*opts, "--page", "2"), True, {"pause", "whole"})
        both = run(*opts, "--spread", "rtl")
        check_page(both, True, {"start", "again", "whole", "pause"}, right=640)
        start, end = both["mediaOverlay"]["cues"][:2]
        require(start["highlights"][0]["x"] >= 320 > end["highlights"][0]["x"], "Wrong spread side")
        check_page(run(*opts, "--spine", "2"), False, {"other"})
        unbound = run(*opts, "--spine", "3", "--read-ruby")
        require(unbound["mediaOverlay"] is None and unbound["readingOrder"]["includeRuby"], unbound)

    # An SVG owns a canvas in a reflowable book. The following SVG must
    # remain a separate turn even if a facing view is preferred.
    opts = ("--spine", "4", "--width", "840", "--height", "480")
    plain = run(*opts)
    original = output.read_bytes()
    plate = run(*opts, "--fixed-spread", "facing", "--media-overlay", "--cache-replay", "--resume")
    require(plate["layoutEngine"] == "fixed" and len(plate["pages"]) == len(plain["pages"]) == 1 and
            plate["previousSpine"] == 3 and plate["nextSpine"] == 5 and
            "mediaOverlay" not in plain["pages"][0] and output.read_bytes() == original, plate)
    sheet = plate["pages"][0]
    cue, marker = sheet["mediaOverlay"]["cues"]
    require(sheet["side"] == "center" and sheet["mediaType"] == "image/svg+xml" and
            sheet["width"] == 120 and sheet["height"] == 60 and
            cue["node"] == 1 and cue["ranges"] == [] and
            cue["highlights"] == [sheet["images"][0]["display"]] == [sheet["destination"]], sheet)
    # The group sits to the right of the viewBox midpoint. Its highlight
    # must cover the actual label ink, even with an offset viewBox origin.
    order = sheet["readingOrder"]
    require(marker["node"] and order["nodes"][marker["node"] - 1]["id"] == "marker" and
            not marker["ranges"] and len(marker["highlights"]) == 1, marker)
    area, canvas = marker["highlights"][0], sheet["destination"]
    require(area["x"] > canvas["x"] + canvas["width"] / 2 and
            area["y"] > canvas["y"] and area["y"] + area["height"] < canvas["y"] + canvas["height"],
            (area, canvas))
    pixel = read_png(output)
    require(any(min(pixel(x, y)[:3]) > 200
                for y in range(int(area["y"]), int(area["y"] + area["height"]))
                for x in range(int(area["x"]), int(area["x"] + area["width"]))), "SVG label missed")

    make_book(path, fixed=True)
    opts = ("--media-overlay", "--width", "840", "--height", "420", "--cache-replay", "--resume")
    fixed = run(*opts, "--fixed-spread", "facing")
    require("mediaOverlay" not in fixed and len(fixed["pages"]) == 2, fixed.keys())
    check_page(fixed["pages"][0], True, {"start", "again", "whole", "pause"}, 420, 840)
    check_page(fixed["pages"][1], False, {"other"}, 0, 420)
    unbound = run(*opts, "--spine", "3", "--fixed-spread", "single")["pages"][0]
    require(unbound["mediaOverlay"] is None and unbound["readingOrder"], unbound)

    # Playback time follows cue order, even when the recording jumps backwards.
    make_book(path, smil="""<smil xmlns="http://www.w3.org/ns/SMIL" version="3.0"><body>
        <par><text src="../Text/a.xhtml#end"/>
          <audio src="../Audio/sea%20air.mp3" clipBegin="1.125s" clipEnd="3s"/></par>
        <par><text src="../Text/a.xhtml#caf%C3%A9"/>
          <audio src="../Audio/sea%20air.mp3" clipEnd="500ms"/></par>
        </body></smil>""")
    sync = run("--media-overlay")["mediaOverlay"]
    require(sync["durationUs"] == 2375000 and
            [(c["startUs"], c["durationUs"]) for c in sync["cues"]] ==
            [(0, 1875000), (1875000, 500000)], sync)

    # The default reader must not open the SMIL document.
    make_book(path, smil="<bad>")
    run("--reading-order")
    run("--media-overlay", "--spine", "3")
    run("--media-overlay", reject="reader-render:")
    print("Verified SMIL order, repeated and cross-chapter cues, viewport highlights and replay.")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: test_overlay.py /path/to/reader-render")
    with TemporaryDirectory() as tmp:
        check(Path(sys.argv[1]).resolve(), Path(tmp))
