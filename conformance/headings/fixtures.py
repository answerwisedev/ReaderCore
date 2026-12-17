"""Reuse the exact coastal float cases, and add English and Japanese section titles."""

from dataclasses import dataclass
from pathlib import Path
import sys
from xml.etree import ElementTree as ET


sys.dont_write_bytecode = True
SUITES = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(SUITES / "footnotes"))
import float_reflow as coast
from build import ROOT, SERIF, STATION, build


@dataclass
class Fixture:
    name: str
    path: Path
    source: bytes
    query: str
    position: str = ""
    side: str = ""

    def arguments(self, mode):
        options = ("--font", SERIF) if self.path.suffix == ".xhtml" else ()
        return ("--paragraph", mode, *options)

    def pairs(self):
        siblings = list(ET.fromstring(self.source).find("{*}body"))
        for i, block in enumerate(siblings):
            if not block.tag.endswith(("}h1", "}h2")):
                continue
            # A figure can precede the text, but neither an image nor a
            # figcaption counts as the first paragraph of a section.
            following = next(x for x in siblings[i + 1:] if not x.tag.endswith("}figure"))
            coast.require(following.tag.endswith("}p"), "Expected an opening paragraph")
            yield block.get("id"), following.get("id"), block.text


def headings(source, css, labels):
    html = source.decode().replace("</style>", "    h2 { " + css + " }\n  </style>", 1)
    for key, title in labels:
        marker = f'<p id="{key}">'
        coast.require(html.count(marker) == 1, f"Missing paragraph #{key}")
        html = html.replace(marker, f'<h2 id="part-{key}">{title}</h2>\n' + marker)
    return html.encode()


def fixtures(work):
    for position in ("south", "north", "ledger"):
        for side in ("left", "right"):
            name = f"{position}-{side}"
            path = work / (name + ".epub")
            chapter = coast.variant(path, position, side)
            yield Fixture(name, path, chapter, coast.QUERY, position, side)

    # Work on copies and leave the two published fixture suites intact.
    english = headings((SUITES / "footnotes/index-cards.xhtml").read_bytes(),
                       "font:400 22px/29px serif; color:#175749; margin:16px 0 6px;",
                       (("second", "A Star in the Corner"), ("return", "The Station Gates")))
    path = work / "field-cards.xhtml"
    path.write_bytes(english)
    yield Fixture("english", path, english, "The square bears a tiny star")

    samples = {item: headings((ROOT / item).read_bytes(),
                               "font-size:1.16em; font-weight:400; color:#13594f; margin:0 .6em 0 .3em;",
                               (("selection", "小さな島"), ("tide", "赤い地図"), ("letter", "絵葉書")))
               for item in STATION.spine}
    path = work / STATION.name
    path.write_bytes(build(STATION, chapters=samples))
    yield Fixture("vertical", path, samples[STATION.spine[0]], "窓を開けると")
