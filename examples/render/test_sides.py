"""Physical pages, logical sides and EPUB progression in the reference CLI."""

import json
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
from zipfile import ZipFile

sys.dont_write_bytecode = True
from test_paint import read_png


WIDTH, HEIGHT = 240, 180
CHAPTER = """<html xmlns="http://www.w3.org/1999/xhtml" lang="en">
<head><title>Orchard</title><style>body,p {margin:0; padding:0; font:20px/30px serif}</style></head>
<body><p style="break-before:left">Maple</p><p style="break-before:left">Apricot</p>
<p style="break-before:verso">Cherries</p><p style="break-before:recto">Pears</p></body></html>"""


def require(condition, message):
    if not condition:
        raise AssertionError(message)


def publication(directory):
    root = directory / "book"
    (root / "META-INF").mkdir(parents=True)
    (root / "META-INF/container.xml").write_text(
        '<container xmlns="urn:oasis:names:tc:opendocument:xmlns:container"><rootfiles>'
        '<rootfile full-path="content.opf" media-type="application/oebps-package+xml"/>'
        '</rootfiles></container>', encoding="utf-8")
    (root / "content.opf").write_text(
        '<package xmlns="http://www.idpf.org/2007/opf"><metadata/><manifest>'
        '<item id="fruit" href="orchard.xhtml" media-type="application/xhtml+xml"/></manifest>'
        '<spine page-progression-direction="rtl"><itemref idref="fruit"/></spine></package>',
        encoding="utf-8")
    chapter = root / "orchard.xhtml"
    chapter.write_text(CHAPTER, encoding="utf-8")
    book = directory / "orchard.epub"
    with ZipFile(book, "w") as z:
        z.writestr("mimetype", "application/epub+zip")
        for file in sorted(root.rglob("*")):
            if file.is_file():
                z.write(file, file.relative_to(root).as_posix())
    return chapter, root, book


def check_map(data, direction, side, expected):
    require((data["progression"], data["firstSide"], data["openingSide"]) ==
            (direction, side, "left"), "Incorrect spine or CLI setting")
    require(data["resumes"] == len(expected) == len(data["pages"]), "Incomplete physical page replay")
    if data["layoutEngine"] == "flow":
        require(data["flowResumes"] == 3 and data["earlyPreview"], "Flow should commit four content slots")
        require([(f["page"], f["column"]) for f in data["flowFragments"]] ==
                [(i, 0) for i in range(4)], "Parity blanks consumed a content slot")
    else:
        require(not data["earlyPreview"], "Rich page preview requires confirmed boundaries")
    require((data["previewCommands"] == 0) == expected.startswith("_"), "Wrong first-page preview")
    require(not data["warnings"] and not data["missingGlyphs"] and data["cacheBytes"], "Incomplete scene")
    require("".join(t["text"] for t in data["text"]) == "MapleApricotCherriesPears", "Changed source")
    top = 0
    for page, label in zip(data["pages"], expected):
        logical = "recto" if (side == "left") == (direction == "rtl") else "verso"
        require(page["side"] == side and page["logicalSide"] == logical, f"Wrong parity at {page}")
        side = "right" if side == "left" else "left"
        require(page["top"] == top and page["blank"] == (label == "_"), f"Unexpected gap at {page}")
        require((page["bottom"] == top) == page["blank"], f"Blank consumed source at {page}")
        text = "".join(t["text"] for t in data["text"] if top <= t["y"] < page["bottom"])
        require((text[:1] or "_") == label, f"Unexpected content {text!r} at {page}")
        target = {"M": "left", "A": "verso", "C": "recto"}.get(label, "any")
        require(page["nextPageSide"] == target and page["required"] == (target != "any"),
                f"Lost author boundary at {page}")
        top = page["bottom"]
    require(top == data["sceneHeight"], "Unconsumed content")


