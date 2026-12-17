"""Offline reader-render checks. All input, output and archives live in a temporary directory."""
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory
from zipfile import ZIP_DEFLATED, ZipFile
import zlib


def png(width, height, rows=None):
    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))

    header = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    body = zlib.compress((b"\0" + b"\x17\xa0\x42" * width) * (rows or height))
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", body) + chunk(b"IEND", b"")


def test(executable, tmp):
    def render(source, spine=1, failure=False):
        output, report = tmp / "page.png", tmp / "page.json"
        for path in (output, report):
            if path.exists():
                path.unlink()
        result = subprocess.run([executable, source, "--width", "480", "--height", "640",
                                 "--spine", str(spine), "--output", output, "--json", report],
                                cwd=tmp, timeout=20, capture_output=True, text=True)
        if failure:
            assert result.returncode > 0 and result.stderr, (source, result)
            return
        assert result.returncode == 0, (source, result.stderr)
        data = output.read_bytes()
        assert data.startswith(b"\x89PNG\r\n\x1a\n") and struct.unpack(">II", data[16:24]) == (480, 640)
        return json.loads(report.read_text(encoding="utf-8")), data

    root = tmp / "publication"
    chapter = root / "OPS/text/first chapter.xhtml"
    chapter.parent.mkdir(parents=True)
    (root / "OPS/css").mkdir()
    (root / "OPS/images").mkdir()
    (root / "META-INF").mkdir()
    (root / "META-INF/container.xml").write_text(
        '<container xmlns="urn:oasis:names:tc:opendocument:xmlns:container"><rootfiles>'
        '<rootfile full-path="OPS/content.opf" media-type="application/oebps-package+xml"/>'
        '</rootfiles></container>', encoding="utf-8")
    (root / "OPS/content.opf").write_text(
        '<package xmlns="http://www.idpf.org/2007/opf"><metadata>'
        '<dc:language xmlns:dc="http://purl.org/dc/elements/1.1/">en</dc:language></metadata>'
        '<manifest><item id="one" href="text/first%20chapter.xhtml" media-type="application/xhtml+xml"/>'
        '<item id="two" href="text/next.xhtml" media-type="application/xhtml+xml"/></manifest>'
        '<spine><itemref idref="one"/><itemref idref="two"/></spine></package>', encoding="utf-8")
    chapter.write_text(
        '<html><head><link rel="stylesheet" href="../css/site.css"/></head>'
        '<body><p id="heading">First</p><img src="../images/green%20leaf.png?x=1#preview"/>'
        '<img src="../images/nested.svg"/></body></html>', encoding="utf-8")
    (chapter.parent / "next.xhtml").write_text('<html><body>Second</body></html>', encoding="utf-8")
    (root / "OPS/css/site.css").write_text('@import "inner.css";', encoding="utf-8")
    (root / "OPS/css/inner.css").write_text('#heading {width: 143px;}', encoding="utf-8")
    (root / "OPS/images/green leaf.png").write_bytes(png(32, 16))
    nested = root / "OPS/images/nested.svg"
    nested.write_text('<svg xmlns="http://www.w3.org/2000/svg" width="48" height="24">'
                      '<image href="green%20leaf.png" width="48" height="24"/></svg>', encoding="utf-8")
    epub = tmp / "sample.epub"
    with ZipFile(epub, "w") as archive:
        archive.writestr("mimetype", "application/epub+zip")
        for file in sorted(root.rglob("*")):
            if file.is_file():
                archive.write(file, file.relative_to(root).as_posix(), ZIP_DEFLATED)

    report, screen = render(epub)
    assert report["chapter"] == "OPS/text/first chapter.xhtml" and report["spine"] == 1
    assert any(a["id"] == "heading" and a["width"] == 143 for a in report["anchors"]), report
    images = {i["src"]: (i["width"], i["height"]) for i in report["images"]}
    assert images["OPS/images/green leaf.png"] == (32, 16), images
    assert images["OPS/images/nested.svg"] == (48, 24), images
    assert render(root)[1] == screen
    # The nested bitmap must affect painted pixels, not just SVG geometry.
    nested.write_text('<svg xmlns="http://www.w3.org/2000/svg" width="48" height="24"/>', encoding="utf-8")
    assert render(root)[1] != screen
    second, _ = render(epub, spine=2)
    assert "Second" in "".join(t["text"] for t in second["text"])
    render(epub, spine=3, failure=True)
    render(chapter, spine=2, failure=True)

    # Validate all destinations before the first write, including a quote
    # saved during selection and a later JSON report.
    def reject_overwrite(source, protected, *flags):
        before = protected.read_bytes()
        result = subprocess.run([executable, source, *flags], cwd=tmp,
                                timeout=20, capture_output=True, text=True)
        assert result.returncode > 0 and result.stderr, result
        assert protected.read_bytes() == before, protected

    safe = tmp / "existing.png"
    safe.write_bytes(b"original")
    reject_overwrite(root, chapter, "--output", chapter)
    other = chapter.parent / "next.xhtml"
    reject_overwrite(root, other, "--output", safe, "--json", other)
    reject_overwrite(root, nested, "--output", safe, "--preview", nested)
    reject_overwrite(root, chapter, "--output", safe, "--highlight", "First", "--save-quote", chapter)
    reject_overwrite(epub, safe, "--output", safe, "--json", tmp / "publication/../existing.png")
    assert safe.read_bytes() == b"original"

    alias = tmp / "alias.png"
    try:
        os.link(epub, alias)
    except OSError:  # Hard links require filesystem support.
        pass
    else:
        reject_overwrite(epub, epub, "--output", alias)
        alias.unlink()
        os.link(other, alias)
        reject_overwrite(root, other, "--output", alias)
        alias.unlink()
        os.link(safe, alias)
        reject_overwrite(epub, safe, "--output", safe, "--preview", alias)
        alias.unlink()
    try:
        alias.symlink_to(chapter)
    except OSError:
        pass
    else:
        reject_overwrite(root, chapter, "--output", alias)
        alias.unlink()
    # Replacing a regular output alongside the unpacked book remains valid.
    subprocess.run([executable, root, "--output", safe], cwd=tmp, timeout=20, check=True)
    assert safe.read_bytes().startswith(b"\x89PNG\r\n\x1a\n")

    # Escaping the standalone document root cannot apply an outside stylesheet.
    outside = tmp / "outside.css"
    outside.write_text("#heading {width: 71px;}", encoding="utf-8")
    document = root / "standalone.html"
    sources = ["../outside.css", "%2e%2e%2foutside.css", outside.as_uri()]
    try:
        (root / "linked.css").symlink_to(outside)
    except OSError:  # Some Windows runners cannot create symlinks.
        pass
    else:
        sources.append("linked.css")
    links = "".join('<link rel="stylesheet" href="' + href + '"/>' for href in sources)
    document.write_text(f'<html><head>{links}</head><body><p id="heading">Local</p></body></html>',
                        encoding="utf-8")
    standalone, _ = render(document)
    assert any(a["id"] == "heading" and a["width"] != 71 for a in standalone["anchors"])
    with ZipFile(epub, "a") as archive:
        archive.writestr("../escape", "not a book resource")
    render(epub, failure=True)
    assert not (tmp / "escape").exists()
    (root / "OPS/images/green leaf.png").write_bytes(png(8193, 1))
    render(root, failure=True)
    # An understated IHDR should also fail before allocating a full decoded image.
    (root / "OPS/images/green leaf.png").write_bytes(png(8, 1, rows=100))
    render(root, failure=True)


