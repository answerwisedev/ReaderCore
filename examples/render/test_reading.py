"""Opt-in reading order and speech geometry across the three rendering paths."""

import json
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
from zipfile import ZipFile


CHAPTER = """<html xmlns="http://www.w3.org/1999/xhtml" lang="en">
<head><title>Metadata only</title><style>
body, h1, p, aside { margin:0; padding:0; font:18px/26px serif; }
#end { break-before:page; }
</style></head><body>
<h1 id="opening">Orchard</h1>
<p>The <ruby>pear<rt>pair</rt></ruby> ripens in <span lang="fr">été</span>.
<span aria-hidden="true">Decoration</span><a role="doc-noteref" href="#n">[1]</a></p>
<p id="end">Harvest</p>
<aside role="doc-footnote" id="n">August</aside>
</body></html>"""


def spread(path):
    with ZipFile(path, "w") as book:
        book.writestr("mimetype", "application/epub+zip")
        book.writestr("META-INF/container.xml",
                      '<container xmlns="urn:oasis:names:tc:opendocument:xmlns:container">'
                      '<rootfiles><rootfile full-path="book.opf"/></rootfiles></container>')
        book.writestr("book.opf", """<package xmlns="http://www.idpf.org/2007/opf" version="3.0">
          <metadata><meta property="rendition:layout">pre-paginated</meta></metadata>
          <manifest><item id="a" href="a.xhtml" media-type="application/xhtml+xml"/>
          <item id="b" href="b.xhtml" media-type="application/xhtml+xml"/>
          <item id="seed" href="seed.svg" media-type="image/svg+xml"/></manifest>
          <spine page-progression-direction="rtl"><itemref idref="a"/><itemref idref="b"/>
          <itemref idref="seed"/></spine>
          </package>""")
        book.writestr("seed.svg", """<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 96 64"
          id="seed" aria-label="Seedling"><title>Seedling</title>
          <ellipse fill="green" cx="48" cy="32" rx="30" ry="10"/></svg>""")
        for key, text in (("a", "Apricot"), ("b", "Peach")):
            book.writestr(key + ".xhtml", f"""<html xmlns="http://www.w3.org/1999/xhtml">
              <head><meta name="viewport" content="width=320,height=200"/></head>
              <body><h1 id="opening">{text}</h1>
              <img id="leaf" alt="{text} leaf" src="seed.svg" width="96" height="64"/></body></html>""")


def require(ok, detail):
    if not ok:
        raise AssertionError(detail)


def step(order, text):
    matches = [s for s in order["speech"] if text in s["text"]]
    require(len(matches) == 1, (text, matches))
    return matches[0]


def visible(item, left, right, height):
    require(item["highlights"], item)
    for b in item["highlights"]:
        require(left <= b["x"] < b["x"] + b["width"] <= right + .001 and
                0 <= b["y"] < b["y"] + b["height"] <= height + .001, (item, left, right))


def covers_image(item, page):
    # Address the rendered image, whose origin may differ from the anchor's
    # fractional CSS position. An alternate label has no DOM text offsets.
    target = page["images"][0]["display"]
    x, y = target["x"] + target["width"] / 2, target["y"] + target["height"] / 2
    require(not item["ranges"] and any(b["x"] <= x < b["x"] + b["width"] and
            b["y"] <= y < b["y"] + b["height"] for b in item["highlights"]), item)


