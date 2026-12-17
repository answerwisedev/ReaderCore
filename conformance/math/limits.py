"""Verify intrinsic formula sizing, reading anchors and tall math delimiters offline."""

from argparse import ArgumentParser
from hashlib import sha256
import json
from math import ceil, floor
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
from xml.etree import ElementTree as ET

sys.dont_write_bytecode = True
from check import FIELDS, QUOTES, publication
from geometry import (EPS, FONT, MATH, MATHML, bottom, check_fragments, check_ink,
                      check_layout, check_selection, cx, cy, inside, mapped, overlaps,
                      read_png, require, right, slot, tag)


PROFILES = ((320, 480, 34), (320, 480, 38), (390, 640, 42), (390, 640, 46),
            (360, 600, 50), (768, 768, 28), (320, 480, 26))
WIDE = (1200, 900)
STRETCH = Path(__file__).with_name("stretch.xhtml").resolve()


def fingerprint(path):
    return sha256(path.read_bytes()).hexdigest()


def renderer(exe, work, source, width, height, *options):
    image, layout, preview = (work / name for name in ("page.png", "layout.json", "first.png"))
    args = [exe, source, "--width", str(width), "--height", str(height), "--columns", "1",
            "--paragraph", "optimized", "--json", layout, "--output", image, *options]

    def render(*flags, reference=None):
        for target in (image, layout, preview):
            target.unlink(missing_ok=True)
        if reference is None:
            flags = ("--preview", preview, "--resume", "--cache-replay", *flags)
        result = subprocess.run([*args, *flags], cwd=work, capture_output=True, text=True, timeout=30)
        require(result.returncode == 0, (args, flags, result.stderr))
        scene = json.loads(layout.read_bytes())
        require(scene["layoutEngine"] == "flow" and scene["paragraphStrategy"] == "optimized" and
                not scene["warnings"] and not scene["missingGlyphs"] and not scene["images"],
                (source.name, scene["warnings"], scene["missingGlyphs"]))
        require(scene["width"] == width and scene["height"] == height and scene["columns"]["count"] == 1,
                "Unexpected viewport")
        if reference is not None:
            for key in FIELDS:
                require(scene[key] == reference[key], f"{key} changed after replay or selection")
            if scene["page"] == 1 and not scene.get("highlights"):
                require(fingerprint(image) == reference["firstPageSHA256"], "Cold first page differs")
        else:
            pages = len(scene["pages"])
            require(pages and all(not p["blank"] and not p["forced"] for p in scene["pages"]),
                    "Unexpected page break")
            require(scene["resumes"] == pages and scene["flowResumes"] == pages - 1 and
                    (pages == 1 or scene["earlyPreview"] and scene["flowCheckpointBytes"]), "Incomplete resume")
            require(scene["cacheBytes"] and scene["previewCommands"] and
                    image.read_bytes() == preview.read_bytes(), "Incomplete replay or changed preview")
            scene["firstPageSHA256"] = fingerprint(image)
        return scene

    return render, image


def save(image, out, name):
    path = "pages/" + name + ".png"
    if out:
        (out / path).write_bytes(image.read_bytes())
    return dict(path=path, sha256=fingerprint(image))


