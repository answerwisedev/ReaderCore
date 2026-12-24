"""Relational checks for horizontal layout. All geometry is local to one scene."""

from bisect import bisect_right
from collections import Counter, defaultdict
from itertools import combinations
from pathlib import Path
import re
import sys
from xml.etree import ElementTree as ET

sys.dont_write_bytecode = True
from publication import source
from source_map import mapped, require


EPS = .02


def right(box):
    return box["x"] + box["width"]


def bottom(box):
    return box["y"] + box["height"]


def intersects(a, b):
    return (min(right(a), right(b)) - max(a["x"], b["x"]) > EPS and
            min(bottom(a), bottom(b)) - max(a["y"], b["y"]) > EPS)


def ordered(boxes):
    return sorted(boxes, key=lambda b: (b["y"], b["x"]))


def rows(items):
    result = defaultdict(list)
    for item in items:
        result[round(item["baseline"], 2)].append(item)
    return [sorted(result[y], key=lambda box: box["x"]) for y in sorted(result)]


class Layout:
    def __init__(self, key, scene, narrow=False, *, html=None):
        self.key = key
        self.scene = scene
        self.pages = scene["pages"]
        self.starts = [p["top"] for p in self.pages]
        self.anchors = {a["id"]: a for a in scene["anchors"]}
        self.images = ordered(scene["images"])
        if html is None:
            html = source(key).read_bytes()
        self.mapping = mapped(scene, html)
        self.body = ET.fromstring(html).find("{*}body")
        # Symmetric publisher padding is an input to the test. Read the
        # declaration so viewport and margins need no golden coordinates.
        self.narrow = narrow
        styles = ((source(key).parent / "narrow.css").read_text(encoding="utf-8") if narrow
                  else ET.fromstring(html).findtext("{*}head/{*}style"))
        pad = re.search(r"\n\s*body\s*\{\s*padding:([^;]+)", styles)
        values = [float(t.removesuffix("px")) for t in pad.group(1).split()]
        self.vertical, self.left = values[0], values[-1]
        self.right = scene["width"] - self.left
        self.blocks = defaultdict(list)
        self.text = [c for c in scene["text"] if c["text"].strip()]
        # Figure captions can now paint after the start of the paragraph
        # following the figure. Recover the XML reading order with UTF-8
        # source anchors. mapped() has already checked every node's ranges
        # in command order, so sorting cannot mask a repeated or lost word.
        self.logical = sorted((c for c in self.text if c["node"]), key=lambda c: (c["node"], c["begin"]))
        for item in self.logical:
            self.blocks[self.mapping[item["node"]][0]].append(item)
        self.figures = {el.get("id"): el for el in self.body.findall("{*}figure")}

    def page(self, box):
        index = bisect_right(self.starts, box["y"] + EPS) - 1
        require(index >= 0 and bottom(box) <= self.pages[index]["bottom"] + EPS,
                f"{self.key} box crosses a page {box.get('text', box.get('src', box.get('id')))}")
        return index

    def check_content(self, *, allow_image_pages=False):
        s = self.scene
        require(not s["warnings"] and not s["missingGlyphs"] and s["glyphs"], f"Font or paint failure {s['warnings']}")
        require(not any(p["blank"] or p["forced"] for p in self.pages), "Unexpected blank page or forced cut")
        require(all(abs(a["bottom"] - b["top"]) < EPS for a, b in zip(self.pages, self.pages[1:])),
                "Page source ranges overlap or skip content")
        expected = Counter(Path(img.get("src")).name for img in self.body.findall(".//{*}img"))
        actual = Counter(Path(item["src"]).name for item in self.images)
        require(actual == expected, f"Missing or repeated images {actual} vs {expected}")
        wanted = {e.get("id") for e in self.body.iter() if e.get("id")}
        require(set(self.anchors) == wanted and len(self.anchors) == len(s["anchors"]),
                f"Missing or duplicate anchors {self.anchors.keys()} vs {wanted}")
        for box in self.images + self.text:
            index = self.page(box)
            require(box["width"] > 0 and box["height"] > 0, "Empty box")
            require(box["x"] >= self.left - EPS and right(box) <= self.right + EPS,
                    f"Horizontal overflow near {box.get('text', box.get('src'))}")
            require(box["y"] >= self.starts[index] + self.vertical - EPS and
                    bottom(box) <= self.starts[index] + s["height"] - self.vertical + EPS,
                    f"Outside vertical page margins near {box.get('text', box.get('src'))}")
        for a, b in combinations(self.images, 2):
            require(not intersects(a, b), "Image boxes overlap")
        for image in self.images:
            for item in self.text:
                require(not intersects(image, item), f"Image {image['src']} overlaps {item['text']}")
        active = []
        for box in ordered(self.text):
            active = [a for a in active if bottom(a) > box["y"] + EPS]
            for other in active:
                require(not intersects(other, box), f"Text overlap between {other['text']} and {box['text']}")
            active.append(box)
        # A page edge may change the relative order of body and caption,
        # but neither stream may reverse direction or lose content.
        streams = defaultdict(list)
        for item in self.logical:
            key = self.mapping[item["node"]][0]
            streams["caption" if key in self.figures else "body"].append(item)
        # The journal's issue labels float to the right of the masthead
        # and footer. Their horizontal order is independent of the prose.
        labels = {el.text.encode() for el in self.body.findall(".//{*}span[@class='issue']")}
        labels = {node for node, (_, raw) in self.mapping.items() if raw in labels}
        for stream, commands in streams.items():
            progress = [self.page(c) for c in commands]
            require(progress == sorted(progress), f"{stream} reading progress reverses at a page edge")
            for a, b in zip(commands, commands[1:]):
                if a["node"] != b["node"] and (a["node"] in labels or b["node"] in labels):
                    continue
                require(a["baseline"] < b["baseline"] or
                        (a["baseline"] == b["baseline"] and right(a) <= b["x"] + EPS),
                        f"{stream} word order reversed near {a['text']}")
        occupied = {self.page(c) for c in self.logical}
        if allow_image_pages:
            occupied.update(self.page(image) for image in self.images)
        require(occupied == set(range(len(self.pages))), "Page has no source content")
        for key, items in self.blocks.items():
            if not key:
                continue
            first = items[0]
            block = self.figures.get(key)
            if block is not None:
                key = block.find("{*}figcaption").get("id")
            anchor = self.anchors[key]
            require(self.page(anchor) == self.page(first) and
                    anchor["y"] - EPS <= first["baseline"] <= bottom(anchor) + EPS,
                    f"Anchor #{key} missed its first line")
            for line in rows(items):
                require(all(right(a) <= b["x"] + EPS for a, b in zip(line, line[1:])),
                        f"Overlapping words in #{key}")

    def wrap(self, key, obstacle, side, gap, reclaim=True):
        if self.narrow:
            gap = 12  # layout/narrow.css sets the same inner margin on all floats.
        west = side == "left"
        edge = obstacle["x"] - self.left if west else self.right - right(obstacle)
        require(abs(edge) < EPS, f"{key} detached {side} float")
        beside = restored = False
        for line in rows(self.blocks[key]):
            x, end = line[0]["x"], right(line[-1])
            y = line[0]["baseline"]
            if obstacle["y"] <= y < bottom(obstacle):
                beside = True
                space = x - right(obstacle) if west else obstacle["x"] - end
                require(space >= gap - EPS, f"#{key} missing {side} gap, {space} vs {gap}")
            elif y >= bottom(obstacle):
                restored |= x < right(obstacle) - EPS if west else end > obstacle["x"] + EPS
        require(beside, f"#{key} never wraps beside {side} float")
        require(restored or not reclaim, f"#{key} never reclaims the {side} edge")

    def caption(self, key, caption, image):
        area = self.anchors[key]
        cap = self.anchors[caption]
        items = self.blocks[key]
        require(len({self.page(box) for box in [area, cap, image, *items]}) == 1,
                "Image and caption split across pages")
        require(area["y"] <= image["y"] and bottom(image) < min(c["y"] for c in items),
                "Caption touches or overlaps image")
        for box in [image, *items]:
            require(area["x"] - EPS <= box["x"] and right(box) <= right(area) + EPS
                    and bottom(box) <= bottom(area) + EPS, f"#{caption} escaped its figure")
        for item in self.logical:
            if self.mapping[item["node"]][0] != key:
                require(not intersects(area, item), f"Text entered #{key} near {item['text']!r}")
        return area

    def inline(self, key, image, align):
        row, = [r for r in rows(self.blocks[key]) if r[0]["x"] < image["x"] < r[-1]["x"]
                and r[0]["y"] < bottom(image) and bottom(r[0]) > image["y"]]
        base = row[0]["baseline"]
        if align == "baseline":
            require(abs(bottom(image) - base) < EPS, f"#{key} lost baseline alignment")
        elif align == "middle":
            require(row[0]["y"] < image["y"] + image["height"] / 2 < base < bottom(image),
                    f"#{key} lost middle alignment")
        else:
            require(image["y"] < base < bottom(image), f"#{key} lost text-bottom alignment")

    def check_layout(self):
        self.check_content()
        key, images = self.key, self.images
        if key == "float-left":
            self.wrap("flow", images[0], "left", 24)
        elif key == "float-right":
            self.wrap("flow", images[0], "right", 24)
        elif key == "float-both":
            west, east = images
            require(west["y"] < bottom(east) and east["y"] < bottom(west), "Opposing images got stacked")
            self.wrap("flow", west, "left", 20)
            self.wrap("flow", east, "right", 20)
        elif key == "float-clear":
            for target, image in zip(("clear-left", "clear-right", "clear-both", "clear-both"), images):
                line = rows(self.blocks[target])[0]
                require(self.anchors[target]["y"] >= bottom(image) + 10 - EPS and
                        abs(line[0]["x"] - self.left) < EPS, f"#{target} failed to clear its float")
        elif key == "inline":
            for target, image in zip(("baseline", "middle", "text-bottom"), images):
                self.inline(target, image, target)
        elif key == "caption":
            area = self.caption("specimen", "caption", images[0])
            require(len(rows(self.blocks["specimen"])) >= 2, "Caption did not wrap")
            self.wrap("flow", area, "left", 22)
        elif key == "tidepool":
            _, coast, crab = images
            area = self.caption("pool", "pool-caption", coast)
            self.wrap("inlet", area, "left", 26)
            self.wrap("shelter", crab, "right", 24, reclaim=False)
            require(self.anchors["subhead"]["y"] >= bottom(area) - EPS, "Heading failed to clear figure")
        else:
            self.check_logbook()

    def survey_lines(self):
        """Separate the full-width lead, the lines by the figure and the full-width tail."""
        area = self.anchors["pool"]
        before, beside, after = [], [], []
        for line in rows(self.blocks["survey"]):
            baseline = line[0]["baseline"]
            if baseline < area["y"]:
                before.append(line)
            elif line[0]["y"] < bottom(area) + 12 - EPS:  # publisher's bottom margin
                beside.append(line)
            else:
                after.append(line)
        return before, beside, after

    def check_later_margin(self):
        later = [row for row in rows(self.blocks["survey"])
                 if self.page(row[0]) > self.page(self.anchors["pool"])]
        require(later and all(abs(row[0]["x"] - self.left) < EPS for row in later),
                "Float leaked into a later page of the survey")

    def check_logbook(self):
        first, keys, wind, last = self.images
        area = self.caption("pool", "caption", first)
        require(len(rows(self.blocks["pool"])) >= 2, "Expected a multi-line caption")
        approach = self.blocks["approach"]
        require({self.page(c) for c in approach} == {0} and self.page(first) == 1,
                "The leading figure should move as a unit to the next page")
        require(abs(area["y"] - self.starts[1] - self.vertical) < EPS, "Deferred figure missed the page top")
        before, beside, after = self.survey_lines()
        require(len(before) >= 2 and self.page(self.anchors["survey"]) == 0,
                "The survey must use the available space before the deferred float")
        require(all(self.page(line[0]) == 0 and abs(line[0]["x"] - self.left) < EPS and
                    right(line[-1]) > right(area) + EPS for line in before),
                "Page one reserves space for an absent float")
        leading = before[1][0]["baseline"] - before[0][0]["baseline"]
        available = self.pages[0]["bottom"] - self.vertical - bottom(before[-1][0])
        require(available < 2 * leading, "Page one leaves several lines unused")
        require(beside and self.page(beside[0][0]) == 1 and
                beside[0][0]["baseline"] < area["y"] + leading and
                all(line[0]["x"] >= right(area) + 18 - EPS for line in beside) and
                any(line[0]["baseline"] >= self.anchors["caption"]["y"] for line in beside),
                "The continued paragraph must wrap beside both the image and caption")
        self.wrap("survey", area, "left", 18)
        require(len({self.page(c) for c in self.blocks["survey"]}) > 1, "Survey did not cross a page")
        require(after and self.page(after[0][0]) == self.page(area) and
                all(abs(row[0]["x"] - self.left) < EPS for row in after),
                "Survey never reclaimed the left edge below the figure")
        self.wrap("return", keys, "right", 16)
        self.inline("signal", wind, "middle")
        require(self.anchors["signal"]["y"] >= bottom(keys) + 10 - EPS, "Signal failed to clear right float")
        require(first["src"] == last["src"] and first["width"] > last["width"] and
                self.page(first) < self.page(last), "Repeated image lost independent size or placement")
        self.wrap("evening", last, "left", 16)
        require(self.anchors["ledger"]["y"] >= bottom(last) + 10 - EPS, "Final paragraph failed to clear")