def check(exe, directory):
    chapter = directory / "orchard.xhtml"
    chapter.write_text(CHAPTER, encoding="utf-8")
    output, report = directory / "out.png", directory / "out.json"

    def render(source, *args, reject=False):
        output.unlink(missing_ok=True)
        report.unlink(missing_ok=True)
        flags = [] if reject else ["--json", report]
        run = subprocess.run([exe, source, "--output", output, *flags, *args],
                             capture_output=True, text=True, timeout=20)
        if reject:
            require(run.returncode > 0 and "require" in run.stderr
                    and not output.exists(), (args, run.stderr))
            return
        require(run.returncode == 0, (args, run.returncode, run.stderr))
        data = json.loads(report.read_bytes())
        require(not data["warnings"] and not data["missingGlyphs"], data["warnings"])
        return data

    render(chapter, "--reading-order", reject=True)
    for flag in ("--read-ruby", "--read-footnotes"):
        render(chapter, "--json", report, flag, reject=True)

    for engine in ((), ("--paragraph", "greedy")):
        args = (*engine, "--width", "320", "--height", "240")
        require("readingOrder" not in render(chapter, *args), "Unexpected default reading order")
        original = output.read_bytes()
        args += ("--reading-order",)
        direct = render(chapter, *args)["readingOrder"]
        require(output.read_bytes() == original, "Semantic extraction changed the page")
        cold = render(chapter, *args, "--resume", "--cache-replay", "--preview", directory / "preview.png")
        require(direct == cold["readingOrder"] and cold["cacheBytes"] and cold["resumes"] > 1,
                "Reading order changed on replay")
        if engine:
            require(cold["flowResumes"] > 0, "Missing cold Flow checkpoint")
        nodes = direct["nodes"]
        require(all(n["node"] == i and 0 <= n["parent"] < i for i, n in enumerate(nodes, 1)), nodes)
        require(any(n["id"] == "opening" and n["role"] == "heading" and n["level"] == 1
                    for n in nodes), nodes)
        require(any(n["role"] == "note-reference" and n["href"] == "#n" for n in nodes), nodes)
        french = step(direct, "été")
        leaf = nodes[french["node"] - 1]
        require(leaf["language"] == "fr" and leaf["role"] == "text" and
                leaf["end"][1] - leaf["start"][1] == len("été".encode()) and
                french["ranges"] == [{"start": leaf["start"], "end": leaf["end"]}], french)
        visible(step(direct, "Orchard"), 0, 320, 240)
        require(not step(direct, "Harvest")["highlights"], "Off-screen highlight")
        last = render(chapter, *args, "--page", "2")["readingOrder"]
        require(not step(last, "Orchard")["highlights"], "Previous-page highlight")
        visible(step(last, "Harvest"), 0, 320, 240)
        both = render(chapter, *args, "--spread", "rtl")["readingOrder"]
        visible(step(both, "Orchard"), 320, 640, 240)
        visible(step(both, "Harvest"), 0, 320, 240)
        for flags in ((), ("--read-footnotes",), ("--read-ruby",), ("--read-footnotes", "--read-ruby")):
            order = render(chapter, *args, *flags)["readingOrder"] if flags else direct
            require(order["nodes"] == nodes, "Speech preference changed the source tree")
            spoken = " ".join(s["text"] for s in order["speech"])
            require("pear" in spoken and "Decoration" not in spoken and "Metadata" not in spoken, spoken)
            for word, key, flag in (("August", "includeNotes", "--read-footnotes"),
                                    ("pair", "includeRuby", "--read-ruby")):
                require(order[key] == (flag in flags) and spoken.count(word) == int(order[key]), spoken)
            # Flow paints this footnote on the first page. Its DOM position
            # still follows the second page's final paragraph.
            if order["includeNotes"]:
                require(spoken.index("Harvest") < spoken.index("August"), spoken)

    boundary = directory / "boundaries.xhtml"
    boundary.write_text("""<html lang="en"><body>
      <div>Turn</div><div>left</div><span style="display:block">here.</span>
      <p>tele<span style="display:none"> </span>phone <b>A</b> <em>B</em></p>
      <p>See <span style="visibility:hidden">secret</span> Paris</p>
      <h2 aria-labelledby="cap m cap">Title</h2>
      <div id="cap" hidden="">Cat<br/>bird</div>
      <div id="m" hidden=""><math style="display:none"><semantics><mi>x</mi>
        <annotation>PRIVATE</annotation></semantics></math></div>
      <p><math><mfrac><mn>1</mn><mn>2</mn></mfrac></math> of a mile</p>
      </body></html>""", encoding="utf-8")
    for engine in ((), ("--paragraph", "greedy")):
        raw = render(boundary, *engine, "--reading-order", "--cache-replay", "--resume")
        require(raw["layoutEngine"] == ("flow" if engine else "litehtml"), raw["layoutEngine"])
        combined = "".join(s["separator"] + s["text"] for s in raw["readingOrder"]["speech"])
        require(combined == "Turn\nleft\nhere.\ntelephone A B\nSee Paris\nCat bird x\n(1) / (2) of a mile",
                combined)
        require(all("secret" not in t["text"] for t in raw["text"]), "Hidden text painted")

    book = directory / "fruit.epub"
    spread(book)
    args = ("--width", "880", "--height", "420", "--fixed-spread", "facing")
    plain = render(book, *args)
    require(all("readingOrder" not in p for p in plain["pages"]), "Unexpected fixed-page tree")
    direct = render(book, *args, "--reading-order")
    cold = render(book, *args, "--reading-order", "--cache-replay", "--resume")
    require(len(cold["pages"]) == 2 and cold["resumes"] == 2 and cold["cacheBytes"], "Missing spread")
    for i, text in enumerate(("Apricot", "Peach")):
        page = cold["pages"][i]
        order = page["readingOrder"]
        require(order == direct["pages"][i]["readingOrder"] and
                [s["text"] for s in order["speech"]] == [text, text + " leaf"],
                "Fixed pages lost or shared their reading order")
        item, image = order["speech"]
        visible(item, 440 * (1 - i), 440 * (2 - i), 420)
        target = next(t["display"] for t in page["text"] if t["text"] == text)
        require(any(b["x"] < target["x"] + target["width"] and b["x"] + b["width"] > target["x"]
                    and b["y"] < target["y"] + target["height"] and b["y"] + b["height"] > target["y"]
                    for b in item["highlights"]), "Speech highlight missed the fixed-page text")
        visible(image, 440 * (1 - i), 440 * (2 - i), 420)
        covers_image(image, page)

    plate = render(book, *args, "--spine", "3", "--reading-order", "--cache-replay")["pages"][0]
    image = step(plate["readingOrder"], "Seedling")
    covers_image(image, plate)
    print("Verified reading order, speech preferences, UTF-8 anchors, spreads and cache replay.")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: test_reading.py /path/to/reader-render")
    with TemporaryDirectory() as tmp:
        check(Path(sys.argv[1]).resolve(), Path(tmp))
