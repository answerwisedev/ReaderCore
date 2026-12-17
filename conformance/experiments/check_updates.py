"""Replay deterministic local resource revisions. Each observation is a fresh layout.

The CLI has synchronous image_size/read_css callbacks. This probes reflow after
an arrival, not mid-render mutation, live invalidation or a shared cache hit.
"""

from pathlib import Path
import sys
import tempfile
from typing import NamedTuple

sys.dont_write_bytecode = True
from check import ROOT, render, require


QUOTE = "the trip across the bay"
SOURCE = ROOT.parent / "publication/notes.xhtml"
GEOMETRY = ("anchors", "images", "links", "pages", "text", "sceneHeight", "glyphs")


class Snapshot(NamedTuple):
    scroll: dict
    viewport: bytes
    page: dict
    paged: bytes
    quote: dict


def anchor(scene, key):
    return next(a for a in scene["anchors"] if a["id"] == key)


def compare(a, b, label):
    for field in GEOMETRY:
        require(a[field] == b[field], f"{label} changed {field}")


def observe(exe, path, save=False):
    preview = path.parent / "preview.png"
    quote = path.parent / "quote.bin"
    png = path.parent / "report.png"

    def frame(*opts):
        preview.unlink(missing_ok=True)
        return render(exe, path, 1, 360, 540, *opts)

    scroll = frame("--continuous", "--preview", preview)
    viewport = png.read_bytes()
    require(viewport == preview.read_bytes(), "Preview differs from final continuous viewport")
    stamps = dict(scroll["milestonesMs"])
    require(stamps["PreviewPaintComplete"] <= stamps["FullPaintComplete"], "Invalid preview order")
    if scroll["earlyPreview"]:
        require(scroll["timingsMs"]["previewPaint"] <= stamps["LayoutComplete"], "Late early preview")
    replay = frame("--continuous", "--cache-replay", "--resume")
    require(replay["cacheBytes"] > 0 and replay["resumes"] == len(scroll["pages"]), "Replay omitted")
    compare(scroll, replay, "Restoring the current scene")
    require(viewport == png.read_bytes(), "Replay changed the continuous viewport")

    page = frame("--preview", preview)
    paged = png.read_bytes()
    compare(scroll, page, "Composing the first page")
    # Rich HTML publishes the continuous viewport before note reservation.
    require(viewport == preview.read_bytes(), "Pagination changed the author-space preview")
    flags = ("--highlight", QUOTE, "--save-quote", quote) if save else ("--load-quote", quote)
    selected = frame(*flags)
    compare(scroll, selected, "Selecting text")
    require(selected["selection"]["text"] == QUOTE and selected["highlights"], "Lost saved quote")
    source = anchor(selected, "source")
    for box in selected["highlights"]:
        require(source["y"] <= box["y"] + box["height"] / 2 <= source["y"] + source["height"],
                "Stale highlight after resource change")
    return Snapshot(scroll, viewport, page, paged, selected)


def notes(snapshot):
    body, note = snapshot.page["fragments"]
    require(body["kind"] == 0 and note["kind"] == 4, "Missing page-bottom footnote")
    body = body["destination"]
    dst, src = note["destination"], note["source"]
    target = anchor(snapshot.page, "note")
    require(abs(src["y"] - target["y"]) < .01 and abs(src["height"] - target["height"]) < .01,
            "Unexpected footnote slice")
    require(body["y"] + body["height"] < dst["y"] and
            abs(dst["y"] + dst["height"] - snapshot.page["height"]) < .01, "Footnote overlaps body")
    return body["height"], dst["height"]


