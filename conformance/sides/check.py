"""Check EPUB page progression without tying UI page numbers to source offsets."""

from argparse import ArgumentParser
from html import escape
import json
from pathlib import Path
import sys
import tempfile

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "experiments"))
from build import COAST, ROOT, STATION, build
from check import render, require

# Repeating a recto opening can require a blank. A request for a physical
# side must retain its meaning even when changing the binding.
BOOKS = (
    (COAST, "ltr", (("title", "recto"), ("first", "recto"), ("second", "verso"), ("closing", "right"))),
    (STATION, "rtl", (("title", "verso"), ("selection", "recto"), ("tide", "left"), ("letter", "verso"))),
)
SIZES = ((390, 580), (568, 320), (720, 960))


def edition(work, book, requests):
    name = book.spine[0]
    text = (ROOT / name).read_text(encoding="utf-8")
    for key, side in requests:
        tag = f'id="{key}"'
        require(text.count(tag) == 1, key)
        text = text.replace(tag, f'{tag} style="break-before:{side}"')
    path = work / book.name
    path.write_bytes(build(book, chapters={name: text.encode()}))
    return path


def opposite(side):
    return "right" if side == "left" else "left"


def verify(scene, requests, direction, first, size):
    pages = scene["pages"]
    height = size[1]
    require(not scene["warnings"] and scene["cacheBytes"], scene["warnings"])
    require((scene["progression"], scene["firstSide"]) == (direction, first), "Wrong EPUB progression")
    require(scene["resumes"] == len(pages) and scene["earlyPreview"], "Missing checkpoint or preview")
    require(not pages[-1]["blank"], "Spurious trailing blank")
    recto = "right" if direction == "ltr" else "left"
    physical = {"recto": recto, "verso": opposite(recto), "left": "left", "right": "right"}
    target = scene["openingSide"]
    consumed = 0
    slots = []
    for index, page in enumerate(pages):
        side = opposite(first) if index % 2 else first
        logical = "recto" if side == recto else "verso"
        require((page["side"], page["logicalSide"]) == (side, logical), "Wrong physical face")
        require(page["top"] == consumed and not page["forced"], "Skipped or clipped content")
        blank = target != "any" and side != physical[target]
        require(page["blank"] == blank, "Unnecessary or missing blank")
        if blank:
            require(page["bottom"] == consumed and page["nextPageSide"] == "any", "Blank advanced the source")
            continue
        slots.append((index + 1, target))
        target = page["nextPageSide"]
        consumed += height
        require(page["bottom"] == consumed, "Incomplete source page")
    require(target == "any" and consumed == scene["sceneHeight"], "Incomplete source")
    require(scene["flowResumes"] == len(slots) - 1, "A spacer entered the Flow checkpoints")
    anchors = {a["id"]: a for a in scene["anchors"]}
    openings = []
    for key, side in requests:
        slot = int(anchors[key]["y"] // height)
        sheet, rule = slots[slot]
        require(rule == side and pages[sheet - 1]["side"] == physical[side], (key, sheet, side))
        openings.append({"id": key, "rule": side, "page": sheet})
    require([rule for _, rule in slots if rule != "any"] == [s for _, s in requests],
            "Duplicated side on a continuation")
    return {"sourcePages": len(slots), "pages": len(pages), "openings": openings,
            "blanks": [i + 1 for i, p in enumerate(pages) if p["blank"]]}


def run(exe, work, out):
    cases = []
    for book, default, requests in BOOKS:
        path = edition(work, book, requests)
        if out:
            (out / path.name).write_bytes(path.read_bytes())
        for size in SIZES:
            for strategy in ("greedy", "optimized"):
                reference = None
                for direction in (default, "rtl" if default == "ltr" else "ltr"):
                    recto = "right" if direction == "ltr" else "left"
                    for first in (recto, opposite(recto)):
                        args = ["--paragraph", strategy]
                        if direction != default:
                            args.extend(["--progression", direction])
                        if first != recto:
                            args.extend(["--first-side", first])
                        preview = work / "preview.png"
                        scene = render(exe, path, 1, *size, *args, "--resume", "--cache-replay", "--preview", preview)
                        facts = verify(scene, requests, direction, first, size)
                        require(preview.read_bytes() == (work / "report.png").read_bytes(), "Wrong physical preview")
                        content = [scene[k] for k in ("text", "anchors", "links", "images")]
                        if reference is None:
                            reference = content
                        require(content == reference, "Changing binding changed the source geometry")
                        cases.append(dict(book=book.name, size=size, strategy=strategy, direction=direction,
                                          first=first, **facts))
                        if out and size == SIZES[0] and strategy == "optimized" and direction == default and first == recto:
                            capture(exe, path, out, size, direction, scene, facts)
    return cases


def capture(exe, path, out, size, direction, scene, facts):
    directory = out / path.stem
    directory.mkdir(exist_ok=True)
    total = facts["pages"]
    for n in (1, *range(2, total + 1, 2)):
        flags = () if n == 1 else ("--spread", direction)
        page = render(exe, path, 1, *size, "--paragraph", "optimized", "--page", str(n), *flags)
        require(page["pages"] == scene["pages"], "Spread changed the page map")
        expected = []
        for i in range(n - 1, min(total, 1 if n == 1 else n + 1)):
            face = scene["pages"][i]
            if not face["blank"]:
                expected.append((face["top"], size[0] if n != 1 and face["side"] == "right" else 0))
        frames = [(f["source"]["y"], f["destination"]["x"]) for f in page["fragments"]]
        require(frames == expected, "A spread mirrored or lost a page")
        (directory / f"{n}.png").write_bytes((path.parent / "report.png").read_bytes())


def gallery(out, cases):
    template = Path(__file__).with_name("gallery.html").read_text(encoding="utf-8")
    sections = []
    for book, default, requests in BOOKS:
        sample, = (c for c in cases if c["book"] == book.name and c["size"] == SIZES[0] and
                   c["strategy"] == "optimized" and c["direction"] == default and
                   c["first"] == ("right" if default == "ltr" else "left"))
        labels = {"title": "书名", "first": "北堤", "second": "南湾", "closing": "回到旅店",
                  "selection": "窓を開けると", "tide": "最後のページ", "letter": "電車に乗る前に"}
        rules = {"recto": "正面", "verso": "背面", "left": "左页", "right": "右页"}
        starts = {r["page"]: labels[r["id"]] + " · " + rules[r["rule"]] for r in sample["openings"]}

        def label(n):
            if n > sample["pages"]:
                return ""
            text = "空白页" if n in sample["blanks"] else starts.get(n, "续页")
            return f'<span><b>{n:02}</b> {escape(text)}</span>'

        title = escape(book.title)
        stem = Path(book.name).stem
        style = "横排 · 从左向右翻阅" if default == "ltr" else "竖排 · 从右向左翻阅"
        caption = f'{style}　/　{sample["sourcePages"]} 个内容页，{len(sample["blanks"])} 个空白页'
        figures = []
        for n in (1, *range(2, sample["pages"] + 1, 2)):
            left, right = ("", label(n)) if n == 1 else (label(n), label(n + 1))
            if default == "rtl":
                left, right = right, left
            width = sample["size"][0] * (1 if n == 1 else 2)
            src = f"{stem}/{n}.png"
            figures.append(f'<figure><div class="sheet"><a href="{src}">'
                           f'<img alt="{title}，从第 {n} 页开始" width="{width}" height="{sample["size"][1]}" '
                           f'src="{src}"></a></div><figcaption><div>{left}</div><div>{right}</div>'
                           '</figcaption></figure>')
        sections.append(f'<section id="{default}" class="{default}"><h2>{title}</h2><p>{caption}　'
                        f'<a href="{book.name}" download>下载 EPUB</a></p>'
                        f'<div class="spreads">{"".join(figures)}</div></section>')
    (out / "index.html").write_text(template.replace("<!--books-->", "".join(sections)), encoding="utf-8")


def main():
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("--out", type=Path)
    options = parser.parse_args()
    out = options.out
    if out:
        out.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as temp:
        cases = run(options.exe.resolve(), Path(temp), out)
    print(len(cases), "layouts,", sum(len(c["openings"]) for c in cases), "openings,",
          sum(len(c["blanks"]) for c in cases), "physical blanks")
    if out:
        (out / "report.json").write_text(json.dumps(cases, indent=2) + "\n", encoding="utf-8")
        gallery(out, cases)


if __name__ == "__main__":
    main()
