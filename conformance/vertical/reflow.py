"""Run the Japanese station EPUB with inline horizontal cells and paired ruby."""

import argparse
from hashlib import sha256
import json
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
from xml.etree import ElementTree as ET


sys.dont_write_bytecode = True
SUITES = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(SUITES / "experiments"), str(SUITES / "typography"), str(SUITES.parent / "examples/render")]
from check import ROOT, STATION, build, render, require
from source_map import mapped
from test_columns import check_fragments, slot
from test_vertical_combined import STYLES, check_cells, check_ink, check_partial, check_ruby


BOOK = "seaside-station-combined.epub"
GROUPS = ["2026", "4", "07", "12", "RC", "27"]
SIZES = ((320, 480), (390, 844), (568, 320), (768, 1024), (1024, 768))
INSET = 24  # The existing station chapter's publisher margin.


def variant(path):
    def base_text(data):
        body = ET.fromstring(data).find("{*}body")
        for rt in body.findall(".//{*}rt"):
            rt.text = ""
        return "".join(body.itertext())

    def mark(text, kind):
        return f'<span class="mark {kind}">{text}</span>'

    original = (ROOT / path).read_text(encoding="utf-8")
    changed = original.replace("</style>", STYLES + "  </style>", 1)
    replacements = (
        ("2026年4月", mark("2026", "four") + "年" + mark("4", "two") + "月"),
        ("07:12", mark("07", "two") + ":" + mark("12", "two")),
        ("RC-27", mark("RC", "all") + "-" + mark("27", "three")),
        ("<ruby>海辺<rt>うみべ</rt></ruby>", '<ruby class="over">海<rt>うみ</rt>辺<rt>べ</rt></ruby>'),
        ("<ruby>防波堤", '<ruby class="under">防波堤'),
    )
    for source, target in replacements:
        require(changed.count(source) == 1, f"Unexpected publisher markup {source}")
        changed = changed.replace(source, target)
    require(base_text(original) == base_text(changed), "Changed the original story")
    return changed.encode()


def inspect(scene, chapter, mode, count, strategy):
    require(scene["writingMode"] == mode and scene["paragraphStrategy"] == strategy, "Wrong mode")
    require(scene["progression"] == "rtl" and scene["columns"]["count"] == count, "Wrong page or column order")
    require(not scene["warnings"] and scene["cacheBytes"] and scene["previewCommands"], scene["warnings"])
    pages = len(scene["pages"])
    require(scene["resumes"] == pages and scene["pageResumes"] == pages - 1, "Incomplete restoration")
    require(pages == 1 or scene["earlyPreview"], "Lost early preview")
    require(all(not p["blank"] and not p["forced"] for p in scene["pages"]), "Blank or clipped sheet")
    require(all(f["vertical"] == (mode != "horizontal-tb") for f in scene["columnFragments"]), "Wrong track axis")
    mapped(scene, chapter)
    check_fragments(scene, INSET)
    check_ruby(scene, chapter)
    if mode != "horizontal-tb":
        sideways = "".join(t["text"] for t in scene["text"] if t["axis"] == "sideways")
        require("A" in sideways and "B" in sideways, "Ordinary Latin text should stay sideways")
    return check_cells(scene, GROUPS)


