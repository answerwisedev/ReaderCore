"""Produce a deterministic EPUB 3 with separate root-language controls."""

from hashlib import sha256
from io import BytesIO
from pathlib import Path
import sys
from uuid import NAMESPACE_URL, uuid5
from xml.etree import ElementTree as ET
from xml.sax.saxutils import escape
from zipfile import ZipFile, ZipInfo


ROOT = Path(__file__).resolve().parent
FONT = ROOT.parent / "fonts" / "SourceSerif4-Regular.otf"
FONT_SHA = "edf160d0d584deee8a3bb2c3371b2a7624ca63580fbe02c57c1f4c91e84d8787"
NAME = "composed-letters.epub"
TITLE = "Composed Letters"
CHAPTERS = ("press", "languages", "hyphens")
TAGS = {"english": "en-US", "german": "de-DE", "french": "fr-FR", "spanish": "es-ES",
        "italian": "it-IT", "portugal": "pt-PT", "brazil": "pt-BR"}
FACES = f'@font-face {{ font-family: "Source Serif 4"; src: url("{FONT.name}"); }}'
CONTAINER = """<?xml version="1.0" encoding="UTF-8"?>
<container xmlns="urn:oasis:names:tc:opendocument:xmlns:container" version="1.0">
<rootfiles><rootfile full-path="EPUB/package.opf" media-type="application/oebps-package+xml"/></rootfiles>
</container>
"""


def source(name):
    return (ROOT / f"{name}.xhtml").read_text(encoding="utf-8")


def control(key):
    """Move one paragraph's language to the root without altering its source text."""
    root = ET.fromstring(source("languages"))
    lang = TAGS[key]
    item = root.find(f".//{{*}}p[@id='{key}']")
    if len(item) or item.get("lang", root.get("lang")) != lang:
        raise ValueError(f"Unexpected language sample {key}")
    css = root.findtext("{*}head/{*}style")
    return f"""<!DOCTYPE html>
<html xmlns="http://www.w3.org/1999/xhtml" lang="{lang}" xml:lang="{lang}">
<head><title>{lang}</title><style>{css}</style></head>
<body><p id="{key}">{escape(item.text)}</p></body>
</html>
"""


def chapters():
    for key in CHAPTERS:
        yield key, source(key)
    for key in TAGS:
        yield key, control(key)


def build():
    font = FONT.read_bytes()
    if sha256(font).hexdigest() != FONT_SHA:
        raise ValueError("Unexpected Source Serif 4 font")
    resources = {FONT.name: font}
    manifest = [f'<item id="font" href="{FONT.name}" media-type="font/otf"/>',
                '<item id="nav" href="nav.xhtml" media-type="application/xhtml+xml" properties="nav"/>']
    toc, spine = [], []
    for key, html in chapters():
        name = key + ".xhtml"
        text = ET.fromstring(html).findtext("{*}head/{*}title")
        if key in TAGS:
            text = "Root language " + text
        toc.append(f'<li><a href="{name}">{escape(text)}</a></li>')
        resources[name] = html.replace("<style>", f"<style>\n    {FACES}", 1).encode()
        manifest.append(f'<item id="{key}" href="{name}" media-type="application/xhtml+xml"/>')
        spine.append(f'<itemref idref="{key}"/>')

    license_text = FONT.with_name("LICENSE-SourceSerif.md").read_text(encoding="utf-8")
    resources["nav.xhtml"] = f"""<!DOCTYPE html>
<html xmlns="http://www.w3.org/1999/xhtml" xmlns:epub="http://www.idpf.org/2007/ops"
      lang="en-US" xml:lang="en-US">
<head><title>{TITLE}</title><style>pre {{ white-space: pre-wrap; }}</style></head>
<body>
<nav epub:type="toc" id="toc"><h1>{TITLE}</h1><ol>
{chr(10).join(toc)}
</ol></nav>
<section><h2>Source Serif 4 Regular</h2><pre>{escape(license_text)}</pre></section>
</body></html>
""".encode()

    digest = sha256()
    for key, data in sorted(resources.items()):
        digest.update(key.encode() + b"\0" + sha256(data).digest())
    uid = uuid5(NAMESPACE_URL, "urn:sha256:" + digest.hexdigest())
    languages = [f"<dc:language>{lang}</dc:language>" for lang in TAGS.values()]
    resources["package.opf"] = f"""<?xml version="1.0" encoding="UTF-8"?>
<package xmlns="http://www.idpf.org/2007/opf" version="3.0" unique-identifier="uid">
<metadata xmlns:dc="http://purl.org/dc/elements/1.1/">
<dc:identifier id="uid">urn:uuid:{uid}</dc:identifier>
<dc:title>{TITLE}</dc:title>
<dc:creator>ReaderCore</dc:creator>
{chr(10).join(languages)}
<meta property="dcterms:modified">2026-12-15T00:00:00Z</meta>
</metadata>
<manifest>
{chr(10).join(manifest)}
</manifest>
<spine>
{chr(10).join(spine)}
</spine>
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
        for name, contents in sorted(resources.items()):
            write("EPUB/" + name, contents)
    return out.getvalue()


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: build.py OUTPUT_DIRECTORY")
    path = Path(sys.argv[1]) / NAME
    path.parent.mkdir(parents=True, exist_ok=True)
    data = build()
    path.write_bytes(data)
    print(sha256(data).hexdigest(), path)
