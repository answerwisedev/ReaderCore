"""Sweep the ledger across reproducible viewport sizes and several near-row page edges."""

import argparse
from hashlib import sha256
import json
from pathlib import Path
from random import Random
import sys
import tempfile

sys.dont_write_bytecode = True
from check import MODES, render
from geometry import Layout, require
from publication import NAME, build


SEED = 20261215
EDGES = (285, 308, 340, 360, 376, 392, 426, 432, 448, 460, 480, 510, 530, 560)


def sweep(exe, directory):
    book = directory / NAME
    book.write_bytes(build())
    digest = sha256(exe.read_bytes()).hexdigest()
    random = Random(SEED)
    sizes = [(random.randrange(320, 760), random.randrange(275, 690)) for _ in range(60)]
    sizes.extend((480, height) for height in EDGES)
    runs = []
    for mode in MODES:
        for size in sizes:
            try:
                scene = render(exe, book, "watch", size, mode, directory / "page.png",
                               directory / "scene.json", "--resume", "--cache-replay")
                stats = Layout("watch", scene).check()
            except Exception as exc:
                raise AssertionError(f"watch {size} {mode} failed, {exc}") from exc
            # Whole-table highlight / quote replay is exercised separately in check.py.
            del stats["copyBytes"]
            runs.append(dict(size=size, strategy=mode, **stats))
    require(sha256(exe.read_bytes()).hexdigest() == digest, "Executable changed during sweep")
    return {
        "bookSHA256": sha256(book.read_bytes()).hexdigest(),
        "rendererSHA256": digest,
        "arguments": [NAME, "--paragraph", "{strategy}", "--width", "{width}", "--height", "{height}",
                      "--json", "scene.json", "--output", "page.png", "--spine", "1", "--resume", "--cache-replay"],
        "seed": SEED, "randomSizes": 60, "edgeHeightsAt480": EDGES, "sizes": len(sizes),
        "cases": len(runs), "pages": sum(r["pages"] for r in runs),
        "flowResumes": sum(r["flowResumes"] for r in runs),
        "repeatedHeaders": sum(len(r["headerPages"]) for r in runs),
        "runs": runs,
    }


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("--out", type=Path, help="Write the full parameter list and page counts as JSON")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as temp:
        report = sweep(args.exe.resolve(), Path(temp))
    print({k: report[k] for k in ("sizes", "cases", "pages", "flowResumes", "repeatedHeaders")})
    if args.out:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
