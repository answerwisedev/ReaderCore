"""Check reading order against the EPUB source, independently of pagination and paint order."""

from argparse import ArgumentParser
from hashlib import sha256
import json
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
from xml.etree import ElementTree as ET
from zipfile import ZipFile

sys.dont_write_bytecode = True
from publication import FONT, NAME, build


def require(condition, message):
    if not condition:
        raise AssertionError(message)


def digest(data):
    return sha256(data).hexdigest()


def save(out, path, data):
    if out:
        (out / path).write_bytes(data)
    return dict(path=path, sha256=digest(data))


def source_order(root, notes, ruby):
    """Use the authored XHTML text and tails, including tails of skipped elements."""
    expected = []

    def add(language, raw):
        if raw and raw.strip():
            expected.append((language.lower(), " ".join(raw.split())))

    def visit(element, language):
        tag = element.tag.split("}")[-1]
        language = element.get("lang", language)
        if (element.get("aria-hidden") == "true" or element.get("id") == "proof" or
                element.get("role") in ("doc-backlink", "doc-pagebreak") or
                (tag == "aside" and not notes) or (tag == "rt" and not ruby)):
            return
        add(language, element.get("alt") if tag == "img" else element.text)
        for child in element:
            visit(child, language)
            add(language, child.tail)

    visit(root.find("{*}body"), root.get("lang"))
    return expected


def check_tree(nodes):
    require(nodes[0]["role"] == "document" and nodes[0]["parent"] == 0, "expected a document root")
    ids = {}
    for i, node in enumerate(nodes, 1):
        require(node["node"] == i and (i == 1 or 0 < node["parent"] < i), ("parent order", node))
        if node["id"]:
            require(node["id"] not in ids, ("duplicate id", node))
            ids[node["id"]] = node
        if node["role"] == "text":
            a, b = node["start"], node["end"]
            require(0 < a[0] == b[0] and 0 <= a[1] < b[1], ("invalid text range", node))
        else:
            require(node["start"] == node["end"] == [0, 0], ("unexpected source", node))
    expected = {"title": "heading", "return": "heading", "call": "note-reference", "note": "note",
                "rope": "paragraph", "view": "figure", "tower": "image", "caption": "caption",
                "page": "page-break"}
    for name, role in expected.items():
        require(name in ids and ids[name]["role"] == role, (name, role, ids.get(name)))
    require([ids[key]["level"] for key in ("title", "return")] == [1, 2], "heading hierarchy")
    require([(n["role"], n["href"]) for n in nodes if n["role"] in ("link", "note-reference", "backlink")]
            == [("note-reference", "#note"), ("link", "#return"), ("backlink", "#call")], "link roles")
    require(ids["call"]["parent"] == ids["rope"]["node"], "orphan note reference")
    require(ids["tower"]["parent"] == ids["caption"]["parent"] == ids["view"]["node"], "orphan artwork")
    require(ids["page"]["label"] == "12", "lost print page label")
    require([n["role"] for n in nodes if n["role"].startswith("ruby")] == ["ruby", "ruby-text"],
            "ruby structure")
    require("proof" not in ids and "wind" not in ids, "unprinted text or decorative image entered the tree")


def check_speech(order, expected):
    """Compare the source sequence without touching page numbers, text commands or screen boxes."""
    nodes = order["nodes"]
    spoken, previous = [], 0
    for step in order["speech"]:
        number = step["node"]
        require(previous < number <= len(nodes), ("repeated or unordered reading step", step))
        previous = number
        node = nodes[number - 1]
        spoken.append((node["language"].lower(), step["text"]))
        if node["role"] == "image":
            require(node["id"] == "tower" and step["text"] == node["label"] and
                    not step["ranges"], "incorrect image alternative")
        else:
            require(node["role"] == "text" and step["ranges"] == [
                dict(start=node["start"], end=node["end"])], ("incorrect source owner", step))
            if step["text"].startswith("¿Quién"):
                size = node["end"][1] - node["start"][1]
                require(size == len(step["text"].encode()), "Spanish offsets must count UTF-8 bytes")
    require(spoken == expected, ("spoken text differs from XHTML", spoken, expected))
    combined = "".join(s["separator"] + s["text"] for s in order["speech"])
    require("The Bell at Low Tide\nA rope hung" in combined and
            "the last crossing. Salt" in combined and
            "Vers le phare" + (" far" if order["includeRuby"] else "") + " on a plank" in combined,
            ("incorrect speech boundaries", combined))
    return [{k: s[k] for k in ("node", "text", "ranges", "separator")} for s in order["speech"]]


