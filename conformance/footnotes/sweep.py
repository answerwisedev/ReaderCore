"""Stress paginated Field Cards across seeded widths and nearby page boundaries."""

import argparse
from hashlib import sha256
import json
from pathlib import Path
from random import Random
import sys
import tempfile
from xml.etree import ElementTree as ET

sys.dont_write_bytecode = True
from check import MODES, render
from geometry import Layout, original, require
from publication import CHAPTERS, NAME, build


SEED = 20261215
HEIGHTS = (270, 305, 332, 364, 400, 415, 448, 480, 522, 544, 560, 620)


def sweep(exe, directory):
    book = directory / NAME
    book.write_bytes(build())
    digest = sha256(exe.read_bytes()).hexdigest()
    random = Random(SEED)
    sizes = [(random.randrange(320, 761), random.randrange(276, 731)) for _ in range(24)]
    sizes.extend((480, h) for h in HEIGHTS)
    runs, selections = [], {}
    for key, source in CHAPTERS.items():
        quote = directory / (key + ".quote")
        query = original(ET.fromstring(source.read_bytes()).find("{*}body"))
        for mode in MODES:
            for size in sizes:
                flags = ("--load-quote", quote) if quote.exists() else ("--highlight", query, "--save-quote", quote)
                try:
                    scene = render(exe, book, key, size, mode, directory / "page.png",
                                   directory / "scene.json", "--resume", "--cache-replay", *flags)
                    layout = Layout(key, scene)
                    stats = layout.check()
                    value = layout.whole_chapter(scene)
                    require(selections.setdefault(key, value) == value, "Reflow moved the chapter range")
                except Exception as exc:
                    raise AssertionError(f"{key} {size} {mode} failed, {exc}") from exc
                refs = [item["page"] for item in stats["links"] if item["footnote"]]
                runs.append({"chapter": key, "size": size, "strategy": mode,
                             "pages": stats["pages"], "pageResumes": stats["pageResumes"],
                             "citationPages": refs, "notePages": stats["notePages"]})
    require(sha256(exe.read_bytes()).hexdigest() == digest, "Renderer changed during sweep")
    return {
        "bookSHA256": sha256(book.read_bytes()).hexdigest(),
        "rendererSHA256": digest,
        "seed": SEED, "randomSizes": 24, "heightsAt480": HEIGHTS, "sizes": len(sizes),
        "spines": list(CHAPTERS), "chapterSelections": selections,
        "cases": len(runs), "pages": sum(r["pages"] for r in runs),
        "pageResumes": sum(r["pageResumes"] for r in runs),
        "noteFragments": sum(len(pages) for r in runs for pages in r["notePages"].values()),
        "runs": runs,
    }


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("--out", type=Path, help="Store per-layout parameters and results as JSON")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as temp:
        report = sweep(args.exe.resolve(), Path(temp))
    print({k: report[k] for k in ("sizes", "cases", "pages", "pageResumes", "noteFragments")})
    if args.out:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
