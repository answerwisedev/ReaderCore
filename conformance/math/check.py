"""Exercise the same annotated MathML source through pagination, reflow and cache replay."""

from argparse import ArgumentParser
from hashlib import sha256
import json
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
from xml.etree import ElementTree as ET
from zipfile import ZipFile

sys.dont_write_bytecode = True
from publication import NAME, SOURCE, build
from geometry import BODY, FORMULAS, inside, check_ink, check_layout, check_selection, require


PROFILES = ((320, 480, 1), (390, 640, 1), (568, 320, 1), (900, 560, 2))
FIELDS = ("text", "math", "pages", "anchors", "flowFragments", "columns", "sceneHeight")
QUOTES = {
    "chapter": "".join(BODY.itertext()).strip(),
    "inline": "".join(BODY.find("{*}p[@id='angle']").itertext()),
    "decimal": "×2.5=12.",
    "matrix": "".join(FORMULAS["matrix"].itertext()),
    "fraction": "10=2.5",
    "nested": "".join(FORMULAS["rms"].itertext()),
}


def publication(work):
    path = work / NAME
    data = build()
    require(data == build(), "Unstable publication bytes")
    path.write_bytes(data)
    with ZipFile(path) as z:
        require(z.testzip() is None, "Broken EPUB archive")
        opf = ET.fromstring(z.read("EPUB/package.opf"))
        item = opf.find("{*}manifest/{*}item[@id='field']")
        require(item.get("properties") == "mathml" and item.get("href") == SOURCE.name and
                opf.find("{*}spine/{*}itemref").get("idref") == "field", "MathML spine mismatch")
        content = ET.fromstring(z.read("EPUB/" + SOURCE.name))
        require(ET.tostring(content.find("{*}body")) == ET.tostring(BODY), "Changed source while packaging")
    return path


def run_layout(exe, book, work, out, saved, profile, size, strategy):
    width, height, count = profile
    name = f"{width}x{height}-{count}col-{size}-{strategy}"
    image, layout, preview = (work / n for n in ("page.png", "layout.json", "preview.png"))
    command = [exe, book, "--width", str(width), "--height", str(height), "--columns", str(count),
               "--column-gap", "24", "--column-fill", "balance", "--paragraph", strategy,
               "--json", layout, "--output", image]
    if size != 19:
        command += ["--mode", "reader", "--font-size", str(size)]

    def render(*flags, reference=None):
        for f in (image, layout, preview):
            f.unlink(missing_ok=True)
        result = subprocess.run([*command, *flags], cwd=work, capture_output=True, text=True, timeout=30)
        require(result.returncode == 0, (name, flags, result.stderr))
        scene = json.loads(layout.read_bytes())
        require(not scene["missingGlyphs"] and not scene["warnings"] and not scene["images"],
                (name, scene["warnings"], scene["missingGlyphs"]))
        if reference:
            for field in FIELDS:
                require(scene[field] == reference[field], f"{name} changed {field} on replay or selection")
        return scene

    scene = render("--resume", "--cache-replay", "--preview", preview)
    pages = len(scene["pages"])
    require(scene["layoutEngine"] == "flow" and scene["paragraphStrategy"] == strategy and
            scene["columns"]["count"] == count and scene["chapter"] == "EPUB/" + SOURCE.name, name)
    require(pages and all(not p["blank"] and not p["forced"] for p in scene["pages"]), "Clipped or blank page")
    require(scene["resumes"] == pages and scene["flowResumes"] == pages - 1 and
            (pages == 1 or scene["earlyPreview"] and scene["flowCheckpointBytes"]), "Incomplete resume")
    require(scene["cacheBytes"] and scene["previewCommands"] and preview.read_bytes() == image.read_bytes(),
            "Unstable preview")
    cached = image.read_bytes()
    formulas, sources = check_layout(scene, 20 if size == 19 else size, size)
    require(all(expr["scale"] == 1 for expr in formulas.values()), "Unexpected formula reduction")
    result = dict(name=name, width=width, height=height, columns=count, size=size, strategy=strategy,
                  pages=pages, flowResumes=scene["flowResumes"], cacheBytes=scene["cacheBytes"],
                  nodes=sum(len(m["nodes"]) for m in formulas.values()), inkGlyphs=0, inkRules=0,
                  formulas={}, images=[])
    for key, expr in formulas.items():
        root = expr["nodes"][0]
        top = scene["pages"][expr["page"] - 1]["top"]
        result["formulas"][key] = dict(page=expr["page"], column=expr["column"], x=root["x"],
                                       y=root["y"] - top, width=root["width"], height=root["height"],
                                       display=expr["display"], nodes=len(expr["nodes"]), rules=len(expr["rules"]))
    paint_pages = pages if strategy == "optimized" else 1
    for page in range(1, paint_pages + 1):
        direct = render("--page", str(page), reference=scene)
        require(direct["page"] == page, "Wrong page")
        if page == 1:
            require(cached == image.read_bytes(), "Cold first page differs from resumed page")
        if strategy == "optimized":
            glyphs, rules = check_ink(image, direct, formulas)
            result["inkGlyphs"] += glyphs
            result["inkRules"] += rules
            if out:
                file = f"pages/{name}-{page}.png"
                (out / file).write_bytes(image.read_bytes())
                result["images"].append(file)
    if strategy == "optimized":
        glyphs = sum(g[5] > 0 for m in formulas.values() for t in m["tokens"] for r in t["runs"] for g in r["glyphs"])
        require(result["inkGlyphs"] == glyphs and result["inkRules"] == 4, "Unpainted formula glyph or rule")
    for key, query in QUOTES.items():
        path = work / (key + ".bin")
        flags = ("--load-quote", path) if key in saved else ("--highlight", query, "--save-quote", path)
        selected = render(*flags, reference=scene)
        check_selection(selected, query, saved, key)
    return result, sources