def check_geometry(scene, seen):
    """Compare speech highlights with independently projected word centers."""
    by_source = {}
    for step in scene["readingOrder"]["speech"]:
        for source in step["ranges"]:
            by_source[source["start"][0]] = step["highlights"]
        for box in step["highlights"]:
            for pos, dim in (("x", "width"), ("y", "height")):
                require(box[dim] > 0 and box[pos] >= -.01 and box[pos] + box[dim] <= scene[dim] + .01,
                        ("highlight outside the output", box))
    # The illustration has no text range. Its reading box must coincide with
    # the painted image, allowing one pixel for rounded raster coordinates.
    picture, = [i for i in scene["images"] if i["src"] == "EPUB/headland.svg"]
    alternate, = [s for s in scene["readingOrder"]["speech"] if not s["ranges"]]
    boxes = alternate["highlights"]
    visible = [f for f in scene["fragments"]
               if f["source"]["y"] <= picture["y"] + picture["height"] / 2
               < f["source"]["y"] + f["source"]["height"]]
    require(len(boxes) == len(visible), ("artwork projection", boxes, visible))
    for box, fragment in zip(boxes, visible):
        expected = dict(picture)
        for key in ("x", "y"):
            expected[key] += fragment["destination"][key] - fragment["source"][key]
        require(all(abs(box[k] - expected[k]) < 1 for k in ("x", "y", "width", "height")),
                ("image highlight moved", box, expected))
        seen.add("headland.svg")
    for text in scene["text"]:
        word = text["text"]
        if word not in PROBES:
            continue
        for fragment in scene["fragments"]:
            src, dst = fragment["source"], fragment["destination"]
            x = text["x"] + text["width"] / 2 - src["x"]
            y = text["y"] + text["height"] / 2 - src["y"]
            if not (0 <= x < src["width"] and 0 <= y < src["height"]):
                continue
            x, y = x + dst["x"], y + dst["y"]
            require(any(b["x"] <= x <= b["x"] + b["width"] and b["y"] <= y <= b["y"] + b["height"]
                        for b in by_source.get(text["node"], ())), ("missed word", word, scene["page"], x, y))
            require(word not in seen, ("repeated source word on another page", word, scene["page"]))
            seen.add(word)


PROBES = {"[1]", "Someone", "Vers", "far", "¿Quién", "She", "One"}


