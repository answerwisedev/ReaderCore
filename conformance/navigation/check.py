"""Follow EPUB navigation targets through fixed spreads, reflow and cache replay."""

from argparse import ArgumentParser
from hashlib import sha256
import json
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
from zipfile import ZipFile

sys.dont_write_bytecode = True
from publication import NAME, build, fixed
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "examples/render"))
from test_paint import read_png


def require(condition, message):
    if not condition:
        raise AssertionError(message)


def save(out, filename, image):
    if out:
        (out / filename).write_bytes(image)
    return dict(path=filename, sha256=sha256(image).hexdigest())


def render(exe, book, spine, size, *options, navigation=True):
    png, report = book.with_suffix(".png"), book.with_suffix(".json")
    for path in (png, report):
        path.unlink(missing_ok=True)
    args = [exe, book, "--spine", spine, "--width", size[0], "--height", size[1],
            "--output", png, "--json", report, *options]
    if navigation:
        args.append("--navigation")
    result = subprocess.run(list(map(str, args)), capture_output=True, text=True, timeout=30)
    require(not result.returncode, (args, result.stderr))
    scene = json.loads(report.read_bytes())
    require(scene["spine"] == spine and not scene["warnings"] and not scene["missingGlyphs"],
            (args, scene["warnings"], scene["missingGlyphs"]))
    require(("navigation" in scene) == navigation, "navigation must be opt-in")
    if "--cache-replay" in options:
        require(scene["cacheBytes"] > 0, "expected cache replay")
    return scene, png.read_bytes()


def check_navigation(scene, missing=False):
    """Check the complete tree, including absence of matches for unloaded documents."""
    documents = scene["pages"] if scene.get("layoutEngine") == "fixed" else [scene]
    names = ["EPUB/" + name for name, _ in fixed.SPINE] + ["EPUB/notes.xhtml"]
    loaded = {}
    for doc in documents:
        spine = doc["spine"]
        require(doc["chapter"] == names[spine - 1], ("wrong resource", spine, doc["chapter"]))
        loaded[spine] = {a["id"]: a["author"] if "author" in a else
                         {k: a[k] for k in ("x", "y", "width", "height")} for a in doc["anchors"]}

    def node(title, spine, fragment="", kind="", role="", children=()):
        matches = []
        if spine in loaded:
            status, box = "start", None
            if fragment:
                if missing and fragment == "folio-7":
                    status = "missing"
                else:
                    require(fragment in loaded[spine], (spine, "lost anchor", fragment))
                    status, box = "anchor", loaded[spine][fragment]
            matches.append(dict(spine=spine, status=status, box=box))
        return dict(title=title, resource=names[spine - 1], fragment=fragment, spines=[spine],
                    types=[kind] if kind else [], roles=[role] if role else [],
                    children=list(children), matches=matches)

    expected = {
        "toc": [node(fixed.TITLE, 1), node("The lift", 2, "west"), node("The turn", 3, "east"),
                node("The flight line", 4), node("The eighth voice", 5), node("Nightfall", 6),
                node("Morning notes", 7, "morning", children=[node("The detour", 7, "détour")])],
        "landmarks": [node("Cover", 1, "title", "cover"), node("First entry", 2, "west", "bodymatter"),
                      node("Afterword", 7, "morning", "afterword")],
        "pageList": [node("7", 7, "folio-7", role="link")],
    }
    for section, entries in expected.items():
        actual = scene["navigation"][section]
        require(len(actual) == len(entries), (section, "entry count", len(actual)))
        for got, want in zip(actual, entries):
            require(got == want, (section, got, want))


def check_fixed(exe, book, out):
    size = (1103, 731)  # Source boxes must survive a non-unit spread transform.
    plan = [(1,), (2, 3), (4, 5), (6,)]
    views = []
    for i, spines in enumerate(plan):
        scene, image = render(exe, book, spines[0], size)
        check_navigation(scene)
        require(scene.get("layoutEngine") == "fixed" and tuple(p["spine"] for p in scene["pages"]) == spines,
                (spines, "fixed pairing"))
        previous = plan[i - 1][0] if i else None
        following = plan[i + 1][0] if i + 1 < len(plan) else 7
        require((scene["previousSpine"], scene["nextSpine"]) == (previous, following), "spine transition")
        replay, again = render(exe, book, spines[-1], size, "--cache-replay")
        check_navigation(replay)
        require(scene["navigation"] == replay["navigation"] and image == again, (spines, "spread changed"))
        if len(spines) == 2:
            require([p["side"] for p in scene["pages"]] == ["left", "right"], "reversed spread")
        view = dict(spines=spines, previous=previous, following=following)
        if spines == (2, 3):
            view["image"] = save(out, "spread.png", image)
        views.append(view)
    single, _ = render(exe, book, 3, (390, 780), "--cache-replay")
    require([p["spine"] for p in single["pages"]] == [3], "portrait loaded its neighbor")
    check_navigation(single)
    return views


