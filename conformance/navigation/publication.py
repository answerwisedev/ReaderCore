"""Derive a mixed-layout EPUB with a print page marker in the afterword."""

from hashlib import sha256
from io import BytesIO
from pathlib import Path
import sys
from uuid import NAMESPACE_URL, uuid5
from zipfile import ZipFile, ZipInfo

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from fixed import publication as fixed

NAME = "the-long-way-home-notes.epub"

CHAPTER = f"""<!DOCTYPE html>
<html xmlns="http://www.w3.org/1999/xhtml" xmlns:epub="http://www.idpf.org/2007/ops" lang="en" xml:lang="en">
<head><title>Morning notes</title>
<style>
@font-face {{ font-family: Journal; src: url('fonts/{fixed.FONT.name}'); }}
body {{ font-family: Journal, serif; color: #103542; line-height: 1.5; }}
h1 {{ font-size: 1.6em; font-weight: normal; color: #a34527; }}
</style></head>
<body epub:type="afterword">
<h1 id="morning">Morning notes</h1>
<p>The next morning I went back to the bridge to look for the eighth bird.
Mist had settled in the creek. The first bus was already crossing the flats,
its windows bright with the light of a sun I could not yet see.</p>
<p>Below the last arch the track divides. One branch follows the towpath
out to the lock. The other cuts across the wet grass, past the willow with
the split trunk, and ends at the fence behind the old boat shed.</p>
<p>I had left my notebook open on the kitchen table. In my pocket I found
a pencil and the folded timetable for the ferry. On the back I drew the
willow, the bridge and the bend in the creek where the cranes had risen.</p>
<p id="détour">Beyond the fence a narrow path led down to the bank. A blue
feather lay in a groove in the mud. It belonged to a bird much smaller than
the one I had come to find.</p>
<p>Someone had tied a strip of cloth to the lowest branch. I sat beneath it
and waited for the mist to lift. A pair of blue sparks skimmed the surface
and vanished into a hole in the bank. <span epub:type="pagebreak" role="doc-pagebreak" id="folio-7" aria-label="7"></span>Kingfishers
had taken up residence in the soft earth under my feet.</p>
<p>At the top of the page I wrote the time of the first ferry. A drop of
water fell from the cloth and spread the pencil marks into a small grey
cloud. From the far side of the creek came a single low call.</p>
</body></html>
"""

CONTENTS = """<li><a href="notes.xhtml#morning">Morning notes</a>
<ol><li><a href="notes.xhtml#d%C3%A9tour">The detour</a></li></ol></li>
</ol></nav>
<nav epub:type="landmarks" hidden="hidden"><h2>Landmarks</h2><ol>
<li><a epub:type="cover" href="cover.xhtml#title">Cover</a></li>
<li><a epub:type="bodymatter" href="west.xhtml#west">First entry</a></li>
<li><a epub:type="afterword" href="notes.xhtml#morning">Afterword</a></li>
</ol></nav>
<nav epub:type="page-list" role="doc-pagelist" hidden="hidden"><h2>Print pages</h2><ol>
<li><a role="link" href="notes.xhtml#folio-7">7</a></li>
</ol></nav>"""


def build():
    base = fixed.build()
    with ZipFile(BytesIO(base)) as source:
        files = {name: source.read(name) for name in source.namelist()}
    nav = files["EPUB/nav.xhtml"].decode()
    for side in ("west", "east"):
        nav = nav.replace(f'href="{side}.xhtml"', f'href="{side}.xhtml#{side}"')
    files["EPUB/nav.xhtml"] = nav.replace("</ol></nav>", CONTENTS, 1).encode()
    files["EPUB/notes.xhtml"] = CHAPTER.encode()
    opf = files["EPUB/package.opf"].decode().replace(
        "</manifest>", '<item id="notes" href="notes.xhtml" media-type="application/xhtml+xml"/>\n</manifest>'
    ).replace("</spine>", '<itemref idref="notes" properties="rendition:layout-reflowable"/>\n</spine>')
    identifier = uuid5(NAMESPACE_URL, "urn:sha256:" + sha256(
        base + opf.encode() + files["EPUB/nav.xhtml"] + files["EPUB/notes.xhtml"]).hexdigest())
    old = opf.split('id="uid">', 1)[1].split("</dc:identifier>", 1)[0]
    files["EPUB/package.opf"] = opf.replace(old, f"urn:uuid:{identifier}").encode()
    output = BytesIO()
    with ZipFile(output, "w") as archive:
        for name, content in files.items():  # Preserve the uncompressed mimetype first.
            info = ZipInfo(name, date_time=(2026, 12, 15, 0, 0, 0))
            info.create_system = 3
            info.external_attr = 0o100644 << 16
            archive.writestr(info, content)
    return output.getvalue()


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: publication.py OUTPUT_DIRECTORY")
    path = Path(sys.argv[1]) / NAME
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(build())
    print(sha256(path.read_bytes()).hexdigest(), path)
