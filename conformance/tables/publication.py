"""Create the self-contained two-chapter tide ledger, using only the standard library."""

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
from build import CONTAINER, FONT, FONT_SHA, FACES

TITLE = "The Bell in the Fog"
NAME = "north-bank-ledger.epub"
CHAPTERS = {"watch": ROOT / "watch.xhtml", "table": ROOT.parent / "publication/table.xhtml"}


def build():
    font = FONT.read_bytes()
    if sha256(font).hexdigest() != FONT_SHA:
        raise ValueError("Unexpected Source Serif 4 font")
    data = {FONT.name: font, "assets/buoy.svg": (ROOT / "assets/buoy.svg").read_text(encoding="utf-8").encode()}
    manifest = [f'<item id="font" href="{FONT.name}" media-type="font/otf"/>',
                '<item id="buoy" href="assets/buoy.svg" media-type="image/svg+xml"/>',
                '<item id="nav" href="nav.xhtml" media-type="application/xhtml+xml" properties="nav"/>']
    toc, spine = [], []
    for key, path in CHAPTERS.items():
        html = path.read_text(encoding="utf-8")
        if key == "table":
            html = html.replace("<html ", '<html xml:lang="en" ', 1)
            html = html.replace("26px serif", '26px "Source Serif 4", serif')
        data[path.name] = html.replace("<style>", "<style>\n" + FACES, 1).encode()
        title = escape(ET.fromstring(html).findtext("{*}head/{*}title"))
        toc.append(f'<li><a href="{path.name}">{title}</a></li>')
        manifest.append(f'<item id="{key}" href="{path.name}" media-type="application/xhtml+xml"/>')
        spine.append(f'<itemref idref="{key}"/>')
    notice = escape(FONT.with_name("LICENSE-SourceSerif.md").read_text(encoding="utf-8"))
    data["nav.xhtml"] = f"""<!DOCTYPE html>
<html xmlns="http://www.w3.org/1999/xhtml" xmlns:epub="http://www.idpf.org/2007/ops" lang="en" xml:lang="en">
<head><title>{TITLE}</title><style>pre {{ white-space:pre-wrap; }}</style></head>
<body><nav epub:type="toc"><h1>{TITLE}</h1><ol>{''.join(toc)}</ol></nav>
<section><h2>Source Serif 4 Regular</h2><pre>{notice}</pre></section></body>
</html>""".encode()
    digest = sha256()
    for name, resource in sorted(data.items()):
        digest.update(name.encode() + b"\0" + sha256(resource).digest())
    uid = uuid5(NAMESPACE_URL, "urn:sha256:" + digest.hexdigest())
    data["package.opf"] = f"""<?xml version="1.0" encoding="UTF-8"?>
<package xmlns="http://www.idpf.org/2007/opf" version="3.0" unique-identifier="uid">
<metadata xmlns:dc="http://purl.org/dc/elements/1.1/">
<dc:identifier id="uid">urn:uuid:{uid}</dc:identifier>
<dc:title>{TITLE}</dc:title><dc:creator>ReaderCore</dc:creator><dc:language>en</dc:language>
<meta property="dcterms:modified">2026-12-15T00:00:00Z</meta>
</metadata>
<manifest>{chr(10).join(manifest)}</manifest>
<spine>{chr(10).join(spine)}</spine>
</package>""".encode()
    buf = BytesIO()
    with ZipFile(buf, "w") as book:
        def write(name, content):
            entry = ZipInfo(name, date_time=(2026, 12, 15, 0, 0, 0))
            entry.create_system = 3
            entry.external_attr = 0o100644 << 16
            book.writestr(entry, content)
        write("mimetype", b"application/epub+zip")
        write("META-INF/container.xml", CONTAINER.encode())
        for name, content in sorted(data.items()):
            write("EPUB/" + name, content)
    return buf.getvalue()


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: publication.py OUTPUT_DIRECTORY")
    path = Path(sys.argv[1]) / NAME
    path.parent.mkdir(parents=True, exist_ok=True)
    data = build()
    path.write_bytes(data)
    print(sha256(data).hexdigest(), path)