def profile(exe, book, root, work, out, strategy, width, font, reference):
    height = 500
    stem = f"{strategy}-{width}-{font}"
    png, report = work / "page.png", work / "scene.json"
    args = [exe, book, "--mode", "reader", "--width", width, "--height", height, "--font-size", font,
            "--json", report, "--output", png]
    args += ["--writing-mode", "horizontal-tb", "--paragraph", strategy]

    def render(*options):
        for file in (png, report):
            file.unlink(missing_ok=True)
        result = subprocess.run(list(map(str, [*args, *options])), capture_output=True, text=True, timeout=30)
        require(result.returncode == 0, (stem, options, result.returncode, result.stderr))
        scene = json.loads(report.read_bytes())
        require(scene["paragraphStrategy"] == strategy and scene["chapter"] == "EPUB/bell.xhtml" and
                not scene["warnings"] and not scene["missingGlyphs"], (stem, scene["warnings"]))
        require(("readingOrder" in scene) == ("--reading-order" in options), "reading order must be opt-in")
        return scene, png.read_bytes()

    plain, cold = render()
    require({i["src"] for i in plain["images"]} == {"EPUB/headland.svg", "EPUB/wind.svg"},
            "expected both images in the paint output")
    require("COAST" in [t["text"] for t in plain["text"]], "aria-hidden control is no longer painted")
    require({r["face"] for t in plain["text"] for r in t["runs"]} == {"book:EPUB/" + FONT.name},
            "unexpected font fallback")
    require(any(t["text"] == "Someone" and t["size"] == font for t in plain["text"]), "reader size ignored")
    row = dict(strategy=strategy, width=width, height=height, fontSize=font, pageCount=len(plain["pages"]), pages=[])

    def validate(scene, notes, ruby):
        order = scene["readingOrder"]
        require((order["includeNotes"], order["includeRuby"]) == (notes, ruby), "reading options changed")
        require(scene["pages"] == plain["pages"], (stem, "reading order altered pagination"))
        check_tree(order["nodes"])
        speech = check_speech(order, source_order(root, notes, ruby))
        require(reference.setdefault("nodes", order["nodes"]) == order["nodes"], (stem, "semantic tree changed"))
        require(reference.setdefault((notes, ruby), speech) == speech, (stem, "speech source ranges changed"))

    for notes, ruby in ((False, False), (True, False), (False, True), (True, True)):
        flags = ["--reading-order"]
        if notes:
            flags.append("--read-footnotes")
        if ruby:
            flags.append("--read-ruby")
        scene, image = render(*flags)
        require(image == cold, (stem, "speech options changed the page"))
        validate(scene, notes, ruby)
        if not notes and not ruby:
            row["defaultReport"] = save(out, stem + "-default.json", report.read_bytes())
    first = scene["readingOrder"]
    seen = set()
    for page in range(1, row["pageCount"] + 1):
        replay, image = render("--reading-order", "--read-footnotes", "--read-ruby",
                               "--cache-replay", "--resume", "--page", page)
        require(replay["page"] == page and replay["cacheBytes"] > 0 and replay["resumes"] > 0,
                (stem, "missing page, resume or cache replay"))
        if page == 1:
            require(replay["readingOrder"] == first and image == cold, (stem, "replay changed the first page"))
        validate(replay, True, True)
        check_geometry(replay, seen)
        row["pages"].append(dict(page=page, image=save(out, f"{stem}-{page}.png", image),
                                 report=save(out, f"{stem}-{page}.json", report.read_bytes())))
    required = PROBES | {"headland.svg"}
    require(seen == required, (stem, "missing visible probes", required - seen))
    return row


def check(exe, work, out):
    binary = digest(exe.read_bytes())
    book = work / NAME
    data = build()
    require(data == build(), "EPUB generation is not deterministic")
    book.write_bytes(data)
    with ZipFile(book) as epub:
        root = ET.fromstring(epub.read("EPUB/bell.xhtml"))
    if out:
        out.mkdir(parents=True, exist_ok=True)
        (out / NAME).write_bytes(data)
    reference = {}
    profiles = [profile(exe, book, root, work, out, strategy, width, font, reference)
                for strategy in ("greedy", "optimized") for width in (360, 640) for font in (18, 26)]
    require(len({p["pageCount"] for p in profiles}) > 1, "expected the layout to change")
    require(digest(exe.read_bytes()) == binary, "renderer changed during tests")
    summary = dict(rendererSHA256=binary, bookSHA256=digest(data), book=NAME, profiles=profiles)
    if out:
        (out / "report.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
        render_gallery(out, summary, reference)
    print("Verified reading order, languages, footnotes, ruby, replay and visible word highlights")


def render_gallery(out, summary, reference):
    # Always play back the core's own policy-specific step lists. A browser
    # need not interpret CSS or EPUB roles to decide what is spoken.
    modes = {str(int(notes) + 2 * int(ruby)): [s["node"] for s in reference[notes, ruby]]
             for notes in (False, True) for ruby in (False, True)}
    views = []
    for profile in summary["profiles"]:
        pages = []
        for item in profile["pages"]:
            data = json.loads((out / item["report"]["path"]).read_bytes())["readingOrder"]
            boxes = {s["node"]: s["highlights"] for s in data["speech"] if s["highlights"]}
            pages.append(dict(src=item["image"]["path"], boxes=boxes))
        views.append({**profile, "pages": pages})
    steps = [{key: s[key] for key in ("node", "text", "separator", "ranges")}
             for s in data["speech"]]
    payload = dict(nodes=reference["nodes"], steps=steps, modes=modes, views=views, book=summary["book"])
    template = Path(__file__).with_name("gallery.html").read_text(encoding="utf-8")
    (out / "index.html").write_text(template.replace("/*DATA*/", json.dumps(payload).replace("<", r"\u003c")),
                                    encoding="utf-8")


if __name__ == "__main__":
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("--out", type=Path)
    args = parser.parse_args()
    with TemporaryDirectory() as tmp:
        check(args.exe.resolve(), Path(tmp), args.out)
