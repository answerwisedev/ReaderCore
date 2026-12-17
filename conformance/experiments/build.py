"""Package the two original flow experiments using only Python's standard library."""

from dataclasses import dataclass
from hashlib import sha256
from io import BytesIO
from pathlib import Path
import sys
from uuid import NAMESPACE_URL, uuid5
from xml.etree import ElementTree as ET
from xml.sax.saxutils import escape
from zipfile import ZipFile, ZipInfo


ROOT = Path(__file__).resolve().parent
SERIF = ROOT.parent / "fonts" / "SourceSerif4-Regular.otf"
SERIF_NOTICE = SERIF.with_name("LICENSE-SourceSerif.md")
CJK_NOTICE = ROOT / "fonts/LICENSE-CJK.txt"
MEDIA = {".xhtml": "application/xhtml+xml", ".svg": "image/svg+xml", ".png": "image/png",
         ".otf": "font/otf", ".css": "text/css"}


@dataclass(frozen=True)
class Book:
    name: str
    title: str
    lang: str
    spine: tuple
    assets: tuple


COAST = Book("tide-notebook.epub", "潮线手记", "zh-Hans",
             ("coast/harbor.xhtml", "coast/vector.xhtml", "coast/bitmap.xhtml"),
             ("styles/coast.css", "fonts/FieldSC-Regular.otf", "images/beacon.svg", "images/beacon.png"))
STATION = Book("seaside-station.epub", "海辺の駅", "ja",
               ("japanese/vertical.xhtml", "japanese/horizontal.xhtml"),
               ("styles/fonts.css", "fonts/FieldJP-Regular.otf"))
BOOKS = (COAST, STATION)


def nav(book):
    entries = []
    for chapter in book.spine:
        title = ET.parse(ROOT / chapter).findtext("{*}head/{*}title")
        if book == STATION:
            title += "（縦書き）" if chapter.endswith("vertical.xhtml") else "（横書き）"
        entries.append(f'<li><a href="{chapter}">{escape(title)}</a></li>')
    tag = "JP" if book == STATION else "SC"
    notices = [(f"Field {tag}, a modified subset of Noto Sans {tag}. © 2014–2021 Adobe.", CJK_NOTICE)]
    if book == COAST:
        notices.append(("Source Serif 4 Regular", SERIF_NOTICE))
    sections = [f'<section><h3>{label}</h3><pre>{escape(path.read_text(encoding="utf-8"))}</pre></section>'
                for label, path in notices]
    return f"""<!DOCTYPE html>
<html xmlns="http://www.w3.org/1999/xhtml" xmlns:epub="http://www.idpf.org/2007/ops"
      lang="{book.lang}" xml:lang="{book.lang}">
<head><title>{book.title}</title><style>pre {{ white-space: pre-wrap; }}</style></head>
<body>
<nav epub:type="toc" id="toc">
<h1>{book.title}</h1>
<ol>
{chr(10).join(entries)}
</ol>
</nav>
<section lang="en" xml:lang="en"><h2>Typefaces</h2>
{chr(10).join(sections)}
</section></body></html>
"""


def opf(book, data):
    manifest = []
    digest = sha256()
    for path, value in sorted(data.items()):
        digest.update(path.encode() + b"\0" + sha256(value).digest())
        properties = {"nav.xhtml": ' properties="nav"', "images/beacon.png": ' properties="cover-image"'}
        media = MEDIA[Path(path).suffix]
        manifest.append(f'<item id="{resource_id(path)}" href="{path}" media-type="{media}"'
                        f'{properties.get(path, "")}/>')
    uid = uuid5(NAMESPACE_URL, "urn:sha256:" + digest.hexdigest())
    spine = [f'<itemref idref="{resource_id(chapter)}"/>' for chapter in book.spine]
    direction = "rtl" if book == STATION else "ltr"
    return f"""<?xml version="1.0" encoding="UTF-8"?>
<package xmlns="http://www.idpf.org/2007/opf" version="3.0" unique-identifier="uid">
<metadata xmlns:dc="http://purl.org/dc/elements/1.1/">
<dc:identifier id="uid">urn:uuid:{uid}</dc:identifier>
<dc:title>{book.title}</dc:title>
<dc:language>{book.lang}</dc:language>
<dc:creator>ReaderCore</dc:creator>
<meta property="dcterms:modified">2026-12-15T00:00:00Z</meta>
</metadata>
<manifest>
{chr(10).join(manifest)}
</manifest>
<spine page-progression-direction="{direction}">
{chr(10).join(spine)}
</spine>
</package>
"""


def resource_id(path):
    return path.replace("/", "-").replace(".", "-")


def build(book, *, chapters=None):
    """Package a fixture, including any chapter variants in its content-derived ID."""
    if chapters and set(chapters).difference(book.spine):
        raise ValueError("Unknown chapter override")
    data = {}
    for name in book.spine + book.assets:
        file = ROOT / name
        data[name] = (file.read_bytes() if file.suffix in (".otf", ".png")
                      else file.read_text(encoding="utf-8").encode())
    if chapters:
        data.update(chapters)
    if book == COAST:
        data["fonts/" + SERIF.name] = SERIF.read_bytes()
    data["nav.xhtml"] = nav(book).encode()
    data["package.opf"] = opf(book, data).encode()
    container = """<?xml version="1.0" encoding="UTF-8"?>
<container xmlns="urn:oasis:names:tc:opendocument:xmlns:container" version="1.0">
  <rootfiles>
    <rootfile full-path="EPUB/package.opf" media-type="application/oebps-package+xml"/>
  </rootfiles>
</container>
"""
    output = BytesIO()
    with ZipFile(output, "w") as z:
        def write(key, contents):
            info = ZipInfo(key, date_time=(2026, 12, 15, 0, 0, 0))
            info.create_system = 3
            info.external_attr = 0o100644 << 16
            z.writestr(info, contents)

        write("mimetype", b"application/epub+zip")
        write("META-INF/container.xml", container.encode())
        for name, contents in sorted(data.items()):
            write("EPUB/" + name, contents)
    return output.getvalue()


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: build.py OUTPUT_DIRECTORY")
    directory = Path(sys.argv[1])
    directory.mkdir(parents=True, exist_ok=True)
    for book in BOOKS:
        data = build(book)
        path = directory / book.name
        path.write_bytes(data)
        print(sha256(data).hexdigest(), path)
