"""Verify UTF-8 ranges against the original LTR text, including discretionary marks."""

from xml.etree import ElementTree as ET


MARKS = ("‐", "-")
SHY = "\u00ad"


def require(condition, message):
    if not condition:
        raise AssertionError(message)


def check_glyphs(item, original):
    """A synthetic rich hyphen alone can have an empty source range."""
    a, b = item["begin"], item["end"]
    painted = item["text"]
    context = f"node {item['node']}, bytes {a}..{b}, {painted!r}, source {original!r}"
    glyphs = [g for run in item["runs"] for g in run["glyphs"]]
    require(glyphs and all(run["glyphs"] for run in item["runs"]), f"No glyphs for {context}")
    if painted != original:
        require(painted.endswith(MARKS) and painted[:-1] == original.removesuffix(SHY),
                f"Text changed {context}")
        start = b - len(SHY.encode()) if original.endswith(SHY) else b
        require(glyphs[-1][1:3] == [start, b], f"Wrong hyphen source {context}")
        glyphs.pop()
        original = original.removesuffix(SHY)
        b = start
    boundaries = {a}
    end = a
    for ch in original:
        end += len(ch.encode())
        boundaries.add(end)
    require(end == b, f"Incorrect source extent {context}")
    covered = set()
    for glyph in glyphs:
        lo, hi = glyph[1:3]
        require(lo in boundaries and hi in boundaries and lo < hi, f"UTF-8 split {context}")
        covered.update(range(lo, hi))
    require(covered == set(range(a, b)), f"Missing source bytes {context}")


def mapped(scene, html):
    """Match commands to nonempty DOM text nodes in these simple Latin chapters."""
    nodes = {}
    for item in scene["text"]:
        if item["node"]:
            nodes.setdefault(item["node"], []).append(item)
        else:
            require(scene["layoutEngine"] == "flow" and item["text"] in MARKS and
                    item["begin"] == item["end"] == 0, f"Unexpected generated text {item['text']!r}")
    body = ET.fromstring(html).find("{*}body")
    expected = [(block.get("id"), text.encode()) for block in body
                for text in block.itertext() if text.strip()]
    require(len(nodes) == len(expected), f"Text node count changed {list(nodes)} vs {len(expected)}")
    mapping = dict(zip(sorted(nodes), expected))
    for node, items in nodes.items():
        key, raw = mapping[node]
        offset = 0
        for item in items:
            a, b = item["begin"], item["end"]
            context = f"{key}, node {node}, bytes {a}..{b}, {item['text']!r}"
            require(offset <= a < b <= len(raw), f"Out of order or invalid range {context}")
            require(not raw[offset:a].decode().strip(), f"Missing text {context}")
            original = raw[a:b].decode()
            if scene["layoutEngine"] == "flow":
                require(original == item["text"], f"Flow changed source text {context}")
            check_glyphs(item, original)
            offset = b
        require(not raw[offset:].decode().strip(), f"Missing end of {key}")
    return mapping


def original_text(mapping, item):
    return mapping[item["node"]][1][item["begin"]:item["end"]].decode()
