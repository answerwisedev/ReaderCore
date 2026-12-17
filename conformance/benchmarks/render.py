#!/usr/bin/env python3
"""Measure the reference renderer on chapters sharing the same first viewport."""

import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import platform
import signal
import statistics
import sys
import tempfile
import time


FONT = Path(__file__).resolve().parents[1] / "fonts/SourceSerif4-Regular.otf"
PROFILES = {"narrow": (390, 844, 18), "wide": (960, 720, 18), "large": (390, 844, 26)}
MODES = ("full", "preview", "replay")


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def chapter(path, size, count):
    paragraphs = [
        "Along the northern shore, the tide started to fall. The last boat pulled in "
        f"through a narrow passage between two banks of reeds. Log entry {i:05d}."
        for i in range(1, count + 1)
    ]
    header = ('<html xmlns="http://www.w3.org/1999/xhtml" lang="en"><head><style>'
              f'body {{font-size:{size}px;line-height:1.5;margin:24px}} p {{margin:0 0 12px}}'
              '</style></head><body>')
    path.write_bytes((header + "".join(f"<p>{p}</p>" for p in paragraphs) + "</body></html>").encode())
    return "".join("".join(paragraphs).split())


def deadline(signum, frame):
    raise TimeoutError("reader-render exceeded the 30 second per-run limit")


def measure(args):
    # wait4 returns only this renderer's high-water mark. RUSAGE_CHILDREN
    # would carry over the largest previous process into shorter cases.
    start = time.perf_counter()
    child = os.posix_spawn(args[0], args, os.environ,
                           file_actions=[(os.POSIX_SPAWN_OPEN, 1, os.devnull, os.O_WRONLY, 0)])
    signal.alarm(30)
    try:
        _, status, usage = os.wait4(child, 0)
    except BaseException:
        os.kill(child, signal.SIGKILL)
        os.wait4(child, 0)
        raise
    finally:
        signal.alarm(0)
    wall_ms = (time.perf_counter() - start) * 1000
    if status:
        raise RuntimeError(f"reader-render exited with {os.waitstatus_to_exitcode(status)}")
    peak = usage.ru_maxrss * (1 if sys.platform == "darwin" else 1024)
    if peak <= 0:
        raise RuntimeError("OS did not report a child peak RSS")
    return wall_ms, peak


def preview_times(scene):
    timings = scene["timingsMs"]
    milestones = scene["milestonesMs"]
    previous = timings["open"]
    for stage, timestamp in milestones:
        if not previous <= timestamp <= timings["toFrame"]:
            raise ValueError(f"Out-of-order milestone {stage}")
        previous = timestamp
    if not timings["open"] <= timings["previewLayout"] <= timings["previewPaint"] <= timings["toFrame"]:
        raise ValueError("Inconsistent preview timestamps")

    # A deferred preview can arrive after LayoutComplete. Keep the raw
    # sequence and group only checkpoints shared by both execution paths.
    stages = dict(milestones)
    row = {"milestonesMs": milestones, "earlyPreview": scene["earlyPreview"],
           "rasterPreviewMs": timings["previewPaint"] - timings["previewLayout"]}
    previous = timings["open"]
    for stage, metric in (("HtmlParsed", "parseHtmlMs"), ("DomCreated", "buildDomMs"),
                          ("StylesComputed", "computeStylesMs"), ("DocumentCreated", "buildTreeMs"),
                          ("LayoutComplete", "layoutDocumentMs"), ("FullPaintComplete", "completeSceneMs")):
        if stage not in stages or stages[stage] < previous:
            raise ValueError(f"Missing or misplaced milestone {stage}")
        row[metric] = stages[stage] - previous
        previous = stages[stage]
    return row


def run(executable, source, viewport, mode, expected_text):
    png, report, preview = [source.parent / name for name in ("page.png", "page.json", "preview.png")]
    for path in (png, report, preview):
        path.unlink(missing_ok=True)
    flags = {"full": [], "continuous": ["--continuous"], "preview": ["--preview", preview],
             "replay": ["--cache-replay"]}
    args = [executable, source, "--font", FONT, "--width", viewport[0], "--height", viewport[1],
            "--output", png, "--json", report, *flags[mode]]
    wall, peak = measure([str(arg) for arg in args])
    scene = json.loads(report.read_bytes())
    timings = scene["timingsMs"]
    expected = {"open", "layout", "paginate", "paint", "toFrame"}
    if mode == "preview":
        expected.update(("previewLayout", "previewPaint"))
    if mode == "replay":
        expected.update(("serialize", "restore"))
    if not expected.issubset(timings) or any(not math.isfinite(t) or t < 0 for t in timings.values()):
        raise ValueError(f"Invalid timings in {mode}: {timings}")
    if scene["warnings"] or scene["missingGlyphs"] or not scene["glyphs"] or not scene["pages"]:
        raise ValueError(f"Incomplete render in {mode}: {scene['warnings']}")
    text = "".join("".join(command["text"] for command in scene["text"]).split())
    if text != expected_text:
        raise ValueError(f"Text changed in {mode} for {source.name}")
    if (scene["cacheBytes"] > 0) != (mode == "replay"):
        raise ValueError(f"Unexpected serialized scene size in {mode}")

    layout = [scene[key] for key in ("pages", "text", "fragments")]
    signature = {"pageSha256": digest(png), "pageCount": len(scene["pages"]),
                 "layoutSha256": hashlib.sha256(json.dumps(layout, separators=(",", ":")).encode()).hexdigest(),
                 "glyphs": scene["glyphs"], "cacheVersion": scene["cacheVersion"]}
    row = {f"{key}Ms": value for key, value in timings.items()}
    row.update(firstPaintMs=timings.get("previewPaint", timings["toFrame"]),
               processWallMs=wall, peakRssBytes=peak, cacheBytes=scene["cacheBytes"])
    if mode == "preview":
        row.update(preview_times(scene))
        return row, signature, digest(preview)
    return row, signature, None