def check_math_speech(exe, book, work):
    """Match spoken alternatives and page-local highlights to original MathML."""
    result = {}
    reference = None
    for mode in ('horizontal-tb', 'vertical-rl', 'vertical-lr'):
        layout, image = work / 'speech.json', work / 'speech.png'
        page, count = 1, 1
        seen = []
        while page <= count:
            subprocess.run([exe, book, '--writing-mode', mode, '--width', '460', '--height', '680',
                            '--reading-order', '--page', str(page), '--resume', '--cache-replay',
                            '--json', layout, '--output', image], check=True, timeout=30,
                           stdout=subprocess.DEVNULL)
            scene = json.loads(layout.read_text(encoding='utf-8'))
            count = len(scene['pages'])
            require(scene['writingMode'] == mode and scene['flowResumes'] == count - 1 and
                    scene['cacheBytes'] and not scene['missingGlyphs'] and not scene['warnings'], mode)
            order = scene['readingOrder']
            nodes = {n['node']: n for n in order['nodes'] if n['role'] == 'math'}
            speech = [s for s in order['speech'] if s['node'] in nodes]
            require([nodes[s['node']]['id'] for s in speech] == list(FORMULAS) ==
                    [m['id'] for m in scene['math']], (mode, 'formula order'))
            logical = [(s['text'], s['ranges']) for s in order['speech']]
            if reference is None:
                reference = logical
            require(reference == logical, (mode, page, 'changed reading order or source ranges'))
            viewport = scene['pages'][page - 1]
            for step, formula in zip(speech, scene['math']):
                key = formula['id']
                require(step['text'] == FORMULAS[key].get('alttext') and formula['mathFont'],
                        (mode, key, 'speech or math font'))
                root = formula['nodes'][0]
                require(step['ranges'][0]['start'] == root['start'] and
                        step['ranges'][-1]['end'] == root['end'], (mode, key, 'source'))
                local = dict(root, y=root['y'] - viewport['top'])
                visible = viewport['top'] <= root['y'] < viewport['bottom']
                require(bool(step['highlights']) == visible, (mode, page, key, 'wrong page'))
                if visible:
                    require(inside(local, dict(x=0, y=0, width=460, height=680)) and
                            all(inside(r, local) for r in step['highlights']), (mode, key, 'bounds'))
                    seen.append(key)
            page += 1
        require(seen == list(FORMULAS), (mode, 'missing or duplicated highlights', seen))
        result[mode] = dict(pages=count, formulas=seen)
    return result


def check(exe, work, out):
    digest = sha256(exe.read_bytes()).hexdigest()
    book = publication(work)
    if out:
        (out / "pages").mkdir(parents=True, exist_ok=True)
        (out / NAME).write_bytes(book.read_bytes())
    cases, quotes, source = [], {}, None
    for profile in PROFILES:
        for size in (19, 26):
            for strategy in ("greedy", "optimized"):
                try:
                    result, nodes = run_layout(exe, book, work, out, quotes, profile, size, strategy)
                    source = source or nodes
                    require(nodes == source, "UTF-8 source map changed")
                    if size == 26:
                        small = cases[-2]["formulas"]
                        require(all(f["height"] > small[key]["height"] and f["width"] > small[key]["width"]
                                    for key, f in result["formulas"].items()), "A formula did not scale with type")
                    cases.append(result)
                except Exception as error:
                    raise AssertionError((profile, size, strategy)) from error
    speech = check_math_speech(exe, book, work)
    require(sha256(exe.read_bytes()).hexdigest() == digest, "Renderer changed during test")
    report = dict(rendererSHA256=digest, bookSHA256=sha256(book.read_bytes()).hexdigest(), book=NAME,
                  speech=speech, layouts=len(cases), formulas=len(cases) * len(FORMULAS), quotes=quotes, cases=cases,
                  selections=len(cases) * len(quotes),
                  alternatives={k: m.get("alttext") for k, m in FORMULAS.items()})
    for key in ("pages", "flowResumes", "nodes", "inkGlyphs", "inkRules"):
        report[key] = sum(c[key] for c in cases)
    print({k: v for k, v in report.items() if isinstance(v, int)})
    if out:
        (out / "report.json").write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
        template = SOURCE.with_name("gallery.html").read_text(encoding="utf-8")
        data = json.dumps(report, ensure_ascii=False).replace("<", r"\u003c")
        (out / "index.html").write_text(template.replace("/*REPORT*/", data), encoding="utf-8")


if __name__ == "__main__":
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("--out", type=Path, help="Keep the EPUB, report, optimized pages and offline viewer")
    args = parser.parse_args()
    with TemporaryDirectory() as directory:
        check(args.exe.resolve(), Path(directory), args.out)
