#!/usr/bin/env python3
"""Seeded, bounded reflow and resume checks for the common HTML/CSS subset."""
import argparse
import json
from pathlib import Path
import random
import subprocess
import sys
from tempfile import TemporaryDirectory

sys.dont_write_bytecode = True
from baseline import FONT, write_case


def generate(seed):
    rng = random.Random(seed)
    parts, text = [], []
    for index in range(rng.randint(12, 28)):
        name = rng.choice(("section", "div", "article"))
        inline = rng.choice(("em", "span", "strong"))
        word = f"Line{index}"
        tail = " text" * rng.randrange(1, 6)
        rule = rng.choice(("break-inside:avoid", "break-before:page", "text-indent:8px", ""))
        pad, margin = rng.randrange(8), rng.randrange(10)
        parts.append(f'<{name} style="padding:{pad}px"><p style="margin:{margin}px;{rule}">'
                     f'<{inline}>{word}</{inline}>{tail}</p></{name}>')
        text.append(word + tail.replace(" ", ""))
    return "".join(parts), "".join(text), rng.randint(160, 360), rng.randint(120, 280)


def exercise(exe, seed, folder, strategy):
    body, expected, width, height = generate(seed)
    src, png, report = folder / "input.xhtml", folder / "out.png", folder / "scene.json"
    write_case(src, body)
    report.unlink(missing_ok=True)
    cmd = [exe, src, "--width", str(width), "--height", str(height), "--font", FONT,
           "--resume", "--cache-replay", "--output", png, "--json", report]
    cmd += ["--paragraph", strategy]
    subprocess.run(cmd, check=True, timeout=15, stdout=subprocess.DEVNULL)
    scene = json.loads(report.read_bytes())
    pages = scene["pages"]
    assert pages and scene["resumes"] == len(pages) and scene["cacheBytes"]
    assert scene["pageResumes"] == len(pages) - 1
    assert all(not p["blank"] and p["bottom"] > p["top"] for p in pages)
    assert all(a["bottom"] < b["bottom"] for a, b in zip(pages, pages[1:]))
    # Single-column normal flow. Keep duplicate commands to catch replay errors.
    actual = "".join("".join(run["text"] for run in scene["text"]).split())
    assert actual == expected
    return len(pages)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("--seed", type=int, default=0)
    parser.add_argument("--count", type=int, default=16)
    args = parser.parse_args()
    if args.count < 1 or not __debug__:
        parser.error("Use assertions and a positive number of seeds")
    with TemporaryDirectory() as tmp:
        for strategy in ("greedy", "optimized"):
            pages = 0
            for seed in range(args.seed, args.seed + args.count):
                try:
                    pages += exercise(args.exe, seed, Path(tmp), strategy)
                except Exception as exc:
                    raise RuntimeError(f"{strategy}: reproduce with --seed {seed} --count 1") from exc
            print(f"{strategy}: {args.count} inputs, {pages} pages")


if __name__ == "__main__":
    main()
