"""Exercise arbitrary page shapes without expecting a fixed line or page count."""

import argparse
from hashlib import sha256
import json
from pathlib import Path
import sys
import tempfile

sys.dont_write_bytecode = True
from check import STRATEGIES, run
from geometry import Layout, intersects, require
from publication import CHAPTERS, source


SIZES = ((282, 325), (360, 420), (340, 560), (400, 240), (640, 400),
         (380, 310), (768, 545), (225, 650), (800, 800))


def verify(exe, work, key, size, mode):
    scene = run(exe, source(key), key, mode, size, work / "page", "--resume", "--cache-replay")
    layout = Layout(key, scene)
    # A short page can be occupied entirely by media. Require real content on
    # every page and keep the stronger text-only check for the standard sizes.
    layout.check_content(allow_image_pages=True)
    require(scene["resumes"] == len(layout.pages) and scene["cacheBytes"] > 0,
            "Missing page restoration or cache replay")
    leads = 0
    following = dict(zip(layout.body, list(layout.body)[1:]))
    for figure in layout.body.findall(".//{*}figure"):
        name = figure.get("id")
        area = layout.anchors[name]
        images = [image for image in layout.images if intersects(area, image)]
        require(len(images) == 1 and Path(images[0]["src"]).name == Path(figure.find("{*}img").get("src")).name,
                f"Missing or incorrect image inside #{name}")
        caption = figure.find("{*}figcaption")
        if caption is not None:
            layout.caption(name, caption.get("id"), images[0])
        paragraph = following.get(figure)
        if paragraph is None or not paragraph.tag.endswith("}p") or not paragraph.get("id"):
            continue
        lead = layout.blocks[paragraph.get("id")][0]
        if layout.page(lead) < layout.page(area):
            leads += 1
            require(layout.page(lead) + 1 == layout.page(area),
                    "A deferred figure skipped the following page")
    return {"chapter": key, "width": size[0], "height": size[1], "strategy": mode,
            "pages": len(layout.pages), "flowResumes": scene["flowResumes"], "deferredFigures": leads}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("--out", type=Path, help="Write a per-chapter JSON report")
    args = parser.parse_args()
    exe = args.exe.resolve()
    runs = []
    with tempfile.TemporaryDirectory() as tmp:
        for size in SIZES:
            for mode in STRATEGIES:
                for key in CHAPTERS:
                    try:
                        runs.append(verify(exe, Path(tmp), key, size, mode))
                    except Exception as exc:
                        raise RuntimeError(f"{key} {mode} at {size[0]} × {size[1]}") from exc
    result = {"rendererSHA256": sha256(exe.read_bytes()).hexdigest(), "cases": len(runs),
              "pages": sum(r["pages"] for r in runs), "flowResumes": sum(r["flowResumes"] for r in runs),
              "deferredFigures": sum(r["deferredFigures"] for r in runs)}
    print(result)
    if args.out:
        args.out.parent.mkdir(exist_ok=True, parents=True)
        args.out.write_text(json.dumps({**result, "runs": runs}, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
