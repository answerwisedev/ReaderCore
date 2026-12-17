"""Build The Night Post with one continuous narration and explicit SMIL clip boundaries."""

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

TITLE = "The Night Post"
NAME = "the-night-post.epub"
AUDIO = ROOT / "assets/post.mp3"
AUDIO_SHA = "29669e083bab4c095ce7c6afd964b7827b89fdfe08edd01af5cf6456d3c8ce46"
LINES = (
    TITLE,
    "At dusk my father handed me the last letter in his bag.",
    "The envelope had no address.",
    "In place of a stamp, someone had drawn a moon.",
    '"Who is it for?" I asked.',
    '"Look for a light," he said.',
    "It was already raining.",
    "I walked past the bakery, where the windows were still warm from the ovens, "
    "past the empty school and the row of little houses on the hill, and down the long "
    "stone steps to the harbor, keeping the letter dry beneath my coat.",
    "Every window in the village was dark.",
    "Then a light flashed twice across the water.",
    "The lighthouse!",
    "At the end of the pier a boat was waiting.",
    "My father was in it, holding out the oars.",
)
IDS = ("title", *(f"p{i:02d}" for i in range(1, len(LINES))))
# Cumulative sample counts divided by 16 at 16 kHz, including the pauses.
END_MS = (1910, 5920, 8185, 11965, 14180, 16405, 18610, 33065, 35810, 39105, 40840, 43530, 47500)


def clock(ms):
    seconds, fraction = divmod(ms, 1000)
    minutes, seconds = divmod(seconds, 60)
    hours, minutes = divmod(minutes, 60)
    return f"{hours:02d}:{minutes:02d}:{seconds:02d}.{fraction:03d}"


def overlay():
    if len(IDS) != len(END_MS):
        raise ValueError("Each utterance needs one clip")
    parts, start = [], 0
    for target, end in zip(IDS, END_MS):
        if end <= start:
            raise ValueError(f"Invalid clip duration for {target}")
        ref = f"post.xhtml#{target}"
        part = (f'<par id="clip-{target}"><text src="{ref}"/>'
                f'<audio src="audio/post.mp3" clipBegin="{clock(start)}" clipEnd="{clock(end)}"/></par>')
        if target == "p07":
            part = f'<seq id="walk" epub:textref="{ref}">{part}</seq>'
        parts.append(part)
        start = end
    return f"""<?xml version="1.0" encoding="UTF-8"?>
<smil xmlns="http://www.w3.org/ns/SMIL" xmlns:epub="http://www.idpf.org/2007/ops" version="3.0">
<body epub:textref="post.xhtml">
<seq id="story" epub:type="chapter" epub:textref="post.xhtml#chapter">
{chr(10).join(parts)}
</seq>
</body></smil>
""".encode()


def chapter():
    paragraphs = [f'<p id="{target}">{escape(text)}</p>' for target, text in zip(IDS[1:], LINES[1:])]
    return f"""<!DOCTYPE html>
<html xmlns="http://www.w3.org/1999/xhtml" xmlns:epub="http://www.idpf.org/2007/ops"
      lang="en-US" xml:lang="en-US">
<head><title>{TITLE}</title>
<style>
{FACES}
body, h1, p {{ padding:0; margin:0; }}
body {{ padding:20px; font:18px/27px "Source Serif 4", serif; color:#192e48; }}
img {{ display:block; width:100%; height:auto; }}
h1 {{ font-weight:400; margin:9px 0 12px; font-size:1.55em; line-height:1.25; color:#923f2b; }}
p {{ margin-bottom:10px; }}
.speaking {{ background-color:#ffe7ac; }}
</style></head>
<body id="chapter" epub:type="chapter">
<img src="harbor.svg" alt=""/>
<h1 id="title">{TITLE}</h1>
{chr(10).join(paragraphs)}
</body></html>
""".encode()


def build():
    font, audio = FONT.read_bytes(), AUDIO.read_bytes()
    if sha256(font).hexdigest() != FONT_SHA or sha256(audio).hexdigest() != AUDIO_SHA:
        raise ValueError("Unexpected font or narration")
    resources = {FONT.name: font, "audio/post.mp3": audio, "harbor.svg": (ROOT / "assets/harbor.svg").read_bytes(),
                 "post.xhtml": chapter(), "post.smil": overlay()}
    license_text = escape(FONT.with_name("LICENSE-SourceSerif.md").read_text(encoding="utf-8"))
    resources["nav.xhtml"] = f"""<!DOCTYPE html>
<html xmlns="http://www.w3.org/1999/xhtml" xmlns:epub="http://www.idpf.org/2007/ops"
      lang="en-US" xml:lang="en-US">
<head><title>Contents</title><style>pre {{ white-space:pre-wrap; }}</style></head>
<body>
<nav epub:type="toc"><h1>Contents</h1><ol><li><a href="post.xhtml#title">{TITLE}</a></li></ol></nav>
<section><h2>Credits</h2><p>Story and illustration by ReaderCore.
Synthetic narration generated offline with Carnegie Mellon Flite 2.2 and its CMU US SLT voice.</p>
<h2>Source Serif 4 Regular</h2><pre>{license_text}</pre></section>
</body></html>
""".encode()
    digest = sha256()
    for name, data in sorted(resources.items()):
        digest.update(name.encode() + b"\0" + sha256(data).digest())
    uid = uuid5(NAMESPACE_URL, "urn:sha256:" + digest.hexdigest())
    duration = clock(END_MS[-1])
    resources["package.opf"] = f"""<?xml version="1.0" encoding="UTF-8"?>
<package xmlns="http://www.idpf.org/2007/opf" version="3.0" unique-identifier="uid">
<metadata xmlns:dc="http://purl.org/dc/elements/1.1/">
<dc:identifier id="uid">urn:uuid:{uid}</dc:identifier>
<dc:title>{TITLE}</dc:title><dc:creator>ReaderCore</dc:creator><dc:language>en-US</dc:language>
<meta property="dcterms:modified">2026-12-15T00:00:00Z</meta>
<meta property="media:narrator">Flite CMU US SLT (synthetic)</meta>
<meta property="media:active-class">speaking</meta>
<meta property="media:duration">{duration}</meta>
<meta property="media:duration" refines="#overlay">{duration}</meta>
</metadata>
<manifest>
<item id="font" href="{FONT.name}" media-type="font/otf"/>
<item id="art" href="harbor.svg" media-type="image/svg+xml"/>
<item id="nav" href="nav.xhtml" media-type="application/xhtml+xml" properties="nav"/>
<item id="audio" href="audio/post.mp3" media-type="audio/mpeg"/>
<item id="overlay" href="post.smil" media-type="application/smil+xml"/>
<item id="post" href="post.xhtml" media-type="application/xhtml+xml" media-overlay="overlay"/>
</manifest>
<spine><itemref idref="post"/></spine>
</package>
""".encode()
    output = BytesIO()
    with ZipFile(output, "w") as book:
        def write(name, data):
            info = ZipInfo(name, date_time=(2026, 12, 15, 0, 0, 0))
            info.create_system = 3
            info.external_attr = 0o100644 << 16
            book.writestr(info, data)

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
    data = build()
    path.write_bytes(data)
    print(sha256(data).hexdigest(), path)
