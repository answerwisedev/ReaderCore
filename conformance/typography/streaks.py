"""Report multilingual word spacing and consecutive line-end hyphens as JSON.

Run python3 streaks.py /path/to/reader-render [--baseline /path/to/older-renderer].
Each maximal sequence of at least three hyphenated lines counts once in
runsAtLeast3. windowsOf3 also counts overlapping triples within long runs.
Sequences reset between paragraphs and widths, and continue across page edges.
"""

import argparse
from collections import defaultdict
from dataclasses import dataclass
import json
from pathlib import Path
import sys
import tempfile

sys.dont_write_bytecode = True
from build import ROOT, TAGS, source
from metrics import HEIGHT, MARGIN, WIDTHS, Measurements, generated, lines, render, word_gaps
from source_map import mapped, require


@dataclass
class Totals(Measurements):
    runs: int = 0
    triples: int = 0
    isolated: int = 0

    def merge(self, other):
        super().merge(other)
        self.runs += other.runs
        self.triples += other.triples
        self.isolated += other.isolated

    def report(self):
        return dict(super().report(), runsAtLeast3=self.runs, windowsOf3=self.triples,
                    isolatedNonFinalLines=self.isolated)


def measure(scene):
    mapping = mapped(scene, source("languages"))
    blocks = defaultdict(list)
    for row in lines(scene):
        ids = {item["node"] for item in row if item["node"]}
        if not any(mapping[node][0] in TAGS for node in ids):
            continue
        require(len(ids) == 1 and all(c["node"] for c in row[:-1]), "Invalid word or mark order")
        blocks[ids.pop()].append(row)

    result = {}
    for node, rows in blocks.items():
        key, raw = mapping[node]
        tag = TAGS[key]
        label = f"{tag} {scene['width']}px {scene['paragraphStrategy']}"
        require(tag not in result, f"Multiple nodes in {label}")
        stats = result[tag] = Totals(lines=len(rows))
        streak = 0
        for index, row in enumerate(rows):
            if generated(row, mapping):
                streak += 1
                stats.hyphens += 1
                stats.longest = max(stats.longest, streak)
                stats.runs += int(streak == 3)
                stats.triples += int(streak >= 3)
            else:
                streak = 0
            extents = [(c["originX"] + g[3], c["originX"] + g[3] + g[5])
                       for c in row for run in c["runs"] for g in run["glyphs"]]
            left, right = min(a for a, _ in extents), max(b for _, b in extents)
            require(left >= MARGIN - 1 / 64 and right <= scene["width"] - MARGIN + 1 / 64,
                    f"{label} line {index + 1} outside margins, {left}..{right}")
            gaps = list(word_gaps(row, raw))
            require(all(g > 0 for g in gaps), f"{label} overlapping words on line {index + 1}")
            # Exclude ragged paragraph-final lines from spacing statistics only.
            if index + 1 < len(rows):
                stats.isolated += int(not gaps)
                stats.gaps.extend(gaps)
    require(set(result) == set(TAGS.values()), "Missing language sample")
    return result


def benchmark(exe, directory):
    result = {}
    for strategy in ("greedy", "optimized"):
        overall = Totals()
        languages = defaultdict(Totals)
        widths = {}
        for width in WIDTHS:
            scene = render(exe.resolve(), ROOT / "languages.xhtml", directory / "page", width, strategy)
            samples = measure(scene)
            total = Totals()
            for tag, sample in samples.items():
                languages[tag].merge(sample)
                total.merge(sample)
            overall.merge(total)
            widths[str(width)] = {"aggregate": total.report(),
                                  "languages": {k: v.report() for k, v in samples.items()}}
        result[strategy] = {"aggregate": overall.report(),
                            "languages": {k: v.report() for k, v in languages.items()}, "widths": widths}
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("--baseline", type=Path, help="Compare both strategies with an earlier executable")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        report = {"widths": WIDTHS, "height": HEIGHT, "current": benchmark(args.exe, Path(tmp))}
        if args.baseline:
            report["baseline"] = benchmark(args.baseline, Path(tmp))
            delta = report["currentMinusBaseline"] = {}
            for strategy in report["current"]:
                now = report["current"][strategy]["aggregate"]
                old = report["baseline"][strategy]["aggregate"]
                delta[strategy] = {k: round(v - old[k], 6) for k, v in now.items()}
        print(json.dumps(report, indent=2, allow_nan=False))
