"""Package the source fixtures into one deterministic, offline EPUB 3 test publication."""

from hashlib import sha256
from io import BytesIO
from pathlib import Path
import sys
import uuid
import xml.etree.ElementTree as ET
from xml.sax.saxutils import escape
from zipfile import ZipFile, ZipInfo


ROOT = Path(__file__).resolve().parents[1]
NAME = "reader-core-field-notes.epub"
TITLE = "ReaderCore Field Notes"
CHAPTERS = (
    "layout/tidepool",
    "publication/paragraph", "publication/table", "publication/notes",
    "publication/plate", "publication/fraction", "publication/repeated",
    "multilingual/zh-punctuation", "multilingual/ar-numbers",
    "multilingual/ja-vertical-ruby", "multilingual/de-language",
)
FONTS = {
    "Source Serif 4": "fonts/SourceSerif4-Regular.otf",
    "Reader Test SC": "multilingual/fonts/ReaderTestSC-Regular.otf",
    "Reader Test Arabic": "multilingual/fonts/ReaderTestArabic-Regular.ttf",
    "Reader Test JP": "multilingual/fonts/ReaderTestJP-Regular.otf",
}
MEDIA = {".xhtml": "application/xhtml+xml", ".css": "text/css", ".svg": "image/svg+xml",
         ".ttf": "font/ttf", ".otf": "font/otf"}
PROPERTIES = {"nav.xhtml": "nav", "images/shore.svg": "cover-image",
              "text/plate.xhtml": "svg", "text/fraction.xhtml": "mathml"}
CONTAINER = """<?xml version="1.0" encoding="UTF-8"?>
<container xmlns="urn:oasis:names:tc:opendocument:xmlns:container" version="1.0">
  <rootfiles>
    <rootfile full-path="EPUB/package.opf" media-type="application/oebps-package+xml"/>
  </rootfiles>
</container>
"""


def chapter(source):
    """Keep original XML namespaces, CSS and element IDs while rebasing local assets."""
    doc = (ROOT / (source + ".xhtml")).read_text(encoding="utf-8")
    root = ET.fromstring(doc)
    language = root.attrib["lang"]
    title = root.findtext("{*}head/{*}title")
    if "{http://www.w3.org/XML/1998/namespace}lang" not in root.attrib:
        doc = doc.replace("<html ", f'<html xml:lang="{language}" ', 1)
    doc = doc.replace('src="assets/', 'src="../images/')
    before, style = doc.split("<style>", 1)
    css, after = style.split("</style>", 1)
    # EPUB uses the XHTML dir attribute for direction, including Arabic.
    if language == "ar":
        css = css.replace("direction: rtl; ", "")
        doc_body = '<body dir="rtl">'
        after = after.replace("<body>", doc_body, 1)
    # Spell out the Latin fallback in shorthand declarations. A generic
    # serif or the original Field alias varies between reading systems.
    css = css.replace("Field,serif", "serif").replace('"Source Serif 4", serif', 'serif')
    css = css.replace("serif;", '"Source Serif 4", serif;')
    link = '<link rel="stylesheet" type="text/css" href="../styles/fonts.css"/>'
    return title, language, f"{before}{link}\n<style>{css}</style>{after}"


def navigation(entries):
    # Keep complete notices in an accessible XHTML document outside the
    # reading order, without adding test pages made of legal text.
    notices = []
    for label, path in (
        ("Source Serif 4 Regular", "fonts/LICENSE-SourceSerif.md"),
        ("Reader Test SC and JP, modified Noto Sans subsets. © 2014–2021 Adobe.",
         "multilingual/fonts/LICENSE-CJK.txt"),
        ("Reader Test Arabic, modified Noto Sans Arabic subset. Copyright 2015–2021 Google LLC.",
         "multilingual/fonts/LICENSE-Arabic.txt"),
    ):
        license_text = (ROOT / path).read_text(encoding="utf-8")
        notices.append(f"<section><h3>{escape(label)}</h3><pre>{escape(license_text)}</pre></section>")
    return f"""<!DOCTYPE html>
<html xmlns="http://www.w3.org/1999/xhtml" xmlns:epub="http://www.idpf.org/2007/ops"
      lang="en" xml:lang="en">
<head><title>{TITLE}</title><link rel="stylesheet" href="styles/fonts.css" type="text/css"/>
<style>body {{ font-family: "Source Serif 4", serif; }} pre {{ white-space: pre-wrap; }}</style></head>
<body>
<h1>{TITLE}</h1>
<nav epub:type="toc" id="toc"><h2>Contents</h2><ol>
{chr(10).join(entries)}
</ol></nav>
<section><h2>Embedded typefaces</h2>
{chr(10).join(notices)}
</section>
</body></html>
"""