def test_navigation(executable, tmp):
    root, archive = tmp / "nav-book", tmp / "nav.epub"
    (root / "META-INF").mkdir(parents=True)
    (root / "OPS/text").mkdir(parents=True)
    (root / "META-INF/container.xml").write_text(
        '<container><rootfiles><rootfile full-path="OPS/book.opf" '
        'media-type="application/oebps-package+xml"/></rootfiles></container>', encoding="utf-8")
    package, nav = root / "OPS/book.opf", root / "OPS/nav.xhtml"
    first = root / "OPS/text/bridge#one.xhtml"
    for path, name in ((first, "a%20b"), (first.parent / "two.xhtml", "other")):
        path.write_text(
            '<html xmlns="http://www.w3.org/1999/xhtml"><head><title>River</title>'
            '<meta name="viewport" content="width=240,height=320"/></head>'
            f'<body><p id="{name}">Bank</p></body></html>', encoding="utf-8")
    opf = ('<package xmlns="http://www.idpf.org/2007/opf"><metadata></metadata><manifest>'
           '<item id="nav" properties="nav" href="nav.xhtml" media-type="application/xhtml+xml"/>'
           '<item id="a" href="text/bridge%23one.xhtml" media-type="application/xhtml+xml"/>'
           '<item id="b" href="text/two.xhtml" media-type="application/xhtml+xml"/>'
           '</manifest><spine><itemref idref="a" properties="page-spread-left"/>'
           '<itemref idref="b" properties="page-spread-right"/>'
           '<itemref idref="a" linear="no"/></spine></package>')
    package.write_text(opf, encoding="utf-8")
    link = '<li><a href="text/bridge%23one.xhtml#a%2520b">A &amp; B</a></li>'
    source = ('<html xmlns="http://www.w3.org/1999/xhtml" xmlns:epub="http://www.idpf.org/2007/ops">'
              '<body><nav epub:type="toc"><ol><li><span>River</span><ol>' + link +
              '<li><a href="text/two.xhtml#other">East</a></li>'
              '<li><a href="text/bridge%23one.xhtml#absent">Missing</a></li>'
              '<li><a href="https://example.org/">External</a></li></ol></li></ol></nav>'
              '<nav epub:type="landmarks"><ol><li><a epub:type="bodymatter chapter" role="doc-chapter" '
              'href="text/bridge%23one.xhtml">West</a></li></ol></nav>'
              '<nav role="doc-pagelist"><ol><li><a href="text/two.xhtml#other">2</a></li>'
              '<li><a href="#index">3</a></li></ol></nav></body></html>')
    nav.write_text(source, encoding="utf-8")
    with ZipFile(archive, "w") as book:
        book.writestr("mimetype", "application/epub+zip")
        for path in sorted(root.rglob("*")):
            if path.is_file():
                book.write(path, path.relative_to(root).as_posix(), ZIP_DEFLATED)

    def run(book, *args, error=None, report=True):
        path = tmp / "nav.json"
        flags = ["--json", path] if report else []
        result = subprocess.run([executable, book, "--width", "480", "--height", "320",
                                 "--output", tmp / "nav.png", "--cache-replay", *args, *flags],
                                cwd=tmp, timeout=20, capture_output=True, text=True)
        if error is not None:
            assert result.returncode > 0 and error in result.stderr, result
            return
        assert result.returncode == 0, result.stderr
        return json.loads(path.read_text(encoding="utf-8"))

    run(archive, "--navigation", error="requires --json", report=False)
    run(first, "--navigation", error="requires an EPUB")
    for args in ((), ("--paragraph", "optimized", "--resume")):
        page = run(archive, "--navigation", *args)
        navigation = page["navigation"]
        group, = navigation["toc"]
        assert group["title"] == "River" and group["resource"] is group["fragment"] is None
        west, east, missing, external = group["children"]
        assert west["resource"] == "OPS/text/bridge#one.xhtml" and west["fragment"] == "a%20b"
        assert west["title"] == "A & B" and west["spines"] == [1, 3]
        anchor = next(a for a in page["anchors"] if a["id"] == "a%20b")
        box = {k: anchor[k] for k in ("x", "y", "width", "height")}
        assert west["matches"] == [{"spine": 1, "status": "anchor", "box": box}]
        assert missing["matches"] == [{"spine": 1, "status": "missing", "box": None}]
        assert external["resource"] is external["fragment"] is None and not external["spines"]
        assert not external["matches"] and east["spines"] == [2] and not east["matches"]
        start, = navigation["landmarks"]
        assert start["types"] == ["bodymatter", "chapter"] and start["roles"] == ["doc-chapter"]
        assert start["fragment"] == ""
        assert start["matches"] == [{"spine": 1, "status": "start", "box": None}]
        second, index = navigation["pageList"]
        assert second["title"] == "2" and second["spines"] == [2] and not second["matches"]
        assert index["resource"] == "OPS/nav.xhtml" and not index["spines"] and not index["matches"]

    # A displayed fallback has a scene even when it has no direct spine entry.
    alternative = '<item id="x" href="original.bin" media-type="application/octet-stream" fallback="a"/>'
    package.write_text(opf.replace("</manifest>", alternative + "</manifest>").replace('idref="a"', 'idref="x"'),
                       encoding="utf-8")
    fallback = run(root, "--navigation")["navigation"]["toc"][0]["children"][0]
    assert not fallback["spines"] and fallback["matches"][0]["spine"] == 1
    assert fallback["matches"][0]["status"] == "anchor"

    fixed = ('<meta property="rendition:layout">pre-paginated</meta>'
             '<meta property="rendition:spread">landscape</meta>')
    package.write_text(opf.replace("</metadata>", fixed + "</metadata>"), encoding="utf-8")
    spread = run(root, "--spine", "2", "--navigation")
    left, right = spread["pages"]
    west, east = spread["navigation"]["toc"][0]["children"][:2]
    for node, sheet in ((west, left), (east, right)):
        a = next(a for a in sheet["anchors"] if a["id"] == node["fragment"])
        assert node["matches"] == [{"spine": sheet["spine"], "status": "anchor", "box": a["author"]}]
    assert right["anchors"][0]["display"]["x"] >= 240 > east["matches"][0]["box"]["x"]
    repeated = run(root, "--spine", "3", "--navigation", "--fixed-spread", "single")
    again = repeated["navigation"]["toc"][0]["children"][0]
    assert again["spines"] == [1, 3] and [m["spine"] for m in again["matches"]] == [3]

    # Ordinary rendering must not depend on a working navigation document.
    nav.unlink()
    assert "navigation" not in run(root)
    run(root, "--navigation", error="nav.xhtml")
    # Repeated links into a repeated spine would amplify the report quadratically.
    package.write_text(opf.replace("</spine>", '<itemref idref="a"/>' * 1000 + "</spine>"),
                       encoding="utf-8")
    nav.write_text(source.replace(link, link * 1000), encoding="utf-8")
    run(root, "--navigation", error="spine match budget")


if __name__ == "__main__":
    with TemporaryDirectory() as directory:
        test(Path(sys.argv[1]).resolve(), Path(directory))
        test_navigation(Path(sys.argv[1]).resolve(), Path(directory))
