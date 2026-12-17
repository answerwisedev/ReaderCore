"""Offline EPUB checks for mixed text, footnotes, quotes, plates and font coverage."""

from hashlib import sha256
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET
from zipfile import ZipFile, ZIP_STORED

sys.dont_write_bytecode = True
from build import BOOKS, COAST, STATION, ROOT, CJK_NOTICE, SERIF, SERIF_NOTICE, build


def require(ok, detail):
    if not ok:
        raise AssertionError(detail)


def digest_inputs():
    for line in (ROOT / "SHA256SUMS").read_text().splitlines():
        digest, key = line.split()
        path = ROOT / key
        data = (path.read_text(encoding="utf-8").encode()
                if path.suffix in (".txt", ".md", ".svg") else path.read_bytes())
        require(sha256(data).hexdigest() == digest, f"Changed asset {key}")


def check_font(data, characters):
    # The pinned CJK subsets use a Unicode BMP format-4 cmap. Inspect the
    # small set of tables needed by these fixtures without installing fontTools.
    def u16(buf, pos):
        return struct.unpack_from(">H", buf, pos)[0]

    records = (struct.unpack_from(">4sIII", data, 12 + 16 * n) for n in range(u16(data, 4)))
    tables = {tag.decode(): data[start:start + size] for tag, _, start, size in records}
    require({"vhea", "vmtx", "VORG", "GSUB", "GPOS", "cmap"} <= tables.keys(), "Missing vertical tables")
    require(u16(tables["vhea"], 34) > 0 and u16(tables["vmtx"], 0) > 0, "Empty vertical advances")
    for tag, features in (("GSUB", {"vert", "vrt2"}), ("GPOS", {"halt", "vhal"})):
        table = tables[tag]
        feature_list = table[u16(table, 6):]
        entries = (struct.unpack_from(">4sH", feature_list, 2 + 6 * i)
                   for i in range(u16(feature_list, 0)))
        present = {name.decode() for name, offset in entries if u16(feature_list, offset + 2)}
        require(features <= present, (tag, "missing features", features - present))
    cmap = tables["cmap"]
    for n in range(u16(cmap, 2)):
        platform, encoding, offset = struct.unpack_from(">HHI", cmap, 4 + n * 8)
        if (platform, encoding) == (3, 1) and u16(cmap, offset) == 4:
            break
    else:
        raise AssertionError("Missing Unicode BMP cmap")
    cmap = cmap[offset:]
    count = u16(cmap, 6) // 2
    covered = set()
    for i in range(count):
        end = u16(cmap, 14 + 2 * i)
        start = u16(cmap, 16 + 2 * (count + i))
        delta = u16(cmap, 16 + 2 * (2 * count + i))
        pos = 16 + 2 * (3 * count + i)
        distance = u16(cmap, pos)
        for code in range(start, end + 1):
            glyph = u16(cmap, pos + distance + 2 * (code - start)) if distance else code
            if glyph and (glyph + delta) % 65536:
                covered.add(chr(code))
    require(characters <= covered, f"Unmapped characters {sorted(characters - covered)}")