def summarize(rows):
    stats = {}
    for key in rows[0]:
        if key in ("earlyPreview", "milestonesMs"):
            continue
        series = sorted(row[key] for row in rows)
        stats[key] = {"p50": statistics.median(series), "p95": series[math.ceil(.95 * len(rows)) - 1]}
    return stats


def benchmark(args, directory):
    width, height, size = PROFILES[args.profile]
    count = 14 if args.smoke else 32
    warmups = 0 if args.smoke else 1
    result = {
        "schema": 1, "platform": platform.platform(), "machine": platform.machine(),
        "python": platform.python_version(), "rendererSha256": digest(args.executable),
        "fontSha256": digest(FONT), "scriptSha256": digest(Path(__file__)),
        "profile": args.profile, "width": width, "height": height, "fontSize": size,
        "smoke": args.smoke, "samples": args.samples, "warmups": warmups, "cases": {},
    }
    for name, paragraphs in (("ordinary", count), ("long", count * 10)):
        source = directory / (name + ".xhtml")
        expected_text = chapter(source, size, paragraphs)
        # The preview is a continuous viewport. A paginated page can end
        # earlier to keep a line intact, so it is the wrong preview oracle.
        _, reference, _ = run(args.executable, source, (width, height), "continuous", expected_text)
        case = {"paragraphs": paragraphs, "sourceBytes": source.stat().st_size,
                "sourceSha256": digest(source), "viewportSha256": reference["pageSha256"],
                "modes": {mode: {"runs": []} for mode in MODES}}
        result["cases"][name] = case
        for iteration in range(-warmups, args.samples):
            # Rotate the first mode to reduce systematic ordering effects.
            first = iteration % len(MODES)
            for mode in MODES[first:] + MODES[:first]:
                row, signature, image = run(args.executable, source, (width, height), mode, expected_text)
                if image and image != case["viewportSha256"]:
                    raise ValueError(f"{name} preview differs from full continuous rendering")
                if signature != case.setdefault("final", signature):
                    raise ValueError(f"{name} final page or layout changed in {mode}")
                if iteration >= 0:
                    case["modes"][mode]["runs"].append(row)
        for mode, data in case["modes"].items():
            data["summary"] = summarize(data["runs"])
            if mode == "preview":
                data["earlyCount"] = sum(row["earlyPreview"] for row in data["runs"])
            s = data["summary"]
            print(f"{name:8} {mode:7} first paint {s['firstPaintMs']['p50']:7.2f}/{s['firstPaintMs']['p95']:7.2f} ms"
                  f"  final {s['toFrameMs']['p50']:7.2f}/{s['toFrameMs']['p95']:7.2f} ms"
                  f"  RSS {s['peakRssBytes']['p50']/2**20:6.1f}/{s['peakRssBytes']['p95']/2**20:6.1f} MiB")
    short, long = result["cases"].values()
    if (short["viewportSha256"] != long["viewportSha256"] or
            short["final"]["pageSha256"] != long["final"]["pageSha256"]):
        raise ValueError("Appending paragraphs unexpectedly changed the first viewport or first page")
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    parser.add_argument("--smoke", action="store_true", help="shorter documents, no warmup, one sample by default")
    parser.add_argument("--profile", choices=PROFILES, default="narrow")
    parser.add_argument("--samples", type=int, help="measured runs per case and mode (default 20, smoke 1)")
    parser.add_argument("--output", type=Path, help="save metadata, raw runs and p50/p95 as JSON")
    args = parser.parse_args()
    if sys.platform not in ("linux", "darwin"):
        parser.error("per-process RSS measurement requires macOS or Linux")
    if args.samples is None:
        args.samples = 1 if args.smoke else 20
    if not 1 <= args.samples <= 200:
        parser.error("samples must be between 1 and 200")
    args.executable = args.executable.resolve(strict=True)
    if args.output and args.output.resolve() in (args.executable, FONT, Path(__file__).resolve()):
        parser.error("choose an output path distinct from program inputs")
    signal.signal(signal.SIGALRM, deadline)
    print(f"{args.profile}, {args.samples} sample(s) per mode, p50/p95")
    with tempfile.TemporaryDirectory() as folder:
        result = benchmark(args, Path(folder))
    if digest(args.executable) != result["rendererSha256"]:
        raise RuntimeError("Renderer changed during measurement")
    if args.output:
        args.output.write_text(json.dumps(result, indent=2, allow_nan=False) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
