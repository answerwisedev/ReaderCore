"""Build The Long Way Home, a fixed-layout EPUB 3 edition of a marsh journal."""

from hashlib import sha256
from io import BytesIO
from pathlib import Path
import sys
from uuid import NAMESPACE_URL, uuid5
from xml.etree import ElementTree as ET
from xml.sax.saxutils import escape
from zipfile import ZipFile, ZipInfo

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parent
sys.path.insert(0, str(ROOT.parent / "typography"))
from build import CONTAINER, FONT, FONT_SHA

NAME = "the-long-way-home.epub"
TITLE = "The Long Way Home"
SPINE = (
    ("cover.xhtml", "rendition:page-spread-center"),
    ("west.xhtml", "page-spread-left"),
    ("east.xhtml", "page-spread-right"),
    ("flight.svg", ""),
    ("field.xhtml", ""),
    ("home.xhtml", "rendition:spread-none"),
)
ART = ("sun.svg", "marsh.svg", "reeds.svg", "dusk.svg")


def build():
    font = FONT.read_bytes()
    if sha256(font).hexdigest() != FONT_SHA:
        raise ValueError("Unexpected Source Serif 4 font")
    data = {"fonts/" + FONT.name: font, "journal.css": (ROOT / "journal.css").read_bytes()}
    manifest = [
        f'<item id="serif" href="fonts/{FONT.name}" media-type="font/otf"/>',
        '<item id="css" href="journal.css" media-type="text/css"/>',
        '<item id="nav" href="nav.xhtml" media-type="application/xhtml+xml" properties="nav"/>',
    ]
    toc, spine = [], []
    for name, properties in SPINE:
        key = Path(name).stem
        data[name] = (ROOT / name).read_bytes()
        root = ET.fromstring(data[name])
        svg = name.endswith(".svg")
        title = root.findtext("{*}title" if svg else "{*}head/{*}title")
        mime = "image/svg+xml" if svg else "application/xhtml+xml"
        manifest.append(f'<item id="{key}" href="{name}" media-type="{mime}"/>')
        attr = f' properties="{properties}"' if properties else ""
        spine.append(f'<itemref idref="{key}"{attr}/>')
        toc.append(f'<li><a href="{name}">{escape(title)}</a></li>')
    for name in ART:
        data[name] = (ROOT / name).read_bytes()
        manifest.append(f'<item id="{Path(name).stem}" href="{name}" media-type="image/svg+xml"/>')

    license_text = FONT.with_name("LICENSE-SourceSerif.md").read_text(encoding="utf-8")
    data["nav.xhtml"] = f"""<!DOCTYPE html>
<html xmlns="http://www.w3.org/1999/xhtml" xmlns:epub="http://www.idpf.org/2007/ops" lang="en" xml:lang="en">
<head><title>{TITLE}</title><style>pre {{ white-space: pre-wrap; }}</style></head>
<body>
<nav epub:type="toc"><h1>{TITLE}</h1><ol>
{chr(10).join(toc)}
</ol></nav>
<section><h2>Source Serif 4 Regular</h2><pre>{escape(license_text)}</pre></section>
</body></html>
""".encode()
    opf = f"""<?xml version="1.0" encoding="UTF-8"?>
<package xmlns="http://www.idpf.org/2007/opf" version="3.0" unique-identifier="uid">
<metadata xmlns:dc="http://purl.org/dc/elements/1.1/">
<dc:identifier id="uid">urn:uuid:IDENTIFIER</dc:identifier>
<dc:title>{TITLE}</dc:title><dc:creator>ReaderCore</dc:creator><dc:language>en</dc:language>
<meta property="dcterms:modified">2026-12-15T00:00:00Z</meta>
<meta property="rendition:layout">pre-paginated</meta>
<meta property="rendition:spread">landscape</meta>
</metadata>
<manifest>
{chr(10).join(manifest)}
</manifest>
<spine page-progression-direction="ltr">
{chr(10).join(spine)}
</spine>
</package>
"""
    digest = sha256(opf.encode())
    for name, content in sorted(data.items()):
        digest.update(name.encode() + b"\0" + sha256(content).digest())
    uid = uuid5(NAMESPACE_URL, "urn:sha256:" + digest.hexdigest())
    data["package.opf"] = opf.replace("IDENTIFIER", str(uid)).encode()
    output = BytesIO()
    with ZipFile(output, "w") as archive:
        def write(name, content):
            info = ZipInfo(name, date_time=(2026, 12, 15, 0, 0, 0))
            info.create_system = 3
            info.external_attr = 0o100644 << 16
            archive.writestr(info, content)

        write("mimetype", b"application/epub+zip")
        write("META-INF/container.xml", CONTAINER.encode())
        for name, content in sorted(data.items()):
            write("EPUB/" + name, content)
    return output.getvalue()


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: publication.py OUTPUT_DIRECTORY")
    path = Path(sys.argv[1]) / NAME
    path.parent.mkdir(parents=True, exist_ok=True)
    payload = build()
    path.write_bytes(payload)
    print(sha256(payload).hexdigest(), path)
