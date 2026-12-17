"""Run interleaved per-process typography benchmarks on macOS and Linux."""

import argparse
import json
from pathlib import Path
import platform
import signal
import sys
import tempfile

sys.dont_write_bytecode = True
from metrics import FONT, HEIGHT, ROOT, WIDTHS
from source_map import require

sys.path.insert(0, str(ROOT.parent / "benchmarks"))
from render import deadline, digest, measure, summarize

SOURCE = ROOT / "press.xhtml"
STRATEGIES = ("greedy", "optimized")


def sample(exe, tmp, width, strategy):
    preview, final, report = (tmp / name for name in ("first.png", "page.png", "scene.json"))
    wall, peak = measure(list(map(str, (exe, SOURCE, "--font", FONT, "--width", width,
                              "--height", HEIGHT, "--paragraph", strategy, "--preview", preview,
                              "--output", final, "--json", report))))
    scene = json.loads(report.read_text(encoding="utf-8"))
    require(scene["paragraphStrategy"] == strategy and scene["earlyPreview"], "No confirmed early page")
    require(not scene["missingGlyphs"] and not scene["warnings"], "Renderer diagnostics found")
    require(digest(preview) == digest(final), "First page moved while laying out the tail")
    stats = scene["paragraphStats"]
    require(not any(p["fallback"] for p in stats), "Unexpected paragraph fallback")
    times = scene["timingsMs"]
    return dict(firstPageMs=times["previewPaint"], firstLayoutMs=times["previewLayout"],
                frameMs=times["toFrame"], wallMs=wall, peakMiB=peak / 1048576,
                candidates=sum(p["candidates"] for p in stats), lines=sum(p["lines"] for p in stats))


def benchmark(exe, count, output):
    signal.signal(signal.SIGALRM, deadline)
    report = dict(system=platform.platform(), renderer=digest(exe), source=digest(SOURCE),
                  font=digest(FONT), samples=count, height=HEIGHT, measurements={}, summary={})
    with tempfile.TemporaryDirectory() as scratch:
        for width in WIDTHS:
            observations = report["measurements"][width] = {key: [] for key in STRATEGIES}
            for n in range(count + 1):
                for strategy in STRATEGIES[::1 if n % 2 else -1]:
                    record = sample(exe, Path(scratch), width, strategy)
                    if n:
                        observations[strategy].append(record)
            report["summary"][width] = {key: summarize(rows) for key, rows in observations.items()}
    require(digest(exe) == report["renderer"], "Renderer changed during timing")
    output.mkdir(exist_ok=True, parents=True)
    (output / "paragraph.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    lines = ["# Paragraph timing", "", report["system"], "",
             f"One warm-up and {count} measured fresh processes per case, alternating strategies.",
             "The renderer draws the first page twice to check stability. The first frame is timed",
             "before finishing the chapter. Peak RSS includes both paints and exporting files.",
             "The raw samples and executable, source and font digests are in [paragraph.json](paragraph.json).",
             "", "| Width | Strategy | First page P50 ms | First page P95 ms | Peak RSS P50 MiB | Candidates |",
             "|---:|---|---:|---:|---:|---:|"]
    for width, cases in report["summary"].items():
        for key, values in cases.items():
            t = values["firstPageMs"]
            lines.append(f"| {width} | {key} | {t['p50']:.2f} | {t['p95']:.2f} | "
                         f"{values['peakMiB']['p50']:.1f} | {values['candidates']['p50']:.0f} |")
    (output / "paragraph.md").write_text("\n".join(lines) + "\n", encoding="utf-8")
    print("\n".join(lines))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("renderer", type=Path)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--samples", type=int, default=20)
    args = parser.parse_args()
    if not 1 <= args.samples <= 1000:
        parser.error("Choose 1 to 1000 samples")
    benchmark(args.renderer.resolve(strict=True), args.samples, args.out)
