"""Build The Bell at Low Tide, a small offline EPUB with mixed-language narration."""

from hashlib import sha256
from io import BytesIO
from pathlib import Path
import sys
from uuid import NAMESPACE_URL, uuid5
from xml.sax.saxutils import escape
from zipfile import ZipFile, ZipInfo

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parent
sys.path.insert(0, str(ROOT.parent / "typography"))
from build import CONTAINER, FACES, FONT, FONT_SHA

TITLE = "The Bell at Low Tide"
NAME = "the-bell-at-low-tide.epub"
CHAPTER = f"""<!DOCTYPE html>
<html xmlns="http://www.w3.org/1999/xhtml" xmlns:epub="http://www.idpf.org/2007/ops"
      lang="en-US" xml:lang="en-US">
<head><title>{TITLE}</title>
<style>
{FACES}
body, h1, h2, p, aside, figure, figcaption {{ margin:0; padding:0; }}
body {{ padding:20px; font:18px/27px "Source Serif 4", serif; color:#183639; }}
h1, h2 {{ font-weight:400; color:#175960; margin:5px 0 10px; }}
h1 {{ font-size:1.6em; line-height:1.25; }}
h2 {{ font-size:1.25em; line-height:1.3; clear:both; }}
p {{ margin-bottom:12px; }}
#masthead {{ font-size:14px; line-height:24px; color:#904025; }}
#wind {{ width:30px; height:20px; vertical-align:middle; }}
a {{ color:#ac3a1b; }}
figure {{ display:block; float:left; width:132px; margin:0 16px 10px 0; }}
figure img {{ display:block; width:132px; height:132px; }}
figcaption {{ display:block; font-size:15px; line-height:20px; color:#904025; margin-top:5px; }}
aside {{ display:block; color:#644334; font-size:15px; line-height:21px; }}
#proof {{ display:none; }}
</style></head>
<body>
<div id="masthead"><img id="wind" src="wind.svg" alt=""/> <span aria-hidden="true">COAST RECORDS · XVII</span></div>
<h1 id="title">{TITLE}</h1>
<p id="proof">Printer proof</p>
<p id="rope">A rope hung from the door of the ferry shed. I pulled it once <a id="call" href="#note" epub:type="noteref" role="doc-noteref">[1]</a> and heard a bell on the other shore.</p>
<figure id="view"><img id="tower" src="headland.svg" alt="A red and white lighthouse above a reef."/>
<figcaption id="caption">The eastern point at dusk.</figcaption></figure>
<p id="sign">Someone had painted <span lang="fr-FR" xml:lang="fr-FR">Vers le <ruby>phare<rt>far</rt></ruby></span> on a plank beside the gate. Under the arrow a child had drawn a boat with a long blue wake.</p>
<p id="wait">I turned the ticket over to check the time of <a href="#return">the last crossing</a>. Salt had eaten through the paper where the hour should have been.</p>
<h2 id="return">The last crossing</h2>
<p id="answer" lang="es-ES" xml:lang="es-ES">¿Quién toca la campana?</p>
<p id="boat">The question came from just below my feet. <span id="page" epub:type="pagebreak" role="doc-pagebreak" aria-label="12"></span>A woman in a yellow coat looked up from a rowboat, one hand still on the oar. I held out the ticket.</p>
<p id="home">She smiled and put it in her pocket. By the time we reached the eastern point the lamp was turning, and each turn lit the wet rope in my hands.</p>
<aside id="note" epub:type="footnote" role="doc-footnote">
<p id="signal">One pull called the ferry. Two meant a cart was waiting. <a href="#call" role="doc-backlink">Back to the rope</a></p>
</aside>
</body></html>
"""


def build():
    font = FONT.read_bytes()
    if sha256(font).hexdigest() != FONT_SHA:
        raise ValueError("Unexpected Source Serif 4 font")
    resources = {FONT.name: font, "bell.xhtml": CHAPTER.encode()}
    for name in ("wind.svg", "headland.svg"):
        resources[name] = (ROOT.parent / "illustrated/assets" / name).read_bytes()
    notice = escape(FONT.with_name("LICENSE-SourceSerif.md").read_text(encoding="utf-8"))
    resources["nav.xhtml"] = f"""<!DOCTYPE html>
<html xmlns="http://www.w3.org/1999/xhtml" xmlns:epub="http://www.idpf.org/2007/ops"
      lang="en-US" xml:lang="en-US">
<head><title>{TITLE}</title><style>pre {{ white-space:pre-wrap; }}</style></head>
<body>
<nav epub:type="toc"><h1>Contents</h1><ol>
<li><a href="bell.xhtml#title">{TITLE}</a>
<ol><li><a href="bell.xhtml#return">The last crossing</a></li></ol></li>
</ol></nav>
<nav epub:type="page-list" hidden="hidden"><h2>Print pages</h2>
<ol><li><a href="bell.xhtml#page">12</a></li></ol></nav>
<section><h2>Source Serif 4 Regular</h2><pre>{notice}</pre></section>
</body></html>""".encode()
    digest = sha256()
    for name, data in sorted(resources.items()):
        digest.update(name.encode() + b"\0" + sha256(data).digest())
    uid = uuid5(NAMESPACE_URL, "urn:sha256:" + digest.hexdigest())
    resources["package.opf"] = f"""<?xml version="1.0" encoding="UTF-8"?>
<package xmlns="http://www.idpf.org/2007/opf" version="3.0" unique-identifier="uid">
<metadata xmlns:dc="http://purl.org/dc/elements/1.1/">
<dc:identifier id="uid">urn:uuid:{uid}</dc:identifier>
<dc:title>{TITLE}</dc:title><dc:creator>ReaderCore</dc:creator><dc:language>en-US</dc:language>
<meta property="dcterms:modified">2026-12-15T00:00:00Z</meta>
</metadata>
<manifest>
<item id="font" href="{FONT.name}" media-type="font/otf"/>
<item id="wind" href="wind.svg" media-type="image/svg+xml"/>
<item id="headland" href="headland.svg" media-type="image/svg+xml"/>
<item id="nav" href="nav.xhtml" media-type="application/xhtml+xml" properties="nav"/>
<item id="bell" href="bell.xhtml" media-type="application/xhtml+xml"/>
</manifest>
<spine><itemref idref="bell"/></spine>
</package>""".encode()
    output = BytesIO()
    with ZipFile(output, "w") as archive:
        def write(name, data):
            info = ZipInfo(name, date_time=(2026, 12, 15, 0, 0, 0))
            info.create_system = 3
            info.external_attr = 0o100644 << 16
            archive.writestr(info, data)

        write("mimetype", b"application/epub+zip")
        write("META-INF/container.xml", CONTAINER.encode())
        for name, data in sorted(resources.items()):
            write("EPUB/" + name, data)
    return output.getvalue()


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: publication.py OUTPUT_DIRECTORY")
    path = Path(sys.argv[1]) / NAME
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(build())
    print(sha256(path.read_bytes()).hexdigest(), path)
