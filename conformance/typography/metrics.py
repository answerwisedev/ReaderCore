"""Read real word gaps and discretionary marks from reader-render's scene report."""

import argparse
from collections import defaultdict
from dataclasses import dataclass, field
from itertools import groupby
import json
import math
from pathlib import Path
import statistics
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
from build import ROOT, FONT, source
from source_map import MARKS, mapped, require


WIDTHS = (320, 360, 480, 640)
HEIGHT = 540
MARGIN = 24  # body margin in the publisher stylesheet


def render(exe, input_path, output, width, strategy, *extra, height=HEIGHT):
    options = [] if strategy == "rich" else ["--writing-mode", "horizontal-tb", "--paragraph", strategy]
    if input_path.suffix != ".epub":
        options.extend(("--font", str(FONT)))
    report = output.with_suffix(".json")
    args = [str(exe), str(input_path), "--width", str(width), "--height", str(height),
            "--json", str(report), "--output", str(output.with_suffix(".png")), *options, *extra]
    result = subprocess.run(args, capture_output=True, text=True, timeout=30)
    require(result.returncode == 0, f"{args}\n{result.stderr}")
    scene = json.loads(report.read_text(encoding="utf-8"))
    require(scene["text"] and not scene["missingGlyphs"] and not scene["warnings"],
            f"{input_path.name} [{width}, {strategy}] warnings or missing glyphs {scene['warnings']}")
    if strategy != "rich":
        require(scene["layoutEngine"] == "flow" and scene["paragraphStrategy"] == strategy,
                f"Wrong layout strategy for {args}")
    return scene


def lines(scene):
    # This corpus is LTR with a common baseline within each line.
    def baseline(c):
        return round(c["baseline"], 2)
    commands = sorted(scene["text"], key=lambda c: (baseline(c), c["originX"]))
    for _, row in groupby(commands, baseline):
        yield [item for item in row if item["text"].strip()]


def generated(row, mapping):
    last = row[-1]
    if not last["text"].endswith(MARKS):
        return False
    if not last["node"]:
        return True
    raw = mapping[last["node"]][1]
    return not raw[last["begin"]:last["end"]].decode().endswith(MARKS)


def word_gaps(row, raw):
    """Distance between adjacent word advances, including justification, in em."""
    # Ignore space glyphs. Some hosts add spacing to subsequent origins
    # instead of expanding the advance of the space character itself.
    prev_end, right = 0, None
    for item in row:
        if not item["node"]:
            continue
        for run in item["runs"]:
            for _, a, b, x, _, advance, _ in run["glyphs"]:
                if a == b or raw[a:b].decode().isspace():
                    continue
                left = item["originX"] + x
                if right is not None and raw[prev_end:a].decode().isspace():
                    yield (left - right) / item["size"]
                right = left + advance
                prev_end = b


@dataclass
class Measurements:
    lines: int = 0
    hyphens: int = 0
    longest: int = 0
    overflow: int = 0
    overrun: float = 0
    gaps: list = field(default_factory=list)

    def merge(self, other):
        self.lines += other.lines
        self.hyphens += other.hyphens
        self.longest = max(self.longest, other.longest)
        self.overflow += other.overflow
        self.overrun = max(self.overrun, other.overrun)
        self.gaps.extend(other.gaps)

    def report(self):
        gaps = sorted(self.gaps)
        require(gaps, "No word spaces")
        return {"lines": self.lines, "hyphens": self.hyphens, "consecutiveHyphens": self.longest,
                "overflowLines": self.overflow, "maxOverflowPx": round(self.overrun, 4),
                "wordGaps": len(gaps), "overlapGaps": sum(gap <= 0 for gap in gaps),
                "minEm": round(gaps[0], 6), "meanEm": round(statistics.mean(gaps), 6),
                "stddevEm": round(statistics.pstdev(gaps), 6),
                "p95Em": round(gaps[math.ceil(.95 * len(gaps)) - 1], 6),
                "maxEm": round(gaps[-1], 6)}


def measure(scene):
    """English story only. Every paragraph is a single text node."""
    mapping = mapped(scene, source("press"))
    paragraphs = defaultdict(list)
    for row in lines(scene):
        ids = {c["node"] for c in row if c["node"]}
        require(len(ids) == 1, f"Unexpected line nodes {ids}")
        paragraphs[ids.pop()].append(row)
    result = Measurements()
    for node, rows in paragraphs.items():
        key, raw = mapping[node]
        if key == "title":
            continue
        streak = 0
        for row in rows:
            if generated(row, mapping):
                streak += 1
                result.hyphens += 1
                result.longest = max(result.longest, streak)
            else:
                streak = 0
            result.lines += 1
            extents = [(item["originX"] + g[3], item["originX"] + g[3] + g[5])
                       for item in row for run in item["runs"] for g in run["glyphs"]]
            left = min(a for a, _ in extents)
            right = max(b for _, b in extents)
            excess = max(0, MARGIN - left, right + MARGIN - scene["width"])
            if excess > 1 / 64:  # one HarfBuzz subpixel
                result.overflow += 1
                result.overrun = max(result.overrun, excess)
        for row in rows[:-1]:
            result.gaps.extend(word_gaps(row, raw))
    return result


def benchmark(exe, directory, strategies):
    results = {}
    for strategy in strategies:
        total = Measurements()
        reports = results[strategy] = {}
        for width in WIDTHS:
            output = directory / f"press-{strategy}-{width}"
            scene = render(exe, ROOT / "press.xhtml", output, width, strategy)
            sample = measure(scene)
            total.merge(sample)
            reports[str(width)] = sample.report()
        reports["aggregate"] = total.report()
    return results


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("--out", type=Path, help="Keep first-page PNGs, scene JSON and metrics")
    parser.add_argument("--rich", action="store_true", help="Measure only the rich HTML engine")
    args = parser.parse_args()
    modes = ["rich"] if args.rich else ["rich", "greedy", "optimized"]
    with tempfile.TemporaryDirectory() as tmp:
        directory = args.out or Path(tmp)
        directory.mkdir(parents=True, exist_ok=True)
        data = json.dumps(benchmark(args.exe.resolve(), directory, modes), indent=2)
        print(data)
        if args.out:
            (directory / "metrics.json").write_text(data + "\n", encoding="utf-8")