def scenario(exe, tmp, reserved):
    asset = ROOT / "images/beacon.png" if reserved else ROOT.parent / "layout/assets/hermit.svg"
    image = tmp / ("pending" + asset.suffix)
    css = tmp / "revision.css"
    path = tmp / "chapter.xhtml"
    size = 'width="90" height="120"' if reserved else ""
    doc = SOURCE.read_text(encoding="utf-8")
    doc = doc.replace("</style>", "img { display:block; max-width:100%; }</style>")
    doc = doc.replace("</head>", '<link rel="stylesheet" href="revision.css" type="text/css"/></head>')
    path.write_text(doc.replace("<body>", f'<body><img src="{image.name}" {size} alt=""/>'), encoding="utf-8")

    # Keep the document URL, DOM and linked filenames fixed throughout.
    css.write_text("/* Initial edition */", encoding="utf-8")
    missing = observe(exe, path, save=True)
    require(missing.scroll["warnings"] and all("image" in warning for warning in missing.scroll["warnings"]),
            f"Missing image not diagnosed: {missing.scroll['warnings']}")
    image.write_bytes(asset.read_bytes())
    loaded = observe(exe, path)
    require(not loaded.scroll["warnings"] and loaded.viewport != missing.viewport, "Missing image after arrival")
    require(loaded.quote["selection"] == missing.quote["selection"], "Image changed source anchors")
    photo, = loaded.scroll["images"]
    require(photo["src"] == image.name and photo["height"] > 0, "Wrong resolved image")
    if reserved:
        compare(loaded.scroll, missing.scroll, "Filling the reserved image box")
        require(loaded.quote["highlights"] == missing.quote["highlights"], "Reserved image moved text")
        return

    require(not missing.scroll["images"], "Review the fallback for an unknown image size")
    shift = anchor(loaded.scroll, "source")["y"] - anchor(missing.scroll, "source")["y"]
    require(abs(shift - photo["height"]) < .01 and
            loaded.quote["highlights"] != missing.quote["highlights"], "Missing intrinsic-size reflow")
    require(loaded.scroll["earlyPreview"], "Lost early preview on complete local resources")

    # Increase only the offscreen footnote. A stable continuous preview can
    # legitimately coexist with a different composed page and earlier break.
    css.write_text("#note {font-size:1.25em; line-height:1.6; width:50%;}", encoding="utf-8")
    expanded = observe(exe, path)
    body, note = notes(loaded)
    short_body, tall_note = notes(expanded)
    require(short_body < body and tall_note > note, "Footnote failed to reserve more space")
    require(expanded.viewport == loaded.viewport and expanded.paged != loaded.paged,
            "Offscreen note should change only paginated pixels on the first screen")

    css.write_text("body {font:24px/1.6 serif;}", encoding="utf-8")
    larger = observe(exe, path)
    require(larger.scroll["sceneHeight"] > loaded.scroll["sceneHeight"] and
            larger.viewport != loaded.viewport and larger.quote["highlights"] != loaded.quote["highlights"],
            "Linked stylesheet failed to reflow visible text")
    for snap in (expanded, larger):
        require(not snap.scroll["warnings"] and snap.quote["selection"] == loaded.quote["selection"],
                "Stylesheet changed the saved source range")

    # The current host returns empty CSS when a linked sheet is unavailable.
    # Check the fallback geometry and report whether the absence was surfaced.
    css.unlink()
    unavailable = observe(exe, path)
    compare(unavailable.scroll, loaded.scroll, "Absent stylesheet")
    require(unavailable.viewport == loaded.viewport, "Missing stylesheet changed the fallback viewport")
    require("External stylesheet is empty or unavailable" in unavailable.scroll["warnings"],
            "Absent external stylesheet must be diagnosed")

    # Reverting the same CSS URL restores the entire geometry and both frames.
    css.write_text("/* Initial edition */", encoding="utf-8")
    restored = observe(exe, path)
    compare(restored.scroll, loaded.scroll, "Restored stylesheet")
    require(restored.viewport == loaded.viewport and restored.paged == loaded.paged,
            "Restored resource version changed pixels")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: check_updates.py /path/to/reader-render")
    for reserved in (True, False):
        with tempfile.TemporaryDirectory() as tmp:
            scenario(Path(sys.argv[1]).resolve(), Path(tmp), reserved)
    print("Verified fresh layouts across local image and CSS changes, quote relocation and note pressure.")
