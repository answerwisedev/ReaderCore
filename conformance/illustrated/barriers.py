"""Probe which following blocks can pass a pending figure in The Lantern Walk."""

import argparse
from hashlib import sha256
import json
from pathlib import Path
from shutil import copytree
import sys
import tempfile

sys.dont_write_bytecode = True
from check import STRATEGIES, run
from geometry import EPS, Layout, bottom, require
from publication import source


SIZES = ((480, 520), (480, 560))
CASES = {
    "paragraph": "",
    "clear-opposite": '#survey {clear:right}',
    "right": '#pool {float:right; margin:0 0 12px 18px} #survey {clear:left}',
    "pair": '#insert {float:right; width:88px; height:66px; margin:0 0 12px 16px}',
    "clear-side": '#survey {clear:left}',
    "clear-both": '#survey {clear:both}',
    "force": '#survey {break-before:page}',
    "force-after": '#survey {break-after:page}',
    "block": '#pool {float:none}',
    "image": '#insert {display:block; width:72px; height:48px}',
    "table": '#insert {width:100%; border-spacing:0}',
    "lead-clear": '#survey {clear:both}',
}
INSERTS = {
    "pair": '<img id="insert" src="assets/keys.svg" alt="A pair of keys."/>',
    "image": '<img id="insert" src="assets/wind.svg" alt="Wind marker."/>',
    "table": '<table id="insert"><tbody><tr><td>Tide</td><td>Low</td></tr></tbody></table>',
    "lead-clear": '<p id="insert">We waited for the last of the water to drain away.</p>',
}


def variant(original, name):
    doc = original.replace("</style>", CASES[name] + "\n  </style>", 1)
    marker = '<p id="survey">'
    return doc.replace(marker, INSERTS.get(name, "") + "\n" + marker, 1)


def verify(exe, path, mode, size, name):
    scene = run(exe, path, "logbook", mode, size, path.parent / "probe", "--resume", "--cache-replay")
    layout = Layout("logbook", scene, html=path.read_bytes())
    layout.check_content(allow_image_pages=True)
    area = layout.caption("pool", "caption", layout.images[0])
    survey = layout.anchors["survey"]
    require(layout.page(area) == 1 and layout.page(layout.anchors["approach"]) == 0,
            "Fixture no longer pushes the leading figure to the following page")
    if name in ("paragraph", "clear-opposite", "right", "pair"):
        require(layout.page(survey) == 0, "An unrelated clearance stopped body progress")
        layout.wrap("survey", area, "right" if name == "right" else "left", 18)
        if name == "pair":
            second = layout.anchors["insert"]
            require(layout.page(second) == layout.page(area) and abs(second["y"] - area["y"]) < EPS,
                    "A later, smaller float overtook the queued figure")
            layout.wrap("survey", second, "right", 16)
    else:
        require(layout.page(survey) >= layout.page(area), "Paragraph passed a page or clearance barrier")
        if name in ("clear-side", "clear-both", "lead-clear", "block"):
            require(survey["y"] >= bottom(area) + 12 - EPS, "Cleared text intrudes into the figure's margin")
        if name == "force":
            # A float held over from the preceding page may appear beside
            # the first body line after the forced page boundary.
            require(layout.page(survey) > layout.page(layout.anchors["approach"]) and
                    abs(survey["y"] - layout.starts[layout.page(survey)] - layout.vertical) < EPS,
                    "Forced break did not start the paragraph at the top of a new page")
        if name == "force-after":
            require(layout.page(layout.anchors["return"]) > layout.page(layout.blocks["survey"][-1]),
                    "Forced page break after the paragraph was lost")
        if name in INSERTS:
            inserted = layout.anchors["insert"]
            if name == "lead-clear":
                require(layout.page(inserted) == 0, "Earlier eligible paragraph was also deferred")
            else:
                require(layout.page(inserted) >= layout.page(area) and bottom(inserted) <= survey["y"] + EPS,
                        f"{name} or the following paragraph crossed the barrier")
    return {"case": name, "size": size, "mode": mode, "figurePage": layout.page(area) + 1,
            "surveyPage": layout.page(survey) + 1, "pages": len(layout.pages), "pageResumes": scene["pageResumes"]}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("--out", type=Path, help="Keep each case's page and checkpoint counts as JSON")
    args = parser.parse_args()
    exe = args.exe.resolve()
    runs = []
    with tempfile.TemporaryDirectory() as temp:
        path = Path(temp) / "variant.xhtml"
        original = source("logbook")
        copytree(original.parent / "assets", path.parent / "assets")
        for name in CASES:
            path.write_text(variant(original.read_text(encoding="utf-8"), name), encoding="utf-8")
            for size in SIZES:
                for mode in STRATEGIES:
                    try:
                        runs.append(verify(exe, path, mode, size, name))
                    except Exception as exc:
                        raise AssertionError(f"{name} {size} {mode} failed, {exc}") from exc
    result = {"rendererSHA256": sha256(exe.read_bytes()).hexdigest(), "cases": len(runs),
              "pages": sum(r["pages"] for r in runs), "pageResumes": sum(r["pageResumes"] for r in runs)}
    print(result)
    if args.out:
        args.out.parent.mkdir(exist_ok=True, parents=True)
        args.out.write_text(json.dumps({**result, "runs": runs}, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
