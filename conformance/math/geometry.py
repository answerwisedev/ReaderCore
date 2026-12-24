"""Compare the EPUB's MathML with Scene metadata, source bytes and painted ink."""

from math import ceil, floor
import sys
from xml.etree import ElementTree as ET

from publication import FONT, MATH, MATHML, ROOT, SOURCE
sys.path.insert(0, str(ROOT.parents[1] / "examples/render"))
from source_map import mapped, require
from test_columns import check_fragments, slot
from test_paint import read_png


BODY = ET.parse(SOURCE).find("{*}body")
FORMULAS = {m.get("id"): m for m in BODY.iter(MATHML + "math")}
EPS = .04


def right(b):
    return b["x"] + b["width"]


def bottom(b):
    return b["y"] + b["height"]


def cx(b):
    return b["x"] + b["width"] / 2


def cy(b):
    return b["y"] + b["height"] / 2


def inside(b, parent):
    return (parent["x"] - EPS <= b["x"] and right(b) <= right(parent) + EPS and
            parent["y"] - EPS <= b["y"] and bottom(b) <= bottom(parent) + EPS)


def overlaps(a, b):
    return (min(right(a), right(b)) - max(a["x"], b["x"]) > EPS and
            min(bottom(a), bottom(b)) - max(a["y"], b["y"]) > EPS)


def tag(element):
    return element.tag.removeprefix(MATHML)


