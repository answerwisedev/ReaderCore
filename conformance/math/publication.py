"""Build an original math notebook with two embedded fonts and their notices."""

from hashlib import sha256
from io import BytesIO
from pathlib import Path
import struct
import sys
from uuid import NAMESPACE_URL, uuid5
from xml.etree import ElementTree as ET
from xml.sax.saxutils import escape
from zipfile import ZipFile, ZipInfo

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parent
sys.path.insert(0, str(ROOT.parent / "typography"))
from build import CONTAINER, FONT, FONT_SHA

NAME = "two-lights.epub"
SOURCE = ROOT / "field.xhtml"
MATH = ROOT / "fonts" / "NotoSansMath-Regular.ttf"
MATH_SHA = "3f495fe933c06786e4d5f6d86b8ee70b6753a68ee3b9d87528726de0f6e2c47d"
MATHML = "{http://www.w3.org/1998/Math/MathML}"


def build():
    math, serif = MATH.read_bytes(), FONT.read_bytes()
    if sha256(math).hexdigest() != MATH_SHA or sha256(serif).hexdigest() != FONT_SHA:
        raise ValueError("Unexpected typeface")
    n, = struct.unpack_from(">H", math, 4)
    tables = {tag: math[offset:offset + size] for tag, _, offset, size
              in struct.iter_unpack(">4sIII", math[12:12 + n * 16])}
    version, constants, _, variants = struct.unpack_from(">IHHH", tables[b"MATH"])
    if version != 0x10000 or not constants or not variants:
        raise ValueError("Missing math constants or variants")

    document = SOURCE.read_text(encoding="utf-8")
    face = f'@font-face {{ font-family:"Source Serif 4"; src:url("fonts/{FONT.name}"); }}'
    document = document.replace("<style>", "<style>\n    " + face, 1)
    title = escape(ET.fromstring(document).findtext("{*}head/{*}title"))
    notices = [("Source Serif 4", FONT.with_name("LICENSE-SourceSerif.md")),
               ("Noto Sans Math", MATH.with_name("OFL.txt"))]
    licenses = [f'<section><h2>{name}</h2><pre>{escape(path.read_text(encoding="utf-8"))}</pre></section>'
                for name, path in notices]
    data = {"fonts/" + FONT.name: serif, "fonts/" + MATH.name: math, SOURCE.name: document.encode()}
    data["nav.xhtml"] = f"""<!DOCTYPE html>
<html xmlns="http://www.w3.org/1999/xhtml" xmlns:epub="http://www.idpf.org/2007/ops" lang="en" xml:lang="en">
<head><title>{title}</title><style>pre {{ white-space: pre-wrap; }}</style></head>
<body><nav epub:type="toc"><h1>{title}</h1>
<ol><li><a href="{SOURCE.name}">{title}</a></li></ol></nav>
{chr(10).join(licenses)}
</body></html>
""".encode()
    digest = sha256()
    for name, contents in sorted(data.items()):
        digest.update(name.encode() + b"\0" + sha256(contents).digest())
    uid = uuid5(NAMESPACE_URL, "urn:sha256:" + digest.hexdigest())
    data["package.opf"] = f"""<?xml version="1.0" encoding="UTF-8"?>
<package xmlns="http://www.idpf.org/2007/opf" version="3.0" unique-identifier="uid">
<metadata xmlns:dc="http://purl.org/dc/elements/1.1/">
<dc:identifier id="uid">urn:uuid:{uid}</dc:identifier>
<dc:title>{title}</dc:title><dc:creator>ReaderCore</dc:creator><dc:language>en</dc:language>
<meta property="dcterms:modified">2026-12-15T00:00:00Z</meta>
</metadata>
<manifest>
<item id="serif" href="fonts/{FONT.name}" media-type="font/otf"/>
<item id="math" href="fonts/{MATH.name}" media-type="font/ttf"/>
<item id="nav" href="nav.xhtml" media-type="application/xhtml+xml" properties="nav"/>
<item id="field" href="{SOURCE.name}" media-type="application/xhtml+xml" properties="mathml"/>
</manifest>
<spine><itemref idref="field"/></spine>
</package>
""".encode()
    output = BytesIO()
    with ZipFile(output, "w") as package:
        def write(name, contents):
            info = ZipInfo(name, date_time=(2026, 12, 15, 0, 0, 0))
            info.create_system = 3
            info.external_attr = 0o100644 << 16
            package.writestr(info, contents)

        write("mimetype", b"application/epub+zip")
        write("META-INF/container.xml", CONTAINER.encode())
        for key, contents in sorted(data.items()):
            write("EPUB/" + key, contents)
    return output.getvalue()


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: publication.py OUTPUT_DIRECTORY")
    path = Path(sys.argv[1]) / NAME
    path.parent.mkdir(parents=True, exist_ok=True)
    payload = build()
    path.write_bytes(payload)
    print(sha256(payload).hexdigest(), path)
