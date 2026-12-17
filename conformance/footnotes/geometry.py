"""Compare the two Field Cards scenes against their XHTML and clickable source regions."""

from bisect import bisect_right
from collections import defaultdict
import sys
from xml.etree import ElementTree as ET

sys.dont_write_bytecode = True
from publication import CHAPTERS
from source_map import mapped, require


EPS = .02
PADDING = 20  # publisher CSS


def right(item):
    return item["x"] + item["width"]


def bottom(item):
    return item["y"] + item["height"]


def overlap(a, b):
    return (min(right(a), right(b)) > max(a["x"], b["x"]) + EPS and
            min(bottom(a), bottom(b)) > max(a["y"], b["y"]) + EPS)


def original(element):
    return "".join(element.itertext()).strip()


def compact(text):
    return " ".join(text.split())


class Layout:
    def __init__(self, key, scene, continuous=False):
        self.key = key
        self.scene = scene
        self.continuous = continuous
        self.pages = [{"top": 0, "bottom": scene["sceneHeight"]}] if continuous else scene["pages"]
        self.starts = [p["top"] for p in self.pages]
        self.anchors = {a["id"]: a for a in scene["anchors"]}
        html = CHAPTERS[key].read_bytes()
        self.body = ET.fromstring(html).find("{*}body")
        self.elements = {el.get("id"): el for el in self.body.iter() if el.get("id")}
        self.notes = {el.get("id"): el for el in self.body.findall("{*}aside")}
        self.quote = original(next(iter(self.notes.values())))

        # Follow XML text and tail nodes in DOM order. The renderer may put
        # note words on a physical page far away from their source order.
        self.visible = [c for c in scene["text"] if c["text"].strip()]
        words = defaultdict(list)
        for command in self.visible:
            if command["node"]:
                words[command["node"]].append(command)
        numbers = iter(sorted(mapped(scene, html)))
        self.text = {}

        def collect(el):
            items = []
            if el.text and el.text.strip():
                items.extend(words[next(numbers)])
            for child in el:
                items.extend(collect(child))
                if child.tail and child.tail.strip():
                    items.extend(words[next(numbers)])
            self.text[el] = items
            return items

        collect(self.body)
        require(next(numbers, None) is None, "Unaccounted DOM text")
        self.prose = [t for block in self.body if block not in self.notes.values() for t in self.text[block]]
        self.by_note = {key: self.text[element] for key, element in self.notes.items()}

    def page(self, item):
        index = bisect_right(self.starts, item["y"] + EPS)
        require(1 <= index <= len(self.pages), "Box outside the published chapter")
        return index

    def pages_of(self, items):
        return sorted({self.page(item) for item in items})

    def relative_box(self, item):
        number = self.page(item)
        return {"page": number, "x": item["x"], "y": item["y"] - self.starts[number - 1],
                "width": item["width"], "height": item["height"]}

    def check_bounds(self):
        scene = self.scene
        require(scene["glyphs"] and not scene["warnings"] and not scene["missingGlyphs"],
                f"Missing glyphs or warnings {scene['warnings']}")
        require(scene["footnotesInFlow"] == (not self.continuous),
                "Expected promoted footnotes only in paginated Flow")
        if not self.continuous:
            top = 0
            for page in self.pages:
                require(abs(page["top"] - top) < EPS and 0 < page["bottom"] - top <= scene["height"] + EPS,
                        "Invalid page source range")
                require(not page["blank"] and not page["forced"], "Blank page or geometric cut")
                # Flow already positions the note. A second layer of slicing
                # must not push any part of it to the bottom again.
                require(page["footnotes"] == 0, "Flow note was paginated twice")
                top = page["bottom"]
            require(abs(scene["sceneHeight"] - top) < EPS, "Truncated chapter")
            require(self.pages_of(self.visible) == list(range(1, len(self.pages) + 1)), "Empty page")

        active = []
        for item in sorted(self.visible, key=lambda t: t["y"]):
            page = self.pages[self.page(item) - 1]
            require(item["width"] > 0 and item["height"] > 0 and
                    item["x"] >= PADDING - EPS and right(item) <= scene["width"] - PADDING + EPS and
                    item["y"] >= page["top"] + PADDING - EPS and bottom(item) <= page["bottom"] - PADDING + EPS,
                    f"Beyond page padding on page {self.page(item)} {item['text']!r}")
            active = [prev for prev in active if bottom(prev) > item["y"] + EPS]
            for prev in active:
                require(not overlap(prev, item), f"Overlapping {prev['text']!r} and {item['text']!r}")
            active.append(item)

    def check_targets(self):
        require(set(self.anchors) == set(self.elements) and len(self.anchors) == len(self.scene["anchors"]),
                f"Missing, extra or duplicate anchors {set(self.anchors) ^ set(self.elements)}")
        targets = {}
        for name, anchor in self.anchors.items():
            el = self.elements[name]
            note = name in self.notes
            require(anchor["footnote"] == note, f"Wrong anchor role for #{name}")
            require(compact(anchor.get("footnoteText", "")) == (compact(original(el)) if note else ""),
                    f"Incorrect note preview for #{name}")
            if note and el.findall("{*}p"):
                require(anchor["footnoteText"].splitlines() == [original(p) for p in el],
                        f"Note preview lost paragraph boundaries on #{name}")
            first = self.text[el][0]
            require(self.page(anchor) == self.page(first) and anchor["y"] <= first["y"] + EPS and
                    overlap(anchor, first),
                    f"#{name} is not on the first line of its content")
            if note or el.tag.endswith("}a"):
                targets[name] = dict(self.relative_box(anchor), footnote=note)
        return targets

    def check_links(self):
        # A link may consist of several shaped runs. Require every reported
        # hit box to cover its own label, and every label to be clickable.
        hits = self.scene["links"]
        require(len({(h["x"], h["y"], h["width"], h["height"]) for h in hits}) == len(hits),
                "Two links share the same clickable bounds")
        unused = set(range(len(hits)))
        result = []
        for source in self.body.findall(".//{*}a"):
            name = source.get("href")[1:]
            note = name in self.notes
            words = self.text[source]
            regions = []
            for index, hit in enumerate(hits):
                if not any(overlap(hit, word) for word in words):
                    continue
                require(hit["href"] == source.get("href") and hit["footnote"] == note,
                        f"Incorrect destination or role on the link to #{name}")
                require(index in unused, f"Hit box shared between labels linking to #{name}")
                unused.remove(index)
                regions.append(hit)
            require(words and all(any(overlap(r, t) for r in regions) for t in words),
                    f"Missing clickable text for #{name}")
            require(self.pages_of(regions) == self.pages_of(words), f"Link to #{name} shifted across page")
            result.append({"target": name, "id": source.get("id"), "footnote": note,
                           "text": original(source), "page": self.page(words[0]),
                           "regions": [self.relative_box(r) for r in regions]})
        require(not unused, "Unrelated or duplicate link boxes")
        return result

    def check_order(self, links):
        footers = [word for note in self.by_note.values() for word in note]
        groups = [self.text[self.body]] if self.continuous else [self.prose, footers]
        for group in groups:
            for a, b in zip(group, group[1:]):
                require(a["baseline"] < b["baseline"] or
                        (a["baseline"] == b["baseline"] and right(a) <= b["x"] + EPS),
                        f"Nonmonotonic text {a['text']!r} before {b['text']!r}")
        note_pages = {name: self.pages_of(items) for name, items in self.by_note.items()}
        if self.continuous:
            return note_pages
        if self.scene["height"] >= 420:
            require(self.page(self.anchors["opening"]) == self.page(self.anchors["title"]),
                    "Footnotes displaced the entire opening paragraph")
        for name, pages in note_pages.items():
            refs = [link["page"] for link in links if link["target"] == name]
            require(refs and pages[0] == refs[0], f"#{name} detached from its first reference {refs}")
            require(pages == list(range(pages[0], pages[-1] + 1)), f"Missing continuation for #{name}")
            if self.key == "index-cards":
                require(len(pages) == 1, f"Unnecessary split of #{name}")
            elif self.scene["width"] <= 480:
                require(len(pages) > 1, "The narrow viewport did not split the long note")
        for number, page in enumerate(self.pages, 1):
            notes = [t for items in self.by_note.values() for t in items if self.page(t) == number]
            if not notes:
                continue
            body = [t for t in self.prose if self.page(t) == number]
            require(not body or max(bottom(t) for t in body) < min(t["y"] for t in notes),
                    "Note does not follow the main text")
            require(page["bottom"] - PADDING - max(bottom(t) for t in notes) <= 2 * notes[-1]["size"],
                    f"Note pulled away from page {number} footer")
        return note_pages

    def check(self):
        self.check_bounds()
        anchors = self.check_targets()
        links = self.check_links()
        notes = self.check_order(links)
        return {"width": self.scene["width"],
                "height": self.scene["sceneHeight"] if self.continuous else self.scene["height"],
                "pages": len(self.pages), "flowResumes": self.scene["flowResumes"], "links": links,
                "anchors": anchors, "notePages": notes}

    def selection(self, selected):
        target = next(iter(self.by_note))
        items = self.by_note[target]
        value = selected["selection"]
        require(value and value["text"] == self.quote, f"Copy changed the source of #{target}")
        first, last = items[0], items[-1]
        require(value["start"] == [first["node"], first["begin"]] and
                value["end"] in ([last["node"], last["end"]], [last["node"] + 1, 0]),
                "Selection did not reach the original note endpoints")
        highlights = selected["highlights"]
        wanted = {t["node"] for t in items}
        for item in self.visible:
            if item["node"]:
                require(any(overlap(item, box) for box in highlights) == (item["node"] in wanted),
                        f"Incorrect highlight at {item['text']!r}, node {item['node']}")
        return value

    def whole_chapter(self, selected):
        # Footnotes can be physically interleaved with later paragraphs.
        # A full-chapter copy must retain the original DOM sequence.
        value = selected["selection"]
        source = original(self.body)
        require(value and value["text"] == source, "Notes changed the chapter's copy order or spelling")
        regions = selected["highlights"]
        require(all(any(overlap(word, box) for box in regions) for word in self.visible),
                "Whole-chapter selection omitted a visible word")
        return {"bytes": len(source.encode()), "start": value["start"], "end": value["end"]}