def field(exe, work, book, out, profile, quotes, natural=None):
    width, height, size = profile
    name = f"{width}x{height}-{size}"
    render, image = renderer(exe, work, book, width, height, "--mode", "reader", "--font-size", str(size))
    scene = render()
    formulas, source = check_layout(scene, size, size)
    measure = scene["columns"]["width"]
    require(abs(measure - (width - 2 * size)) < EPS, f"{name} unexpected reader insets")
    result = dict(name=name, width=width, height=height, size=size, measure=measure,
                  pages=len(scene["pages"]), flowResumes=scene["flowResumes"], cacheBytes=scene["cacheBytes"],
                  formulas={}, reduced=[], images=[])
    # The wide control uses the same chapter, CSS, fonts and requested size.
    # These particular expressions are all shorter than a fresh column.
    for key, item in formulas.items():
        box = item["nodes"][0]
        scale = item["scale"]
        control = natural["formulas"][key] if natural else box
        require(control["height"] < height - 2 * size, f"{name}/{key} height-limited control")
        reduction = control["width"] > measure
        require((scale < 1) == reduction, f"{name}/{key} unwarranted reduction or overflow")
        if reduction:
            require(measure * .99 <= box["width"] <= measure + EPS, f"{name}/{key} width not recovered")
            require(abs(scale * size * 64 - round(scale * size * 64)) < .001, f"{name}/{key} off size grid")
            result["reduced"].append(key)
        else:
            require(scale == 1 and all(abs(box[k] - control[k]) < EPS for k in ("width", "height")),
                    f"{name}/{key} changed its natural dimensions")
        result["formulas"][key] = dict(page=item["page"], scale=scale, width=box["width"], height=box["height"],
                                       naturalWidth=control["width"], naturalHeight=control["height"])
    require(natural is not None or not result["reduced"], f"{name} wide control already scaled")
    # Replay the saved UTF-8 range at the new page rather than searching again.
    quote = work / "nested.bin"
    flags = ("--load-quote", quote) if quotes else ("--highlight", QUOTES["nested"], "--save-quote", quote)
    page = formulas["rms"]["page"]
    selected = render("--page", str(page), *flags, reference=scene)
    check_selection(selected, QUOTES["nested"], quotes, "nested")
    root = formulas["rms"]["nodes"][0]
    # The half-open end at the end of a text node is also representable
    # as offset zero in the immediately following DOM node.
    node, offset = root["end"]
    ends = [root["end"]]
    if offset == len(source[node][1]):
        ends.append([node + 1, 0])
    require(selected["selection"]["start"] == root["start"] and selected["selection"]["end"] in ends,
            f"{name} selection escaped nested formula")
    result["highlight"] = save(image, out, f"{name}-{page}-selection")
    render("--page", "1", reference=scene)
    for number in sorted({page, *(formulas[key]["page"] for key in result["reduced"])}):
        direct = render("--page", str(number), reference=scene)
        require(direct["page"] == number, "Wrong formula page")
        glyphs, rules = check_ink(image, direct, formulas)
        require(glyphs > 0, f"{name}/{number} missing math ink")
        result["images"].append(dict(page=number, glyphs=glyphs, rules=rules,
                                     **save(image, out, f"{name}-{number}")))
    return result, source


def stretch_tree(expression, xml, tokens, native):
    """Check the actual XML operands including inferred rows, cells and a degree."""
    nodes = expression["nodes"]
    expected = list(xml.iter())
    key = xml.get("id")
    require(expression["mathFont"] == native and 0 < expression["scale"] <= 1 and
            expression["altText"] == xml.get("alttext"), f"{key} font, scale or alttext")
    require([node["role"] for node in nodes] == [tag(e) for e in expected], f"{key} incomplete tree")
    boxes = dict(zip(expected, nodes))
    rules = {r["command"]: r for r in expression["rules"]}
    by_command = {t["command"]: t for t in tokens}
    for i, element in enumerate(expected, 1):
        box = boxes[element]
        children = [boxes[child] for child in element]
        start, end = box["commandBegin"], box["commandEnd"]
        require(start < end and box["width"] > 0 and box["height"] > 0 and
                box["y"] - EPS <= box["baseline"] <= bottom(box) + EPS, f"{key} invalid geometry")
        require(all(c["parent"] == i and inside(c, box) for c in children), f"{key} operand outside box")
        if not children:
            item = by_command.pop(start)
            require(start + 1 == end and item["text"] == element.text and item["node"] and inside(item, box),
                    f"{key} token clipped or replaced")
        elif tag(element) == "msubsup":
            base, sub, sup = children
            require([c["operand"] for c in children] == ["base", "subscript", "superscript"] and
                    sub["baseline"] > base["baseline"] > sup["baseline"] and bottom(sup) < sub["y"] and
                    all(c["x"] >= right(base) - EPS and
                        by_command[c["commandBegin"]]["size"] < by_command[start]["size"] for c in (sub, sup)),
                    "Overlapping or mis-scaled scripts")
        elif tag(element) == "mfrac":
            num, den = children
            rule = rules.pop(start)
            require(inside(rule, box) and abs(cx(num) - cx(den)) < EPS and bottom(num) < rule["y"] and
                    bottom(rule) < den["y"] and rule["width"] + EPS >= max(num["width"], den["width"]),
                    f"{key} misplaced fraction")
        elif tag(element) in ("msqrt", "mroot"):
            sign, bar = by_command.pop(start), rules.pop(start + 1)
            base = children[0]
            # A fallback outline is measured again after scaling. Allow
            # subpixel rounding at its lower endpoint, never a lost row.
            edge = EPS if native else .5
            require(sign["text"] == "√" and not sign["node"] and inside(sign, box) and inside(bar, box) and
                    bar["x"] <= base["x"] + EPS and right(bar) >= right(base) - EPS and
                    bottom(bar) < base["y"] and bottom(sign) >= bottom(base) - edge, f"{key} radical detached")
            if tag(element) == "mroot":
                degree = children[1]
                require([c["operand"] for c in children] == ["radicand", "degree"] and
                        right(degree) <= base["x"] and cy(degree) < cy(base), "Misplaced cube root degree")
            else:
                left, matrix, right_fence = children
                require(right(left) <= matrix["x"] + EPS and right(matrix) <= right_fence["x"] + EPS and
                        right(bar) >= right(right_fence) - EPS and bottom(sign) >= bottom(matrix) - edge,
                        "Matrix or fence clipped")
                for fence in (left, right_fence):
                    require(fence["y"] <= matrix["y"] + edge and bottom(fence) >= bottom(matrix) - edge,
                            "Fence shorter than matrix")
        elif tag(element) == "mtable":
            require(len(children) == 6 and all(bottom(a) < b["y"] for a, b in zip(children, children[1:])),
                    "Missing or overlapping matrix rows")
            for row, row_element in enumerate(element, 1):
                require(len(row_element) == 2 and boxes[row_element]["row"] == row, "Matrix row numbering")
                for column, cell in enumerate(row_element, 1):
                    b = boxes[cell]
                    require((b["row"], b["column"]) == (row, column) and
                            abs(cx(b) - cx(boxes[element[0][column - 1]])) < EPS, "Misaligned matrix cell")
        else:
            require(all(right(a) <= b["x"] + EPS for a, b in zip(children, children[1:])),
                    f"{key} overlapping operands")
    require(not rules and not by_command, f"{key} stray commands")