def test(exe, directory):
    chapter, root, book = publication(directory)
    output, preview, report = (directory / name for name in ("page.png", "first.png", "layout.json"))

    def render(source, *args, reject=False):
        for path in (output, preview, report):
            path.unlink(missing_ok=True)
        result = subprocess.run([exe, source, "--width", str(WIDTH), "--height", str(HEIGHT),
                                 "--output", output, "--json", report, "--preview", preview,
                                 "--resume", "--cache-replay", *args], cwd=directory,
                                timeout=20, capture_output=True, text=True)
        if reject:
            require(result.returncode > 0 and result.stderr and not output.exists(), args)
            return
        require(result.returncode == 0, (source, args, result.stderr))
        return json.loads(report.read_bytes())

    for invalid in (("--first-side", "recto"), ("--progression", "left"), ("--progression", "")):
        render(chapter, *invalid, reject=True)

    # Underscores are physical parity blanks. Publisher left stays absolute
    # when direction changes, while verso and recto swap physical sides.
    cases = [(chapter, (), "ltr", "right", "_M_A_CP"),
             (chapter, ("--first-side", "left"), "ltr", "left", "M_A_CP"),
             (root, (), "rtl", "left", "M_ACP"),
             (book, (), "rtl", "left", "M_ACP"),
             (book, ("--progression", "ltr"), "ltr", "right", "_M_A_CP"),
             (chapter, ("--progression", "rtl", "--first-side", "right"), "rtl", "right", "_M_ACP")]
    for engine in ((), ("--paragraph", "greedy"), ("--paragraph", "optimized")):
        reference = None
        for source, flags, direction, first, pages in cases:
            data = render(source, *engine, *flags)
            check_map(data, direction, first, pages)
            require(bool(data["fragments"]) == (pages[0] != "_"), "Wrong opening fragments")
            require(output.read_bytes() == preview.read_bytes(), "Preview changed after pagination")
            if reference is None:
                reference = data["text"]
            require(reference == data["text"], "Physical page sides changed glyph placement")

        blank = render(chapter, *engine, "--highlight", "Maple")
        empty = output.read_bytes()
        require(not blank["fragments"] and empty == preview.read_bytes(), "A selection painted on a blank")
        ink = render(chapter, *engine, "--page", "2", "--highlight", "Maple")
        require(ink["selection"] == blank["selection"] and ink["fragments"] and output.read_bytes() != empty,
                "Lost the selection on the first content page")
        require(preview.read_bytes() == empty, "A page turn changed the preview")
        middle = render(chapter, *engine, "--page", "3")
        require(not middle["fragments"] and output.read_bytes() == empty, "Interior blank painted content")
        for order in ("ltr", "rtl"):
            spread = render(chapter, *engine, "--spread", order)
            fragment, = spread["fragments"]
            x0 = WIDTH if order == "ltr" else 0
            require(fragment["destination"]["x"] == x0, "A spread dropped the blank leaf")
            pixel = read_png(output)
            def has_ink(offset):
                return any(pixel(offset + x, y) != pixel(0, HEIGHT - 1)
                           for y in range(HEIGHT) for x in range(WIDTH))
            require(has_ink(x0) and not has_ink(WIDTH - x0), "Ink in the wrong half of the spread")

        scroll = render(chapter, *engine, "--continuous", "--progression", "rtl", "--first-side", "right")
        require(scroll["page"] == 0 and scroll["fragments"] and output.read_bytes() != empty and
                preview.read_bytes() == output.read_bytes(), "A parity blank obscured continuous content")
        if engine:
            require(len(scroll["pages"]) == 1 and not scroll["pages"][0]["blank"] and
                    scroll["openingSide"] == "any", "Continuous Flow retained forced page sides")


if __name__ == "__main__":
    with TemporaryDirectory() as work:
        test(Path(sys.argv[1]).resolve(), Path(work))
    print("Verified physical blanks, page sides, EPUB direction, preview, replay, spreads and continuous view.")
