"""Build The Lantern Walk and seven existing illustrated fixtures as an offline EPUB 3."""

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


NAME = "lantern-walk.epub"
TITLE = "The Lantern Walk and Other Shore Notes"
CHAPTERS = ("logbook", "float-left", "float-right", "float-both",
            "float-clear", "caption", "inline", "tidepool")
MEDIA = {".otf": "font/otf", ".xhtml": "application/xhtml+xml", ".svg": "image/svg+xml"}


def source(key):
    base = ROOT if key == "logbook" else ROOT.parent / "layout"
    return base / (key + ".xhtml")


def build():
    font = FONT.read_bytes()
    if sha256(font).hexdigest() != FONT_SHA:
        raise ValueError("Unexpected Source Serif 4 font")
    assets = {"fonts/" + FONT.name: font}
    toc, spine = [], []
    for key in CHAPTERS:
        chapter = source(key)
        html = chapter.read_text(encoding="utf-8")
        doc = ET.fromstring(html)
        lang = doc.get("lang")
        if "{http://www.w3.org/XML/1998/namespace}lang" not in doc.attrib:
            html = html.replace("<html ", f'<html xml:lang="{lang}" ', 1)
        for image in doc.findall(".//{*}img"):
            path = image.attrib["src"]
            data = (chapter.parent / path).read_text(encoding="utf-8").encode()
            if assets.setdefault(path, data) != data:
                raise ValueError(f"Conflicting image {path}")
        face = f'@font-face {{ font-family:"Source Serif 4"; src:url("fonts/{FONT.name}"); }}'
        html = html.replace("Field,serif", '"Source Serif 4",serif')
        html = html.replace("<style>", f"<style>\n{face}", 1)
        assets[key + ".xhtml"] = html.encode()
        title = escape(doc.findtext("{*}head/{*}title"))
        toc.append(f'<li><a href="{key}.xhtml">{title}</a></li>')
        spine.append(f'<itemref idref="{key}"/>')
    notice = escape(FONT.with_name("LICENSE-SourceSerif.md").read_text(encoding="utf-8"))
    assets["nav.xhtml"] = f"""<!DOCTYPE html>
<html xmlns="http://www.w3.org/1999/xhtml" xmlns:epub="http://www.idpf.org/2007/ops"
 lang="en" xml:lang="en">
<head><title>{TITLE}</title><style>pre {{ white-space:pre-wrap; }}</style></head>
<body>
<nav epub:type="toc" id="toc"><h1>{TITLE}</h1>
<ol>{chr(10).join(toc)}</ol></nav>
<section><h2>Source Serif 4 Regular</h2><pre>{notice}</pre></section>
</body></html>
""".encode()
    digest = sha256()
    manifest = []
    for name, data in sorted(assets.items()):
        digest.update(name.encode() + b"\0" + sha256(data).digest())
        path = Path(name)
        props = ' properties="nav"' if name == "nav.xhtml" else ""
        manifest.append(f'<item id="{path.stem}" href="{name}" media-type="{MEDIA[path.suffix]}"{props}/>')
    uid = uuid5(NAMESPACE_URL, "urn:sha256:" + digest.hexdigest())
    assets["package.opf"] = f"""<?xml version="1.0" encoding="UTF-8"?>
<package xmlns="http://www.idpf.org/2007/opf" version="3.0" unique-identifier="uid">
<metadata xmlns:dc="http://purl.org/dc/elements/1.1/">
<dc:identifier id="uid">urn:uuid:{uid}</dc:identifier>
<dc:title>{TITLE}</dc:title><dc:creator>ReaderCore</dc:creator><dc:language>en</dc:language>
<meta property="dcterms:modified">2026-12-15T00:00:00Z</meta>
</metadata>
<manifest>{chr(10).join(manifest)}</manifest>
<spine>{chr(10).join(spine)}</spine>
</package>
""".encode()
    out = BytesIO()
    with ZipFile(out, "w") as book:
        def write(name, data):
            info = ZipInfo(name, date_time=(2026, 12, 15, 0, 0, 0))
            info.create_system = 3
            info.external_attr = 0o100644 << 16
            book.writestr(info, data)
        write("mimetype", b"application/epub+zip")
        write("META-INF/container.xml", CONTAINER.encode())
        for name, data in sorted(assets.items()):
            write("EPUB/" + name, data)
    return out.getvalue()


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: publication.py OUTPUT_DIRECTORY")
    target = Path(sys.argv[1]) / NAME
    target.parent.mkdir(parents=True, exist_ok=True)
    data = build()
    target.write_bytes(data)
    print(sha256(data).hexdigest(), target)