def locate(scene, size, font):
    # Compare the resolved boxes against independent text commands. A zero-width
    # marker left at the prior line end can land on the preceding physical page.
    nav = scene["navigation"]
    chapter = nav["toc"][-1]
    sections = [(chapter, "Morning"), (chapter["children"][0], "Beyond"),
                (nav["pageList"][0], "Kingfishers")]
    pages = {}
    for entry, word in sections:
        box = entry["matches"][0]["box"]
        words = [t for t in scene["text"] if t["text"] == word]
        require(len(words) == 1, ("missing or ambiguous target", word))
        text = words[0]
        info = (scene.get("paragraphStrategy"), size, font, word, box, text["x"], text["y"])
        require(box["y"] <= text["y"] + text["height"] / 2 < box["y"] + box["height"]
                and abs(box["x"] - text["x"]) < 1, ("anchor missed its first word", info))
        if word != "Morning":
            require(text["size"] == font, ("reader font size", info))
        hits = [i for i, p in enumerate(scene["pages"], 1)
                if not p["blank"] and p["top"] <= box["y"] < p["bottom"]]
        require(len(hits) == 1, ("anchor outside one physical page", info))
        page = hits[0]
        sheet = scene["pages"][page - 1]
        require(sheet["top"] <= text["y"] + text["height"] / 2 < sheet["bottom"], ("wrong page", info))
        pages[entry["fragment"]] = page
    require(pages["morning"] == 1 and pages["folio-7"] > 1, ("expected pagination", pages))
    return pages


def check_reflow(exe, book, strategy, width, font, out):
    size = width, 500
    options = ["--mode", "reader", "--font-size", font]
    options += ["--writing-mode", "horizontal-tb", "--paragraph", strategy]
    scene, _ = render(exe, book, 7, size, *options)
    require(scene["paragraphStrategy"] == strategy, ("paragraph strategy", strategy))
    check_navigation(scene)
    pages = locate(scene, size, font)
    jump = [*options, "--page", pages["folio-7"]]
    replay, image = render(exe, book, 7, size, *jump, "--cache-replay", "--resume", "--highlight", "Kingfishers")
    check_navigation(replay)
    require(scene["navigation"] == replay["navigation"] and locate(replay, size, font) == pages,
            "replay changed navigation")
    require(replay["page"] == pages["folio-7"] and replay["selection"]["text"] == "Kingfishers"
            and replay["highlights"] and replay["resumes"], "jump did not select the expected word")
    # Sample inside the target itself. A changed PNG elsewhere on this page
    # would not demonstrate that the reader reached the marked word.
    marked = read_png(book.with_suffix(".png"))
    plain, _ = render(exe, book, 7, size, *jump, navigation=False)
    require(plain["pages"] == replay["pages"] and plain["anchors"] == replay["anchors"],
            "navigation changed the scene")
    baseline = read_png(book.with_suffix(".png"))
    word = next(t for t in plain["text"] if t["text"] == "Kingfishers")
    fragment, = plain["fragments"]
    x, y = (word[k] - fragment["source"][k] + fragment["destination"][k] for k in ("x", "y"))
    require(any(marked(x + dx, y + dy) != baseline(x + dx, y + dy)
                for dx in range(2, int(word["width"]), 3) for dy in range(2, int(word["height"]), 3)),
            "no visible highlight at the target word")
    record = save(out, f"{strategy}-{width}-{font}.png", image)
    destinations = {"folio-7": record}
    if out:
        for identifier, label in (("morning", "Morning"), ("détour", "Beyond")):
            chapter, png = render(exe, book, 7, size, *options, "--page", pages[identifier],
                                  "--cache-replay", "--highlight", label)
            require(chapter["page"] == pages[identifier] and chapter["selection"]["text"] == label
                    and chapter["highlights"] and chapter["navigation"] == scene["navigation"],
                    ("wrong chapter target", identifier, width, font))
            destinations[identifier] = save(out, f"{strategy}-{width}-{font}-{label}.png", png)
    return dict(strategy=strategy, width=width, height=size[1], fontSize=font, physicalPages=pages,
                pageCount=len(scene["pages"]), image=record, destinations=destinations)


def check_missing(exe, book):
    # Keep the broken reference out of the deliverable and preserve its target document.
    broken = book.with_name("missing.epub")
    with ZipFile(book) as source, ZipFile(broken, "w") as output:
        for info in source.infolist():
            data = source.read(info)
            if info.filename == "EPUB/notes.xhtml":
                data = data.replace(b'id="folio-7"', b'id="unlinked"')
            output.writestr(info, data)
    scene, _ = render(exe, broken, 7, (360, 500), "--cache-replay")
    check_navigation(scene, missing=True)


def check(exe, work, out):
    binary = sha256(exe.read_bytes()).hexdigest()
    data = build()
    require(data == build(), "unstable publication")
    book = work / NAME
    book.write_bytes(data)
    if out:
        out.mkdir(parents=True, exist_ok=True)
        (out / NAME).write_bytes(data)
    views = check_fixed(exe, book, out)
    profiles = []
    for strategy in ("greedy", "optimized"):
        runs = [check_reflow(exe, book, strategy, width, font, out)
                for width in (360, 640) for font in (18, 26)]
        require(len({r["physicalPages"]["folio-7"] for r in runs}) > 1,
                (strategy, "print marker never moved across physical pages"))
        profiles.extend(runs)
    check_missing(exe, book)
    require(sha256(exe.read_bytes()).hexdigest() == binary, "renderer changed during tests")
    report = dict(rendererSHA256=binary, book=NAME, bookSHA256=sha256(data).hexdigest(), fixed=views,
                  printPage="7", target="EPUB/notes.xhtml#folio-7", word="Kingfishers", profiles=profiles)
    if out:
        (out / "report.json").write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
        template = Path(__file__).with_name("gallery.html").read_text(encoding="utf-8")
        (out / "index.html").write_text(template.replace("/*DATA*/", json.dumps(report).replace("<", r"\u003c")),
                                        encoding="utf-8")
    print("Verified fixed spreads, nested TOC, landmarks, print page and missing target")


if __name__ == "__main__":
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("--out", type=Path)
    args = parser.parse_args()
    with TemporaryDirectory() as tmp:
        check(args.exe.resolve(), Path(tmp), args.out)