def check_tree(expression, tokens):
    """Follow real XML operands, even where paint order differs from source order."""
    key = expression["id"]
    xml = FORMULAS[key]
    require(expression["display"] == (xml.get("display") == "block"), f"{key} display type")
    require(expression["mathFont"] and expression["altText"] == xml.get("alttext"), f"{key} font or alternative")
    nodes = expression["nodes"]
    rules = expression["rules"].copy()
    expected = list(xml.iter())
    require([n["role"] for n in nodes] == [tag(e) for e in expected], f"{key} roles changed")
    require([n["id"] for n in nodes] == [e.get("id", "") for e in expected], f"{key} ids changed")
    number = dict(zip(expected, range(1, len(nodes) + 1)))
    boxes = dict(zip(expected, nodes))
    sizes = {t["command"]: t["size"] for t in tokens}
    source = set()
    require(nodes[0]["parent"] == 0, f"{key} invalid root")
    require(nodes[0]["operand"] == "expression", f"{key} missing formula entry")
    operands = {"mfrac": ["numerator", "denominator"], "msqrt": ["radicand"],
                "msub": ["base", "subscript"], "msup": ["base", "superscript"],
                "msubsup": ["base", "subscript", "superscript"]}
    for element, node in boxes.items():
        role = tag(element)
        start, end = node["commandBegin"], node["commandEnd"]
        ctx = f"{key}/{role} #{number[element]}"
        require(0 <= start < end and node["width"] > 0 and node["height"] > 0 and
                node["y"] - EPS <= node["baseline"] <= bottom(node) + EPS, f"{ctx} empty box or range")
        children = [boxes[child] for child in element]
        stream = [t for t in tokens if t["node"] and start <= t["command"] < end]
        require(stream and node["start"] == [stream[0]["node"], stream[0]["begin"]] and
                node["end"] == [stream[-1]["node"], stream[-1]["end"]], f"{ctx} incorrect source range")
        if role in operands:
            require([child["operand"] for child in children] == operands[role], f"{ctx} wrong operand order")
        for child in children:
            require(child["parent"] == number[element] and inside(child, node) and
                    start <= child["commandBegin"] < child["commandEnd"] <= end, f"{ctx} operand escaped its parent")
        if not children:
            chunk = [t for t in tokens if start <= t["command"] < end]
            require(chunk and all(t["node"] for t in chunk) and "".join(t["text"] for t in chunk) == element.text,
                    f"{ctx} wrong source command")
            for t in chunk:
                # Stretched delimiters position their glyph(s) from the bottom.
                baseline = bottom(node) if element.text in ("(", ")") else node["baseline"]
                require(t["command"] not in source and inside(t, node) and abs(t["baseline"] - baseline) < EPS,
                        f"{ctx} duplicated text or misplaced baseline")
                source.add(t["command"])
        elif role in ("msup", "msub", "msubsup"):
            base = children[0]
            for script in children[1:]:
                sub = role != "msup" and script is children[1]
                delta = script["baseline"] - base["baseline"]
                smaller = sizes[script["commandBegin"]] < sizes[base["commandBegin"]]
                require(script["x"] >= right(base) - EPS and smaller and (delta > 0 if sub else delta < 0),
                        f"{ctx} invalid script")
            if role == "msubsup":
                require(bottom(children[2]) < children[1]["y"], f"{ctx} scripts collide")
        elif role == "mfrac":
            num, den = children
            require(abs(cx(num) - cx(den)) < EPS and num["baseline"] < den["baseline"], f"{ctx} misplaced operands")
            bars = [r for r in rules if inside(r, node) and bottom(num) < r["y"] and bottom(r) < den["y"]
                    and r["width"] >= max(num["width"], den["width"]) - EPS]
            require(len(bars) == 1, f"{ctx} missing or repeated fraction bar")
            rules.remove(bars[0])
        elif role == "msqrt":
            operand, = children
            signs = [t for t in tokens if start <= t["command"] < end and t["node"] == 0]
            require(len(signs) == 1 and signs[0]["text"] == "√" and cx(signs[0]) < operand["x"] and
                    signs[0]["begin"] == signs[0]["end"] == 0 and bottom(signs[0]) >= bottom(operand) - EPS,
                    f"{ctx} missing radical")
            bars = [r for r in rules if inside(r, node) and bottom(r) < operand["y"]
                    and r["x"] <= operand["x"] + EPS and right(r) >= right(operand) - EPS]
            require(len(bars) == 1, f"{ctx} missing or repeated overbar")
            rules.remove(bars[0])
        elif role == "mtable":
            first, second = children
            for i, row in enumerate(element, 1):
                require(boxes[row]["operand"] == "matrix-row" and boxes[row]["row"] == i, "Wrong row")
                for j, cell in enumerate(row, 1):
                    require(boxes[cell]["operand"] == "matrix-cell" and boxes[cell]["row"] == i and
                            boxes[cell]["column"] == j, "Wrong matrix coordinate")
            require(bottom(first) <= second["y"] + EPS, f"{ctx} overlapping matrix rows")
            for a, b in zip(*element):
                require(abs(cx(boxes[a]) - cx(boxes[b])) < EPS, f"{ctx} matrix column mismatch")
            fences = [boxes[e] for e in expected if e.text in ("(", ")")]
            require(len(fences) == 2 and all(f["y"] <= node["y"] + EPS and
                    bottom(f) >= bottom(node) - EPS for f in fences), f"{ctx} delimiters too short")
        else:
            require(all(right(a) <= b["x"] + EPS for a, b in zip(children, children[1:])),
                    f"{ctx} overlapping operands")
    require(not rules, f"{key} stray rules")
    root = nodes[0]
    indices = [item["command"] for item in tokens + expression["rules"]]
    require(sorted(indices) == list(range(root["commandBegin"], root["commandEnd"])), f"{key} incomplete commands")
    require(source == {t["command"] for t in tokens if t["node"]}, f"{key} unassigned tokens")
    require(sum(t["text"] == "√" for t in tokens) == len(list(xml.iter(MATHML + "msqrt"))),
            f"{key} radical count")