def run(exe, work, out):
    digest = sha256(exe.read_bytes()).hexdigest()
    chapters = [variant(path) for path in STATION.spine]
    notice = ET.fromstring(chapters[0]).find(".//{*}p[@id='numbers']")
    timetable = "".join(notice.itertext())
    book = work / BOOK
    data = build(STATION, chapters=dict(zip(STATION.spine, chapters)))
    book.write_bytes(data)
    if out:
        out.mkdir(parents=True, exist_ok=True)
        (out / BOOK).write_bytes(data)
    saved, runs = {}, []
    preview, image = work / "preview.png", work / "report.png"
    for w, h in SIZES:
        for mode in ("vertical-rl", "vertical-lr", "horizontal-tb"):
            spine = 2 if mode == "horizontal-tb" else 1
            writing = "vertical-lr" if mode == "vertical-lr" else "auto"
            for count in (1, 2):
                for strategy in ("greedy", "optimized"):
                    case = f"{w}x{h}/{mode}/{count}/{strategy}"
                    args = (exe, book, spine, w, h, "--writing-mode", writing, "--paragraph", strategy,
                            "--columns", str(count), "--column-gap", "20", "--column-fill", "balance")
                    try:
                        preview.unlink(missing_ok=True)
                        scene = render(*args, "--resume", "--cache-replay", "--preview", preview)
                        require(preview.read_bytes() == image.read_bytes(), "Changed first page")
                        cells = inspect(scene, chapters[spine - 1], mode, count, strategy)
                        measured = 0
                        targets = sorted({slot(scene, t, INSET)[0] + 1 for t in cells})
                        # Exercise page-local raster transforms on real body text.
                        # Both strategies are covered by the geometry checks above.
                        if strategy == "optimized":
                            for page in targets:
                                painted = render(*args, "--page", str(page))
                                require(scene["text"] == painted["text"], "Cold render changed text")
                                measured += check_ink(image, painted)
                                if out and (w, h) in ((390, 844), (768, 1024)):
                                    name = f"{w}x{h}-{mode}-{count}col-page-{page}.png"
                                    (out / name).write_bytes(image.read_bytes())
                            require(measured == len(cells), "Not all marked cells were painted")
                        for key, query in (("timetable", timetable), ("digits", "02")):
                            quote = work / (key + ".bin")
                            flags = ("--load-quote", quote) if key in saved else ("--highlight", query, "--save-quote", quote)
                            selected = render(*args, *flags)
                            match = selected["selection"]
                            require(match["text"] == query and saved.setdefault(key, match) == match,
                                    "Source endpoints changed")
                            require(scene["text"] == selected["text"] and selected["highlights"], "Selection changed layout")
                            if key == "digits" and cells:
                                check_partial(selected)
                            if key == "timetable":
                                positions = sorted({slot(scene, box, INSET) for box in selected["highlights"]})
                                for t in cells:
                                    x, y = t["x"] + t["width"] / 2, t["y"] + t["height"] / 2
                                    require(any(b["x"] <= x <= b["x"] + b["width"] and
                                                b["y"] <= y <= b["y"] + b["height"] for b in selected["highlights"]),
                                            "The mixed timetable quote missed a digit group")
                    except Exception as error:
                        raise AssertionError(case) from error
                    runs.append(dict(case=case, pages=len(scene["pages"]), pageResumes=scene["pageResumes"],
                                     combined=len(cells), inkChecks=measured, selectionSlots=positions, cellPages=targets))
    require(digest == sha256(exe.read_bytes()).hexdigest(), "Renderer changed during measurement")
    return dict(rendererSHA256=digest, bookSHA256=sha256(data).hexdigest(), cases=len(runs),
                pages=sum(r["pages"] for r in runs), pageResumes=sum(r["pageResumes"] for r in runs),
                combined=sum(r["combined"] for r in runs), inkChecks=sum(r["inkChecks"] for r in runs),
                crossColumns=sum(len({col for _, col in r["selectionSlots"]}) > 1 for r in runs),
                crossPages=sum(len({page for page, _ in r["selectionSlots"]}) > 1 for r in runs),
                selections=saved, runs=runs)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("--out", type=Path, help="Keep the EPUB, measurement report and sample pages")
    args = parser.parse_args()
    with TemporaryDirectory() as tmp:
        result = run(args.exe.resolve(), Path(tmp), args.out)
    print({k: v for k, v in result.items() if k not in {"runs", "selections"}})
    if args.out:
        (args.out / "report.json").write_text(json.dumps(result, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