def check_package(book, path):
    payload = build(book)
    require(payload == build(book), "Non-deterministic book")
    path.write_bytes(payload)
    with ZipFile(path) as z:
        first = z.infolist()[0]
        require(first.filename == "mimetype" and first.compress_type == ZIP_STORED and not first.extra and
                z.read(first) == b"application/epub+zip" and z.testzip() is None, "Bad EPUB container")
        opf = ET.fromstring(z.read("EPUB/package.opf"))
        items = {i.attrib["id"]: i.attrib["href"] for i in opf.find("{*}manifest")}
        names = set(z.namelist()) - {"mimetype", "META-INF/container.xml", "EPUB/package.opf"}
        require({"EPUB/" + key for key in items.values()} == names, "Incomplete manifest")
        spine = opf.find("{*}spine")
        require(tuple(items[item.attrib["idref"]] for item in spine) == book.spine, "Spine order changed")
        toc = ET.fromstring(z.read("EPUB/nav.xhtml"))
        links = toc.findall(".//{*}nav[@{http://www.idpf.org/2007/ops}type='toc']//{*}a")
        require(tuple(link.attrib["href"] for link in links) == book.spine, "TOC mismatch")
        licenses = [pre.text for pre in toc.findall(".//{*}pre")]
        require(CJK_NOTICE.read_text(encoding="utf-8") in licenses, "Missing CJK OFL")
        if book == COAST:
            require(SERIF_NOTICE.read_text(encoding="utf-8") in licenses, "Missing Source Serif OFL")
            require(z.read("EPUB/fonts/" + SERIF.name) == SERIF.read_bytes(), "Latin face changed")
        else:
            require(spine.get("page-progression-direction") == "rtl", "Expected right-to-left pages")
            vertical, horizontal = [z.read("EPUB/" + key) for key in book.spine]
            require(vertical.replace(b"vertical-rl", b"horizontal-tb") == horizontal and
                    b"writing-mode: vertical-rl" in vertical, "Japanese sources diverged")
        characters = set(map(chr, range(32, 127)))
        for chapter in book.spine:
            doc = ET.fromstring(z.read("EPUB/" + chapter))
            characters.update("".join(doc.find("{*}body").itertext()).strip())
            characters.update(doc.findtext("{*}head/{*}title"))
            characters.update("".join(item.get("alt", "") for item in doc.iter()))
        font = next(key for key in names if key.startswith("EPUB/fonts/Field"))
        check_font(z.read(font), characters - {"\n", "\t", "\r"})
    print(sha256(payload).hexdigest(), book.name)


def render(exe, book, spine, width, height, *args):
    report = book.parent / "report.json"
    image = report.with_suffix(".png")
    for path in (report, image):
        if path.exists():
            path.unlink()
    cmd = [exe, book, "--width", str(width), "--height", str(height), "--spine", str(spine),
           "--json", report, "--output", image, *args]
    result = subprocess.run(cmd, cwd=book.parent, capture_output=True, timeout=30)
    require(result.returncode == 0, (cmd, result.stderr.decode(errors="replace")))
    scene = json.loads(report.read_bytes())
    require(image.read_bytes().startswith(b"\x89PNG\r\n\x1a\n"), cmd)
    require(scene["glyphs"] and not scene["missingGlyphs"], f"Missing text or glyphs in {cmd}")
    require(scene["spine"] == spine, "Wrong spine")
    return scene


def check_plates(exe, book):
    for width, height in ((360, 540), (720, 960), (960, 540)):
        geometry = []
        for index, ext in ((2, ".svg"), (3, ".png")):
            scene = render(exe, book, index, width, height)
            require(not scene["warnings"], scene["warnings"])
            require(len(scene["pages"]) == 1 and not scene["pages"][0]["forced"], "Separated plate")
            image, = scene["images"]
            caption = next(a for a in scene["anchors"] if a["id"] == "caption")
            require(image["src"] == "EPUB/images/beacon" + ext, "Missing plate")
            require(abs(image["width"] - image["height"] * .75) <= 1, "Distorted plate")
            require(image["x"] >= 0 and image["y"] >= 0 and image["width"] > 0 and
                    abs(2 * image["x"] + image["width"] - width) <= 1, "Plate outside page")
            require(image["y"] + image["height"] <= caption["y"] and
                    caption["y"] + caption["height"] <= height, "Caption clipped")
            geometry.append(tuple(image[key] for key in ("x", "y", "width", "height")))
        require(geometry[0] == geometry[1], "SVG and PNG geometry differ")