def stretch_ink(image, tokens, rules, native, scale, top):
    """Check the actual ink through every full scanline of the tall signs."""
    pixel = read_png(image)

    def ink(x, y):
        r, g, b, a = pixel(x, y)
        return a and g > r + 12 and g > b

    for r in rules:
        xs = range(ceil(r["x"]), floor(right(r)))
        ys = range(floor(r["y"] - top), ceil(bottom(r) - top))
        require(xs and all(any(ink(x, y) for y in ys) for x in xs), "Unpainted segment of a rule")
    signs = {}
    for t in tokens:
        xs = range(floor(t["x"]), ceil(right(t)))
        ys = range(floor(t["y"] - top), ceil(bottom(t) - top))
        require(any(ink(x, y) for y in ys for x in xs), f"Unpainted token {t['text']!r}")
        if t["text"] not in ("√", "(", ")") or t["height"] < 4 * 34 * scale:
            continue
        glyphs = [g for run in t["runs"] for g in run["glyphs"]]
        if native:
            require(len(glyphs) > 2 and t["axis"] == "horizontal" and t["scaleX"] == 1 and
                    all(a[4] > b[4] for a, b in zip(glyphs, glyphs[1:])), "Expected assembled delimiter")
        else:
            require(len(glyphs) == 1 and t["axis"] == "math-stretch" and 0 < t["scaleX"] < 1 and
                    abs(t["size"] * t["scaleX"] - 34 * scale) < EPS, "Expected width-preserving fallback")
        require(abs(t["scaleX"] * sum(g[5] for g in glyphs) - t["width"]) < EPS, "Wrong delimiter advance")
        rows = range(ceil(t["y"] - top), floor(bottom(t) - top))
        previous = set()
        for y in rows:
            current = {x for x in xs if ink(x, y)}
            require(current and (not previous or any(abs(a - b) <= 1 for a in previous for b in current)),
                    f"Gap in {t['text']} at scanline {y}")
            previous = current
        signs[t["text"]] = dict(parts=len(glyphs), scanlines=len(rows), axis=t["axis"], scaleX=t["scaleX"],
                                width=t["width"], height=t["height"])
    require(set(signs) == {"√", "(", ")"}, "Missing tall sign")
    return signs


def stretch(exe, work, out, font, control=None):
    native = font == MATH
    height = 240 if control else 688
    name = ("short-" if control else "stretch-") + font.stem
    render, image = renderer(exe, work, STRETCH, 592, height, "--font", font)
    scene = render()
    pages = len(scene["pages"])
    require((pages > 1) == bool(control), f"{name} unexpected pagination")
    render("--page", str(pages), reference=scene)
    check_fragments(scene, 32)
    source = mapped(dict(scene, text=[t for t in scene["text"] if t["node"]]), STRETCH.read_bytes())
    xml = {e.get("id"): e for e in ET.parse(STRETCH).iter(MATHML + "math")}
    require([m["id"] for m in scene["math"]] == list(xml), "Missing math expressions")
    math_tokens, rules, roots = [], [], []
    for index, expression in enumerate(scene["math"]):
        root = expression["nodes"][0]
        page, column = slot(scene, root, 32)
        natural = control["expressions"][index]["nodes"][0] if control else root
        reduced = natural["height"] > height - 64
        require(reduced == (expression["scale"] < 1) == (bool(control) and expression["id"] == "tall"),
                f"{name} changed size despite room in a fresh column")
        if reduced:
            require(root["height"] >= (height - 64) * .99, f"{name} excessive reduction")
        else:
            require(all(abs(natural[k] - root[k]) < EPS for k in ("width", "height")),
                    f"{name} short page changed small expressions")
        if expression["id"] == "tall":
            require(page == pages - 1, "Missing final matrix page")
        require(not any(overlaps(root, other) for other in roots), "Expressions overlap")
        roots.append(root)
        start, end = root["commandBegin"], root["commandEnd"]
        tokens = [t for t in scene["text"] if start <= t["command"] < end]
        require(all(r["face"] == "font:0" for t in tokens for r in t["runs"]), "Unplanned fallback font")
        require(all(slot(scene, item, 32) == (page, column) and inside(item, root)
                    for item in tokens + expression["rules"]), "Ink bounds escaped formula")
        stretch_tree(expression, xml[expression["id"]], tokens, native)
        if page == pages - 1:
            math_tokens.extend(tokens)
            rules.extend(expression["rules"])
    scale = scene["math"][-1]["scale"]
    signs = stretch_ink(image, math_tokens, rules, native, scale, scene["pages"][-1]["top"])
    return dict(name=name, font=font.name, fontSHA256=fingerprint(font), mathFont=native, signs=signs,
                size=[592, height], pages=pages, flowResumes=scene["flowResumes"], scale=scale,
                cacheBytes=scene["cacheBytes"], rules=len(rules), expressions=scene["math"],
                image=save(image, out, name)), source