def check_layout(scene, inset, size):
    check_fragments(scene, inset)
    require([m["id"] for m in scene["math"]] == list(FORMULAS), "Missing, reordered or duplicate expressions")
    require(all(t["node"] or t["text"] in ("√", "‐", "-") for t in scene["text"]), "Unexpected generated text")
    real = [t for t in scene["text"] if t["node"]]
    sources = mapped(dict(scene, text=real), SOURCE.read_bytes())
    command = {t["command"]: t for t in scene["text"]}
    require(len(command) == len(scene["text"]), "Duplicate command index")
    track = {(f["page"], f["column"]): f for f in scene["columnFragments"]}
    anchors = {a["id"]: a for a in scene["anchors"]}
    require(len(anchors) == len(scene["anchors"]), "Duplicate anchor")
    claims, formulas = set(), {}
    for expression in scene["math"]:
        key, root = expression["id"], expression["nodes"][0]
        pos = slot(scene, root, inset)
        require(inside(root, anchors[key]) and slot(scene, anchors[key], inset) == pos, f"{key} anchor detached")
        frame = track[pos]
        start, end = root["commandBegin"], root["commandEnd"]
        require(frame["begin"] <= start < end <= frame["end"] and not claims.intersection(range(start, end)),
                f"{key} command range crosses a column or another formula")
        claims.update(range(start, end))
        tokens = [command[i] for i in range(start, end) if i in command]
        check_tree(expression, tokens)
        require(all(slot(scene, t, inset) == pos for t in tokens) and
                all(slot(scene, r, inset) == pos for r in expression["rules"]), f"{key} split across columns")
        scale = expression["scale"]
        require(0 < scale <= 1 and any(abs(t["size"] - size * scale) < EPS for t in tokens),
                f"{key} ignored effective font size")
        if expression["display"]:
            require(abs(cx(root) - cx(frame)) < EPS, f"{key} not centered")
        require(not any(overlaps(root, m["nodes"][0]) for m in formulas.values()), f"{key} formula collision")
        formulas[key] = dict(page=pos[0] + 1, column=pos[1] + 1, tokens=tokens, **expression)
    mixed = set()
    for t in scene["text"]:
        font = MATH if t["command"] in claims else FONT
        require(all(r["face"] == "book:EPUB/fonts/" + font.name for r in t["runs"]),
                f"Wrong typeface for {t['text']!r}")
        if t["command"] in claims:
            continue
        require(t["text"] != "√", "Orphaned radical")
        for key, expression in formulas.items():
            root = expression["nodes"][0]
            require(not overlaps(root, t), f"Text {t['text']!r} overlaps {key}")
            if (t["text"].strip() and t["y"] < cy(root) < bottom(t) and
                    slot(scene, t, inset) == slot(scene, root, inset)):
                require(not expression["display"] and abs(t["baseline"] - root["baseline"]) < EPS,
                        f"{key} baseline mismatch with {t['text']!r}")
                mixed.add(key)
    require(mixed, "No inline formula shared a line with surrounding text")
    return formulas, sources


def check_selection(scene, query, saved, key):
    match = scene["selection"]
    require(match["text"] == query and saved.setdefault(key, match) == match, f"Shifted {key} selection")
    require(scene["highlights"], f"Missing {key} highlight")
    def marked(x, y):
        return any(b["x"] <= x <= right(b) and b["y"] <= y <= bottom(b) for b in scene["highlights"])

    if key == "decimal":
        number, = [t for t in scene["text"] if t["text"] == "12.5"]
        require(match["end"] == [number["node"], 3], "Partial decimal did not end after the point")
        for glyph in number["runs"][0]["glyphs"]:
            x = number["originX"] + glyph[3] + glyph[5] / 2
            require(marked(x, cy(number)) == (glyph[2] <= 3), "Decimal highlight crossed a glyph boundary")
    for t in scene["text"]:
        if not t["node"] or not t["text"].strip():
            continue
        lo, hi = [t["node"], t["begin"]], [t["node"], t["end"]]
        if lo < match["start"] < hi or lo < match["end"] < hi:
            continue
        selected = match["start"] <= lo and hi <= match["end"]
        require(marked(cx(t), cy(t)) == selected, f"{key} highlight mismatch at {t['text']!r} {lo}")


def check_ink(image, scene, formulas):
    """Probe each glyph advance and each rule in local coordinates on a clean page."""
    pixel = read_png(image)
    top = scene["pages"][scene["page"] - 1]["top"]

    def ink(x, y):
        r, g, b, a = pixel(x, y)
        return a and g > r + 12 and g > b

    glyphs, rules = 0, 0
    for key, item in formulas.items():
        if scene["page"] != item["page"]:
            continue
        for t in item["tokens"]:
            for run in t["runs"]:
                for glyph in run["glyphs"]:
                    # A stretched glyph cluster may use several parts with
                    # only the first part reporting the assembly's advance.
                    if not glyph[5]:
                        continue
                    start = t["originX"] + glyph[3]
                    xs = range(floor(start), ceil(start + glyph[5]))
                    ys = range(floor(t["y"] - top), ceil(bottom(t) - top))
                    require(any(ink(x, y) for y in ys for x in xs), f"{key} unpainted {t['text']!r}")
                    glyphs += 1
        for rule in item["rules"]:
            xs = range(ceil(rule["x"]), floor(right(rule)))
            ys = range(floor(rule["y"] - top), ceil(bottom(rule) - top))
            require(xs and all(any(ink(x, y) for y in ys) for x in xs), f"{key} broken rule")
            rules += 1
    return glyphs, rules