def check_notes(exe, book, scene, *options):
    anchors = {a["id"]: a for a in scene["anchors"]}
    short, long = anchors["short-note"], anchors["long-note"]
    require(short["height"] < scene["height"] < long["height"], "Invalid note sizes")
    require({"#short-note", "#long-note", "#short-ref", "#long-ref"} <=
            {link["href"] for link in scene["links"]}, "Missing reference or backlink")
    pieces = []
    body = []
    require(1 < len(scene["pages"]) < 50, "Unexpected page count")
    for page, letter in enumerate(scene["pages"], 1):
        current = render(exe, book, 1, scene["width"], scene["height"], *options, "--page", str(page))
        require(not current["warnings"] and not letter["forced"], (page, current["warnings"]))
        bottom = 0
        for fragment in current["fragments"]:
            source, target = fragment["source"], fragment["destination"]
            require(target["y"] >= bottom - .01, "Overlapping fragments")
            bottom = target["y"] + target["height"]
            require(bottom <= scene["height"] + .01, "Fragment extends beyond page")
            interval = (source["y"], source["y"] + source["height"])
            if fragment["kind"] == 4:
                pieces.append(interval)
            elif fragment["kind"] == 0:
                body.append(interval)
    for anchor in (short, long):
        start, end = anchor["y"], anchor["y"] + anchor["height"]
        ranges = [(a, b) for a, b in pieces if start - .01 <= a < end - .01]
        require(len(ranges) == 1 if anchor == short else len(ranges) > 1, ("Missing note", anchor))
        for a, b in ranges:
            require(abs(a - start) < .01 and a < b, f"Gap or overlap at {start}")
            start = b
        require(abs(start - end) < .01, "Lost note tail")
    # Audit the whole source range. The note tail used to appear both in
    # the page-bottom slices and again as body text near the end of the book.
    cursor = 0
    for start, end in body:
        require(abs(start - cursor) < .01 and end > start, "Body gap or overlap")
        cursor = end
    require(abs(cursor - short["y"]) < .01, "Missing body text or duplicated terminal notes")
    require(all(min(b, d) - max(a, c) <= .01 for a, b in pieces for c, d in body),
            "A footnote also appears in a body fragment")


def check_coast(exe, book):
    query = "水面比昨天高了一格。"
    selector = book.parent / "quote.bin"
    first = render(exe, book, 1, 360, 540, "--highlight", query, "--occurrence", "2", "--save-quote", selector)
    faces = {run["face"] for text in first["text"] for run in text["runs"]}
    require(faces == {"book:EPUB/fonts/FieldSC-Regular.otf", "book:EPUB/fonts/SourceSerif4-Regular.otf"}, faces)
    other = render(exe, book, 1, 720, 960, "--mode", "reader", "--font-size", "26", "--load-quote", selector)
    require(first["selection"] == other["selection"], "Quote changed after reflow")
    for scene in (first, other):
        require(not scene["warnings"] and scene["selection"]["text"] == query, scene["warnings"])
        south = next(a for a in scene["anchors"] if a["id"] == "south")
        require(scene["highlights"] and all(south["y"] <= box["y"] + box["height"]/2 <=
                south["y"] + south["height"] for box in scene["highlights"]), "Wrong quote occurrence")
    check_notes(exe, book, first)
    check_notes(exe, book, render(exe, book, 1, 720, 960))
    check_notes(exe, book, other, "--mode", "reader", "--font-size", "26")
    check_plates(exe, book)


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: check.py /path/to/reader-render")
    digest_inputs()
    exe = Path(sys.argv[1]).resolve()
    with tempfile.TemporaryDirectory() as tmp:
        for spec in BOOKS:
            check_package(spec, Path(tmp) / spec.name)
        check_coast(exe, Path(tmp) / COAST.name)
        horizontal = render(exe, Path(tmp) / STATION.name, 2, 480, 640)
        require(not horizontal["warnings"], horizontal["warnings"])
        require(all(run["face"] == "book:EPUB/fonts/FieldJP-Regular.otf" for t in horizontal["text"]
                    for run in t["runs"]), "Missing embedded Japanese face")
    print("Verified both EPUBs, fonts, note slices, quote restoration and SVG/PNG plates.")