def missing_radical(exe, work, out):
    """The supplied subset covers the digits but lacks a radical sign."""
    source = STRETCH.with_name("radicals.xhtml")
    font = source.parents[1] / "experiments/fonts/FieldJP-Regular.otf"
    render, image = renderer(exe, work, source, 390, 640, "--font", font)
    scene = render()
    render("--page", "1", reference=scene)
    require(len(scene["math"]) == 3 and len(scene["pages"]) == 1, "Lost a fallback radical")
    require(all(t["node"] for t in scene["text"]), "Unexpected generated text")
    mapped(scene, source.read_bytes())
    pixel = read_png(image)
    for formula in scene["math"]:
        radical, operand = formula["nodes"][1:3]
        sign, = formula["paths"]
        bar = formula["rules"][0]
        require(inside(sign, radical) and inside(bar, radical) and
                abs(right(sign) - bar["x"]) < EPS and abs(sign["y"] - bar["y"]) < EPS and
                bottom(bar) < operand["y"] and abs(bottom(sign) - bottom(operand)) < EPS,
                "Detached vector root")
        for y in range(ceil(sign["y"]), floor(bottom(sign))):
            require(any(pixel(x, y)[0] < 180 for x in range(ceil(sign["x"]), ceil(right(sign)))),
                    "Missing ink in a vector root")
    return dict(font=font.name, fontSHA256=fingerprint(font), sourceSHA256=fingerprint(source),
                image=save(image, out, "radicals"), expressions=scene["math"])


def check(exe, work, out):
    digest = fingerprint(exe)
    book = publication(work)
    if out:
        (out / "pages").mkdir(parents=True, exist_ok=True)
        (out / book.name).write_bytes(book.read_bytes())
    cases, quotes, source = [], {}, None
    for profile in PROFILES:
        control = None
        for viewport in ((*WIDE, profile[2]), profile):
            case, nodes = field(exe, work, book, out, viewport, quotes, control)
            source = source or nodes
            require(nodes == source, "Field source changed during reflow")
            cases.append(case)
            control = case
    require(any(c["reduced"] for c in cases), "No constrained formula was exercised")
    variants, short = [], []
    for font in (MATH, FONT):
        variants.append(stretch(exe, work, out, font))
        short.append(stretch(exe, work, out, font, variants[-1][0]))
    require(all(nodes == variants[0][1] for _, nodes in variants + short),
            "Viewport or font change altered the stretch source")
    fallback = missing_radical(exe, work, out)
    require(fingerprint(exe) == digest, "Renderer changed during the test")
    report = dict(rendererSHA256=digest, bookSHA256=fingerprint(book), stretchSHA256=fingerprint(STRETCH),
                  layouts=len(cases), pages=sum(c["pages"] for c in cases), selections=len(cases), quotes=quotes,
                  flowResumes=sum(c["flowResumes"] for c in cases), reduced=sum(len(c["reduced"]) for c in cases),
                  formulas=sum(len(c["formulas"]) for c in cases), cases=cases,
                  stretch=[case for case, _ in variants], heightLimited=[case for case, _ in short],
                  missingRadical=fallback)
    if out:
        (out / "report.json").write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    print({k: v for k, v in report.items() if isinstance(v, int)})


if __name__ == "__main__":
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("--out", type=Path, help="Write the EPUB, PNGs and limits report here")
    args = parser.parse_args()
    with TemporaryDirectory() as directory:
        check(args.exe.resolve(), Path(directory), args.out)
