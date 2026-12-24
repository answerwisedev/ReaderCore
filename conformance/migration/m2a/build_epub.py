#!/usr/bin/env python3
"""Build conformance/migration/m2a/nested.epub from the sources in this folder.

Deterministic: fixed member order and timestamps, mimetype stored first.
Usage: python3 build_epub.py [OUTPUT]  (default: nested.epub next to this script)
"""
import pathlib
import sys
import zipfile

HERE = pathlib.Path(__file__).resolve().parent
STAMP = (2026, 1, 1, 0, 0, 0)
CONTAINER = """<?xml version="1.0" encoding="UTF-8"?>
<container version="1.0" xmlns="urn:oasis:names:tc:opendocument:xmlns:container">
<rootfiles><rootfile full-path="OEBPS/package.opf" media-type="application/oebps-package+xml"/></rootfiles>
</container>
"""
PACKAGE = """<?xml version="1.0" encoding="UTF-8"?>
<package xmlns="http://www.idpf.org/2007/opf" version="3.0" unique-identifier="id" xml:lang="en">
<metadata xmlns:dc="http://purl.org/dc/elements/1.1/">
<dc:identifier id="id">urn:uuid:5d0d1f0e-9a1c-4d3e-8c11-2a2a6d9b02a0</dc:identifier>
<dc:title>M2a nested containers</dc:title>
<dc:language>en</dc:language>
<meta property="dcterms:modified">2026-01-01T00:00:00Z</meta>
</metadata>
<manifest>
<item id="nav" href="nav.xhtml" media-type="application/xhtml+xml" properties="nav"/>
<item id="chapter" href="chapter.xhtml" media-type="application/xhtml+xml"/>
<item id="css" href="nested.css" media-type="text/css"/>
<item id="plate-left" href="plate-left.svg" media-type="image/svg+xml"/>
<item id="plate-right" href="plate-right.svg" media-type="image/svg+xml"/>
<item id="mark" href="mark.svg" media-type="image/svg+xml"/>
</manifest>
<spine><itemref idref="chapter"/></spine>
</package>
"""
NAV = """<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE html>
<html xmlns="http://www.w3.org/1999/xhtml" xmlns:epub="http://www.idpf.org/2007/ops" xml:lang="en" lang="en">
<head><title>Contents</title></head>
<body><nav epub:type="toc"><ol><li><a href="chapter.xhtml">Nested containers</a></li></ol></nav></body>
</html>
"""
SOURCES = ["chapter.xhtml", "nested.css", "plate-left.svg", "plate-right.svg", "mark.svg"]


def add(archive, name, data, stored=False):
    info = zipfile.ZipInfo(name, STAMP)
    info.compress_type = zipfile.ZIP_STORED if stored else zipfile.ZIP_DEFLATED
    info.external_attr = 0o644 << 16
    archive.writestr(info, data)


def main():
    output = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else HERE / "nested.epub"
    with zipfile.ZipFile(output, "w") as archive:
        add(archive, "mimetype", b"application/epub+zip", stored=True)
        add(archive, "META-INF/container.xml", CONTAINER)
        add(archive, "OEBPS/package.opf", PACKAGE)
        add(archive, "OEBPS/nav.xhtml", NAV)
        for name in SOURCES:
            add(archive, "OEBPS/" + name, (HERE / name).read_bytes())
    print(output)


if __name__ == "__main__":
    main()