def package(resources, spine):
    manifest = []
    digest = sha256()
    for name in sorted(resources):
        # A new edition gets a distinct ID so reading-system caches can
        # distinguish changes to typography, pictures or chapter contents.
        digest.update(name.encode() + b"\0" + sha256(resources[name]).digest())
        path = Path(name)
        props = f' properties="{PROPERTIES[name]}"' if name in PROPERTIES else ""
        manifest.append(f'<item id="{path.stem}" href="{name}" media-type="{MEDIA[path.suffix]}"{props}/>')
    identifier = uuid.uuid5(uuid.NAMESPACE_URL, "urn:sha256:" + digest.hexdigest())
    return f"""<?xml version="1.0" encoding="UTF-8"?>
<package xmlns="http://www.idpf.org/2007/opf" version="3.0" unique-identifier="uid">
<metadata xmlns:dc="http://purl.org/dc/elements/1.1/">
<dc:identifier id="uid">urn:uuid:{identifier}</dc:identifier>
<dc:title>{TITLE}</dc:title>
<dc:creator>ReaderCore</dc:creator>
<dc:language>en</dc:language>
<dc:language>zh-Hans</dc:language><dc:language>ar</dc:language>
<dc:language>ja</dc:language><dc:language>de-DE</dc:language>
<meta property="dcterms:modified">2026-12-15T00:00:00Z</meta>
</metadata>
<manifest>
{chr(10).join(manifest)}
</manifest>
<spine>
{chr(10).join(spine)}
</spine>
</package>
"""


def build():
    resources = {}
    entries, spine, css = [], [], []
    for family, filename in FONTS.items():
        path = ROOT / filename
        resources["fonts/" + path.name] = path.read_bytes()
        css.append(f'@font-face {{ font-family: "{family}"; src: url("../fonts/{path.name}"); '
                   'font-weight: 400; font-style: normal; }')
    resources["styles/fonts.css"] = ("\n".join(css) + "\n").encode()
    for asset in ("shore.svg", "hermit.svg", "swell.svg"):
        resources["images/" + asset] = (ROOT / "layout/assets" / asset).read_text(encoding="utf-8").encode()
    for source in CHAPTERS:
        title, lang, text = chapter(source)
        key = Path(source).name
        name = "text/" + key + ".xhtml"
        resources[name] = text.encode()
        entries.append(f'<li><a href="{name}" lang="{lang}" xml:lang="{lang}" dir="auto">'
                       f'{escape(title)}</a></li>')
        spine.append(f'<itemref idref="{key}"/>')
    resources["nav.xhtml"] = navigation(entries).encode()
    resources["package.opf"] = package(resources, spine).encode()

    output = BytesIO()
    with ZipFile(output, "w") as book:
        def write(name, data):
            # Stored entries remove dependence on a specific zlib version.
            info = ZipInfo(name, date_time=(2026, 12, 15, 0, 0, 0))
            info.create_system = 3
            info.external_attr = 0o100644 << 16
            book.writestr(info, data)

        write("mimetype", b"application/epub+zip")
        write("META-INF/container.xml", CONTAINER.encode())
        for name in sorted(resources):
            write("EPUB/" + name, resources[name])
    return output.getvalue()


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: build.py OUTPUT_DIRECTORY")
    output = Path(sys.argv[1]) / NAME
    output.parent.mkdir(parents=True, exist_ok=True)
    data = build()
    output.write_bytes(data)
    print(sha256(data).hexdigest(), output)
