"""Check an isolated SVG and bitmap plate with caption geometry and quote restore."""

from pathlib import Path
import struct
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
from build import COAST, build
from check import render, require

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "examples/render"))
from test_paint import read_png


def close(a, b, label):
    require(abs(a - b) <= .01, (label, a, b))


def bottom(box):
    return box["y"] + box["height"]


def anchors(scene):
    return {a["id"]: a for a in scene["anchors"]}


def check_fit(raw, fitted, width, height):
    before, after = anchors(raw), anchors(fitted)
    original, frame = before["plate"], after["plate"]
    caption, previous = after["caption"], before["caption"]
    gap = previous["y"] - bottom(before["beacon"])
    image, = fitted["images"]
    require(not fitted["warnings"] and not fitted["missingGlyphs"], "Incomplete illustration page")
    require(len(fitted["pages"]) == 1 and not fitted["pages"][0]["forced"], "Plate split or forced")
    close(fitted["sceneHeight"], height, "Scene height")
    close(image["width"], .75 * image["height"], "Intrinsic aspect ratio")
    close(image["width"] + 2 * image["x"], width, "Horizontal centering")
    close(image["y"], height - bottom(caption), "Vertical centering")
    close(image["y"], frame["y"], "Figure top")
    close(bottom(caption), bottom(frame), "Figure bottom")
    close(caption["y"] - bottom(image), gap, "Authored caption gap")
    close(caption["height"], previous["height"], "Caption height")
    close(image["height"], min(original["width"] / .75, height - 2 * original["y"] -
                               previous["height"] - gap), "Fit within both constraints")
    for field in ("x", "y", "width", "height"):
        close(image[field], after["beacon"][field], "Image anchor " + field)
    require(image["y"] >= 0 and image["x"] >= 0 and bottom(caption) <= height, "Plate clipped")
    require(raw["selection"] == fitted["selection"] and fitted["highlights"], "Quote changed")
    dy = caption["y"] - previous["y"]
    require(len(raw["text"]) == len(fitted["text"]), "Caption split differently")
    for old, new in zip(raw["text"], fitted["text"]):
        for key in ("text", "node", "begin", "end", "size", "x", "width", "height", "runs"):
            require(old[key] == new[key], ("Caption changed", key))
        for key in ("y", "baseline"):
            close(new[key], old[key] + dy, "Caption translation " + key)
    require(len(raw["highlights"]) == len(fitted["highlights"]), "Selection geometry changed")
    for old, box in zip(raw["highlights"], fitted["highlights"]):
        close(box["y"], old["y"] + dy, "Selection translated with caption")
        require(caption["y"] <= box["y"] and bottom(box) <= bottom(caption), "Highlight outside caption")
    return tuple(image[key] for key in ("x", "y", "width", "height"))


def check(exe, folder):
    book = folder / COAST.name
    book.write_bytes(build(COAST))
    png = folder / "report.png"
    quote = folder / "caption.quote"
    # Resume through the body-to-notes transition and compare a note-only
    # page with a fresh render of the same chapter.
    chapter = render(exe, book, 1, 360, 540)
    tail = next(i for i, page in enumerate(chapter["pages"], 1)
                if page["top"] == page["bottom"] and page["footnotes"])
    direct = render(exe, book, 1, 360, 540, "--page", str(tail))
    first = png.read_bytes()
    restored = render(exe, book, 1, 360, 540, "--page", str(tail), "--resume", "--cache-replay")
    require(restored["resumes"] == len(direct["pages"]), "Incomplete chapter resume")
    require(restored["fragments"] == direct["fragments"] and first == png.read_bytes(),
            "Note-only page changed after restore")
    # A wrapped caption, a narrow page, a landscape page with insufficient
    # height for the original figure, and larger reader typography.
    for width, height, mode in ((200, 430, []), (360, 540, []), (960, 260, []),
                                (720, 960, ["--mode", "reader", "--font-size", "26"])):
        boxes = []
        for spine in (2, 3):
            raw = render(exe, book, spine, width, height, *mode, "--highlight", "灯塔", "--save-quote", quote)
            flags = [*mode, "--fit-plate", "--load-quote", quote]
            direct = render(exe, book, spine, width, height, *flags)
            boxes.append(check_fit(raw, direct, width, height))
            first = png.read_bytes()
            replay = render(exe, book, spine, width, height, *flags, "--resume", "--cache-replay")
            require(replay["resumes"] == 1 and replay["cacheBytes"] > 0, "Replay or resume skipped")
            require(first == png.read_bytes(), "Replay changed image pixels")
            for key in ("anchors", "images", "text", "selection", "highlights", "fragments", "pages"):
                require(direct[key] == replay[key], ("Replay changed", key))
            if width == 200:
                require(len({row["baseline"] for row in direct["text"]}) >= 2, "Caption did not wrap")
            if width == 960:
                require(len(raw["pages"]) > 1, "Landscape sample no longer exercises overflow")
        require(boxes[0] == boxes[1], "SVG and bitmap geometry differ")

    # A single-page plate has one occupied half of a two-page spread.
    width, height = 360, 540
    for direction, origin in (("ltr", 0), ("rtl", width)):
        scene = render(exe, book, 2, width, height, "--fit-plate", "--spread", direction,
                       "--resume", "--cache-replay", "--highlight", "灯塔")
        require(struct.unpack(">II", png.read_bytes()[16:24]) == (2 * width, height), "Spread dimensions")
        fragment, = scene["fragments"]
        close(fragment["destination"]["x"], origin, "Spread destination")
        pixel = read_png(png)
        require(pixel(origin + width // 2, height // 2)[:3] != (255, 255, 255), "Missing image")
        require(pixel(width - origin + width // 2, height // 2)[:3] == (255, 255, 255), "Wrong page")
        highlight = scene["highlights"][0]
        y = int(highlight["y"] + highlight["height"] / 2)
        require(any(r > b and g > b for r, g, b, _ in
                    (pixel(origin + x, y) for x in range(int(highlight["x"]),
                                                        int(highlight["x"] + highlight["width"])))),
                "Caption selection missing from painted spread")

    for spine, height in ((1, 540), (2, 64)):
        result = subprocess.run([exe, book, "--spine", str(spine), "--fit-plate",
                                 "--height", str(height), "--output", png],
                                cwd=folder, capture_output=True, timeout=30)
        require(result.returncode > 0 and result.stderr, "Unsafe plate was silently accepted")
    print("Verified plate fit, caption ranges, selection, cache restore and both spread directions.")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: check_plate.py /path/to/reader-render")
    with tempfile.TemporaryDirectory() as tmp:
        check(Path(sys.argv[1]).resolve(), Path(tmp))
