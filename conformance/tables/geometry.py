"""Validate tables using DOM text, source offsets, page slices and geometric relationships."""

from bisect import bisect_right
from collections import defaultdict
import sys
from xml.etree import ElementTree as ET

sys.dont_write_bytecode = True
from publication import CHAPTERS
from source_map import MARKS, mapped, require


EPS = .02


def right(box):
    return box["x"] + box["width"]


def bottom(box):
    return box["y"] + box["height"]


def center(box):
    return box["x"] + box["width"] / 2


def overlap(a, b):
    return (min(right(a), right(b)) - max(a["x"], b["x"]) > EPS and
            min(bottom(a), bottom(b)) - max(a["y"], b["y"]) > EPS)


def compact(value):
    return "".join(value.split())


class Layout:
    """These two documents contain one table each with one text node per cell."""

    def __init__(self, key, scene):
        self.key = key
        self.scene = scene
        self.pages = scene["pages"]
        self.starts = [p["top"] for p in self.pages]
        self.anchors = {a["id"]: a for a in scene["anchors"]}
        html = CHAPTERS[key].read_bytes()
        self.body = ET.fromstring(html).find("{*}body")
        self.table = self.body.find("{*}table")
        self.quote = "".join(self.table.itertext()).strip()
        self.head = self.table.find("{*}thead/{*}tr")
        self.rows = self.table.findall("{*}tbody/{*}tr")
        # An automatic page header has no source. Filter it before checking
        # all real commands against the original XHTML and glyph byte ranges.
        originals = [t for t in scene["text"] if t["node"]]
        mapping = mapped({**scene, "text": originals}, html)
        leaves = [e for e in self.body.iter() if e.text and e.text.strip()]
        require(len(leaves) == len(mapping), "Unexpected mixed-content cell")
        self.nodes = dict(zip(leaves, sorted(mapping)))
        self.commands = defaultdict(list)
        for item in originals:
            if item["text"].strip():
                self.commands[item["node"]].append(item)
        self.header = self.text(self.head)
        self.by_row = [(row, self.text(row)) for row in self.rows]
        self.body_commands = [t for row, items in self.by_row for t in items]
        self.visible = [t for t in scene["text"] if t["text"].strip()]

    def text(self, element):
        return [command for leaf in element.iter() if leaf in self.nodes
                for command in self.commands[self.nodes[leaf]]]

    def page(self, item):
        # Pages are one-based here and in the gallery.
        index = bisect_right(self.starts, item["y"] + EPS)
        require(1 <= index <= len(self.pages), "Item outside published pages")
        return index

    def ids(self, items):
        return sorted({self.page(item) for item in items})

    def check_bounds(self):
        scene = self.scene
        require(scene["glyphs"] and not scene["missingGlyphs"] and not scene["warnings"],
                f"Missing glyph or warning {scene['warnings']}")
        top = 0
        for page in self.pages:
            require(abs(top - page["top"]) < EPS and 0 < page["bottom"] - top <= scene["height"] + EPS,
                    "Invalid page source range")
            require(not page["blank"] and not page["forced"], "Blank page or geometric cut")
            top = page["bottom"]
        require(abs(scene["sceneHeight"] - top) < EPS, "Scene tail omitted")
        limit = 20 if self.key == "watch" else 0  # publisher body padding
        ordered = sorted(self.visible + scene["images"], key=lambda box: box["y"])
        active = []
        for item in ordered:
            page = self.pages[self.page(item) - 1]
            label = item.get("text", item.get("src"))
            require(item["height"] > 0 and item["width"] > 0, f"Empty box {label!r}")
            require(item["x"] >= limit - EPS and right(item) <= scene["width"] - limit + EPS and
                    item["y"] >= page["top"] + limit - EPS and bottom(item) <= page["bottom"] - limit + EPS,
                    f"Outside page margins {label!r}")
            active = [prev for prev in active if bottom(prev) > item["y"] + EPS]
            for prev in active:
                require(not overlap(prev, item), f"Overlapping {prev.get('text')} and {label!r}")
            active.append(item)

    def check_rows(self):
        # Ordinary rows stay intact and the oversized row is split in
        # source order, with complete words above and below each page edge.
        last = max(bottom(t) for t in self.header)
        long_pages = []
        for row, items in self.by_row:
            require(items and min(t["y"] for t in items) >= last - EPS, f"Row order changed {row.get('id')}")
            last = max(bottom(t) for t in items)
            pages = self.ids(items)
            if row.get("id") == "record":
                long_pages = pages
                # At the wide viewport the entire record can fit on a
                # fresh page. The smaller widths must exercise continuation.
                if self.scene["width"] <= 480:
                    require(len(pages) > 1, "No multi-page body cell")
                require(pages == list(range(pages[0], pages[-1] + 1)), "Gap within long body cell")
                require(self.ids(self.text(row[2])) == pages and
                        self.ids(self.text(row[0]) + self.text(row[1])) == pages[:1],
                        "Time or tide detached from the start of the long log entry")
            else:
                require(len(pages) == 1, f"Short row split {row.get('id')}")
            for cell in row:
                words = self.text(cell)
                require(words, "Empty cell")
                require(all(a["baseline"] < b["baseline"] or
                            (a["baseline"] == b["baseline"] and right(a) <= b["x"] + EPS)
                            for a, b in zip(words, words[1:])), f"Reversed text in {cell.get('id')}")
        return long_pages

    def check_headers(self):
        data_pages = self.ids(self.body_commands)
        require(len(data_pages) > 1 and self.ids(self.header) == data_pages[:1],
                "Missing continuation or detached first header")
        copies = defaultdict(list)
        for item in self.visible:
            if not item["node"]:
                require(item["begin"] == item["end"] == 0, "Generated text has a DOM interval")
                if item["text"] not in MARKS:
                    copies[self.page(item)].append(item)
        require(sorted(copies) == data_pages[1:], "Missing, orphaned or extra generated headers")
        expected = compact("".join(self.head.itertext()))
        for number, words in copies.items():
            text = compact("".join(t["text"] for t in sorted(words, key=lambda t: t["x"])))
            require(text == expected, f"Page {number} repeats an incorrect header {text!r}")
            require(max(bottom(t) for t in words) <=
                    min(t["y"] for t in self.body_commands if self.page(t) == number) + EPS,
                    f"Page {number} header intersects its body")
            # Only the generating row has DOM anchors. Every repeat keeps
            # the original columns in the same viewport.
            require(len(words) == len(self.header), "Header command count changed")
            for a, b in zip(sorted(self.header, key=lambda t: t["x"]), sorted(words, key=lambda t: t["x"])):
                require(a["text"] == b["text"] and abs(a["x"] - b["x"]) < EPS and
                        abs(a["width"] - b["width"]) < EPS, "Header column moved")
        return data_pages

    def check_anchors(self):
        wanted = {e.get("id"): e for e in self.body.iter() if e.get("id")}
        require(set(self.anchors) == set(wanted) and len(self.anchors) == len(self.scene["anchors"]),
                f"Missing, extra or duplicate anchors {set(wanted) ^ set(self.anchors)}")
        for key, element in wanted.items():
            anchor = self.anchors[key]
            items = self.scene["images"] if key == "buoy" else self.text(element)
            first = min(items, key=lambda t: t["y"])
            require(self.page(anchor) == self.page(first) and anchor["y"] <= first["y"] + EPS,
                    f"Anchor #{key} missed its start page")
            if element.tag.endswith(("}td", "}th")):
                require(all(anchor["x"] <= word["x"] + EPS and right(word) <= right(anchor) + EPS
                            for word in items), f"#{key} text outside its column")
        if self.key == "table":
            return
        boxes = self.anchors
        # Colspan 3 and 2 reach the outer boundaries of the included columns.
        for key, last in (("dawn-label", "entry"), ("change-label", "level")):
            require(abs(boxes[key]["x"] - boxes["time"]["x"]) < EPS and
                    abs(right(boxes[key]) - right(boxes[last])) <= 1 + EPS,
                    f"Incorrect colspan for #{key}")
        # The anchor for a spanning cell starts on its first row. If a
        # page break intervenes, the next page starts with a header and
        # the second row must continue to reserve the time column.
        first_page, next_page = self.page(boxes["twice"]), self.page(boxes["inner"])
        require(boxes["twice"]["y"] < boxes["inner"]["y"] and
                next_page in (first_page, first_page + 1) and
                abs(boxes["inner"]["x"] - boxes["outer"]["x"]) < EPS and
                abs(boxes["inner-note"]["x"] - boxes["outer-note"]["x"]) < EPS,
                "Second row lost the rowspan or shifted columns")
        if first_page == next_page:
            require(bottom(boxes["twice"]) + EPS >= boxes["inner"]["y"], "Gap between spanned rows")
        else:
            resumed = [row.get("id") for row, items in self.by_row if next_page in self.ids(items)]
            require(resumed[0] == "three", "Page did not resume on the second spanned row")
        by_id = {e.get("id"): self.text(e) for e in self.nodes}
        require(abs(center(by_id["time"][0]) - center(by_id["start"][0])) < EPS,
                "Time column lost center alignment")
        require(abs(right(by_id["level"][0]) - right(by_id["first-height"][0])) <= 1 + EPS,
                "Tide column lost right alignment")
        require(right(by_id["start"][0]) < by_id["first-height"][0]["x"] and
                right(by_id["first-height"][0]) < by_id["first-note"][0]["x"], "Columns touch")
        first = min(t["y"] for t in self.header)
        last = max(bottom(t) for t in self.body_commands)
        require(max(bottom(t) for t in by_id["opening"] + self.scene["images"]) < first and
                last < min(t["y"] for t in by_id["close"]), "Table overlaps surrounding prose")
        require(len(self.scene["images"]) == 1 and self.scene["images"][0]["src"].endswith("assets/buoy.svg"),
                "Missing introductory illustration")

    def check(self):
        self.check_bounds()
        long_pages = self.check_rows()
        headers = self.check_headers()
        self.check_anchors()
        return {"pages": len(self.pages), "tablePages": headers, "headerPages": headers[1:],
                "longRowPages": long_pages, "pageResumes": self.scene["pageResumes"],
                "copyBytes": len(self.quote.encode())}

    def check_selection(self, scene):
        selection = scene["selection"]
        require(selection and selection["text"] == self.quote, "Full-table copy changed or repeated text")
        require(selection["start"] == [self.header[0]["node"], self.header[0]["begin"]],
                "Copy did not begin at the real header")
        last = self.body_commands[-1]
        require(selection["end"] in ([last["node"], last["end"]], [last["node"] + 1, 0]),
                "Copy did not stop at the last cell")
        boxes = scene["highlights"]
        for item in self.header + self.body_commands:
            require(any(overlap(item, region) for region in boxes), f"Unselected cell text {item['text']}")
        for item in self.visible:
            if not item["node"] and item["text"] not in MARKS:
                require(not any(overlap(item, region) for region in boxes), "Repeated header became selectable")
