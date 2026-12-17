#!/usr/bin/env python3
"""Compare the legacy continuous viewport and the first page of FlowCursor.

Run from ReaderCore with a Release build on macOS or Linux:
python3 conformance/experiments/tail_benchmark.py build-reference/examples/reader-render \
    --samples 20 --out build-reference/tail
"""
import argparse
from hashlib import sha256
import html
import json
import math
from pathlib import Path
import platform
import shutil
import signal
import sys
import tempfile
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parent
SOURCE = ROOT / "japanese/horizontal.xhtml"
FONT = ROOT / "fonts/FieldJP-Regular.otf"
sys.dont_write_bytecode = True
sys.path.insert(0, str(ROOT.parent / "benchmarks"))
from render import deadline, digest, measure, summarize
sys.path.insert(0, str(ROOT.parents[1] / "examples/render"))
from test_paint import read_png

ENGINES = {"litehtml": ["--continuous"], "flow": ["--writing-mode", "auto"]}
FACTORS = (1, 10)


def plain(element):
    # Keep the base reading of each ruby, omitting the annotation for this
    # ordinary text benchmark. The title and first paragraph never repeat.
    return (element.text or "") + "".join(
        ("" if child.tag.endswith("}rt") else plain(child)) + (child.tail or "")
        for child in element
    )


def chapter(directory, factor):
    tree = ET.parse(SOURCE)
    body = tree.find("{*}body")
    title = plain(body.find("{*}h1"))
    opening, *tail = [plain(p) for p in body.findall("{*}p")]
    if not opening or not tail:
        raise ValueError("Missing chapter prefix or tail")
    style = tree.findtext("{*}head/{*}style")
    prefix = ('<!DOCTYPE html>\n<html xmlns="http://www.w3.org/1999/xhtml" lang="ja">'
              f'<head><title>{html.escape(title)}</title><style>{style}</style></head>'
              f'<body><h1>{html.escape(title)}</h1><p>{html.escape(opening)}</p>')
    tail_bytes = "".join(f"<p>{html.escape(p)}</p>\n" for p in tail).encode("utf-8")
    source = directory / f"chapter-{factor}x.xhtml"
    source.write_bytes(prefix.encode() + tail_bytes * factor + b"</body></html>")
    expected = "".join((title + opening + "".join(tail) * factor).split())
    metadata = {"prefixSha256": sha256(prefix.encode()).hexdigest(),
                "tailBytes": len(tail_bytes) * factor, "tailParagraphs": len(tail) * factor,
                "sourceSha256": digest(source), "sourceBytes": source.stat().st_size}
    return source, expected, metadata


def phases(scene):
    times, events = scene["timingsMs"], scene["milestonesMs"]
    if not all(math.isfinite(t) and t >= 0 for t in times.values()):
        raise ValueError("Invalid timings")
    stamps = dict(events)
    if not all(math.isfinite(t) for t in stamps.values()):
        raise ValueError("Invalid milestones")
    # All checkpoints use the same monotonic clock. Keep the unmodified
    # sequence, including deferred-preview reasons, in the machine report.
    points = [times["open"], *(t for _, t in events), times["toFrame"]]
    if points != sorted(points):
        raise ValueError(f"Nonmonotonic event sequence: {events}")
    points = [times["open"], stamps["HtmlParsed"], stamps["DomCreated"], stamps["StylesComputed"],
              stamps["DocumentCreated"], times["previewLayout"], times["previewPaint"], times["toFrame"]]
    if points != sorted(points):
        raise ValueError(f"Nonmonotonic preview sequence: {points}")
    complete = stamps["LayoutComplete"]
    raster = times["previewPaint"] - times["previewLayout"]
    early = scene["earlyPreview"]
    if early and times["previewPaint"] > complete:
        raise ValueError("First paint reported before layout completion but timestamps disagree")
    return {
        "openMs": times["open"],
        "parseHtmlMs": stamps["HtmlParsed"] - times["open"],
        "buildDomMs": stamps["DomCreated"] - stamps["HtmlParsed"],
        "stylesMs": stamps["StylesComputed"] - stamps["DomCreated"],
        "prepareMs": stamps["DocumentCreated"] - stamps["StylesComputed"],
        "firstLayoutAndCommandsMs": times["previewLayout"] - stamps["DocumentCreated"],
        "layoutToFrontierMs": stamps["PreviewLayoutFrontier"] - stamps["DocumentCreated"],
        "frontierToCallbackMs": times["previewLayout"] - stamps["PreviewLayoutFrontier"],
        "firstRasterMs": raster, "firstPaintMs": times["previewPaint"],
        "remainingLayoutMs": max(0, complete - times["previewPaint"]),
        "layoutCompleteMs": complete,
        "paginateMs": times["paginate"], "finalRasterMs": times["paint"], "toFrameMs": times["toFrame"],
    }


def viewport_glyphs(scene):
    # A command can cover one glyph or an entire line. The painted positions
    # come from its origin and explicit per-glyph offsets, independent of batching.
    glyphs = []
    for text in scene["text"]:
        if text["y"] >= scene["height"] or text["y"] + text["height"] <= 0:
            continue
        for run in text["runs"]:
            for glyph, start, end, x, y, dx, dy in run["glyphs"]:
                glyphs.append((text["node"], start, end, run["face"], text["size"], glyph,
                               float(text["originX"] + x), float(text["baseline"] + y), dx, dy))
    return glyphs


def raster_difference(first, second, args):
    if digest(first) == digest(second):
        return {"changedPixels": 0, "maxChannelDelta": 0}
    a, b = read_png(first), read_png(second)
    count = maximum = 0
    for y in range(args.height):
        for x in range(args.width):
            left, right = a(x, y), b(x, y)
            if left != right:
                count += 1
                maximum = max(maximum, *(abs(l-r) for l, r in zip(left, right)))
    return {"changedPixels": count, "maxChannelDelta": maximum}


def run(args, source, expected, engine):
    preview, png, report = [source.parent / f for f in ("preview.png", "final.png", "scene.json")]
    for file in (preview, png, report):
        file.unlink(missing_ok=True)
    command = [args.executable, source, "--width", args.width, "--height", args.height,
               "--font", FONT, "--preview", preview, "--output", png, "--json", report, *ENGINES[engine]]
    wall, peak = measure([str(x) for x in command])
    scene = json.loads(report.read_bytes())
    if scene.get("writingMode") != "horizontal-tb":
        raise ValueError("Expected a horizontal Japanese chapter")
    if scene.get("layoutEngine") != engine:
        raise ValueError(f"Expected {engine}, got {scene.get('layoutEngine')!r}. Rebuild reader-render.")
    ordered = sorted(scene["text"], key=lambda run: (run["node"], run["begin"]))
    rendered = "".join("".join(run["text"] for run in ordered).split())
    failures = []
    if scene["warnings"] or not scene["glyphs"] or scene["missingGlyphs"]:
        failures.append(f"incomplete render ({scene['missingGlyphs']} missing glyphs, {scene['warnings']})")
    if rendered != expected:
        failures.append("source text changed")
    if not scene["earlyPreview"] or not scene["previewCommands"]:
        failures.append("no early preview")
    if len(scene["pages"]) < 2:
        failures.append("chapter does not extend beyond the first viewport")
    preview_hash, final_hash = digest(preview), digest(png)
    if preview_hash != final_hash:
        failures.append("preview differs from final first frame")
    visible = viewport_glyphs(scene)
    if not visible:
        failures.append("empty first viewport")
    geometry = sha256(json.dumps(visible, separators=(",", ":")).encode()).hexdigest()
    metrics = phases(scene)
    metrics.update(peakRssBytes=peak, processWallMs=wall, previewCommands=scene["previewCommands"])
    return {"metrics": metrics, "milestonesMs": scene["milestonesMs"], "timingsMs": scene["timingsMs"],
            "earlyPreview": scene["earlyPreview"], "previewSha256": preview_hash, "finalSha256": final_hash,
            "firstGlyphs": len(visible), "firstGeometrySha256": geometry,
            "glyphs": scene["glyphs"], "pages": len(scene["pages"]), "failures": failures}


def benchmark(args, tmp):
    inputs = {factor: chapter(tmp, factor) for factor in FACTORS}
    cases = [(engine, factor) for engine in ENGINES for factor in FACTORS]
    result = {
        "schema": 1, "platform": platform.platform(), "machine": platform.machine(),
        "python": platform.python_version(), "rendererSha256": digest(args.executable),
        "fontSha256": digest(FONT), "sourceSha256": digest(SOURCE), "scriptSha256": digest(Path(__file__)),
        "width": args.width, "height": args.height, "samples": args.samples, "warmups": 1,
        "flags": ENGINES, "inputs": {str(f): inputs[f][2] for f in FACTORS},
        "cases": {f"{e}-{f}x": {"runs": []} for e, f in cases},
        "tailRasterDiagnostics": {}, "failures": [],
    }
    for iteration in range(-1, args.samples):
        # Rotate launch order to spread cold-start and load effects.
        offset = iteration % len(cases)
        for engine, factor in cases[offset:] + cases[:offset]:
            key = f"{engine}-{factor}x"
            src, expected, _ = inputs[factor]
            row = run(args, src, expected, engine)
            if iteration == 0:
                shutil.copyfile(tmp / "final.png", tmp / (key + ".png"))
            if iteration >= 0:
                result["cases"][key]["runs"].append(row)
            for failure in row["failures"]:
                detail = key + " " + failure
                if detail not in result["failures"]:
                    result["failures"].append(detail)
    for engine in ENGINES:
        hashes = set()
        for f in FACTORS:
            case = result["cases"][f"{engine}-{f}x"]
            rows = case["runs"]
            if len({row["finalSha256"] for row in rows}) != 1:
                result["failures"].append(f"{engine}-{f}x raster changed on identical input")
            hashes.update(row["firstGeometrySha256"] for row in rows)
            case["summary"] = summarize([row["metrics"] for row in rows])
            case["earlyCount"] = sum(row["earlyPreview"] for row in rows)
        if len(hashes) != 1:
            result["failures"].append(engine + " first viewport glyph geometry or DOM order changed")
        result["tailRasterDiagnostics"][engine] = raster_difference(
            tmp / f"{engine}-1x.png", tmp / f"{engine}-10x.png", args)
    if digest(args.executable) != result["rendererSha256"]:
        raise RuntimeError("Renderer changed during measurement")
    return result


def markdown(report):
    lines = ["# Tenfold chapter tail experiment", "",
             f"{report['platform']}, {report['machine']}, {report['width']} × {report['height']} CSS px. "
             f"One warm-up and {report['samples']} measured processes per case.", "",
             "**Failed**" if report["failures"] else "**Passed**"]
    lines.extend("- " + item for item in report["failures"])
    lines.extend(["", "The title and opening paragraph come from the same horizontal Japanese chapter. "
                  "Ruby annotations are removed for this plain-text workload. The remaining "
                  f"{report['inputs']['1']['tailParagraphs']} paragraphs are included once or ten times.", "",
                  "The legacy renderer previews a continuous viewport. Flow previews its first finite page. "
                  "Fixed-input previews must match the final first frame of the same engine. As the tail grows, "
                  "the first viewport must retain its DOM ranges, glyphs, positions and advances. "
                  "Pagination may differ between the two engines.", "",
                  "| Engine and tail | HTML | DOM | Styles | Prepare | First layout + commands | First raster | First paint p50 / p95 | Remaining layout | Final frame | Peak RSS MiB | Early |",
                  "|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|"])
    for key, case in report["cases"].items():
        stats = case["summary"]
        metrics = ["parseHtmlMs", "buildDomMs", "stylesMs", "prepareMs", "firstLayoutAndCommandsMs", "firstRasterMs"]
        values = [f"{stats[k]['p50']:.2f}" for k in metrics]
        values += [f"{stats['firstPaintMs']['p50']:.2f} / {stats['firstPaintMs']['p95']:.2f}",
                   f"{stats['remainingLayoutMs']['p50']:.2f}", f"{stats['toFrameMs']['p50']:.2f}",
                   f"{stats['peakRssBytes']['p50']/2**20:.1f}", f"{case['earlyCount']}/{report['samples']}"]
        lines.append("| " + key + " | " + " | ".join(values) + " |")
    lines.extend(["", "## First viewport stability", ""])
    for engine, diagnostic in report["tailRasterDiagnostics"].items():
        short, long = [report["cases"][f"{engine}-{f}x"]["runs"][0] for f in FACTORS]
        status = "equal" if short["firstGeometrySha256"] == long["firstGeometrySha256"] else "different"
        delta = diagnostic["changedPixels"]
        lines.append(f"- {engine} had {short['firstGlyphs']} and {long['firstGlyphs']} visible glyphs "
                     f"with {status} geometry. The preview command counts were {short['metrics']['previewCommands']} "
                     f"and {long['metrics']['previewCommands']}. A total of {delta} "
                     f"{'pixel' if delta == 1 else 'pixels'} differed, with a maximum channel delta of "
                     f"{diagnostic['maxChannelDelta']}/255.")
    lines += ["", "Across tail lengths, command batching and pixel changes are diagnostics only. "
              "The comparison uses positioned glyphs with their original DOM ranges.", "",
              "Durations are milliseconds, shown as medians unless marked p95. The first and final frames "
              "are cumulative times from renderer entry, including resource opening and excluding output encoding. "
              "Preparation runs from CSS completion to document readiness. First layout and command generation "
              "run from that checkpoint to the preview callback. Remaining layout runs from the end of the first "
              "raster until layout completes.", "",
              "Whole-chapter parsing and style resolution still precede preview. The early count records "
              "previews published before layout completion. It does not establish constant-time startup. "
              "Peak RSS is the per-process high-water mark from wait4, including final output and JSON serialization. "
              "The new path also collects paragraph inputs across the entire chapter before its first page. "
              "The frontier milestone includes command creation in Flow. The legacy renderer builds its "
              "preview commands after the frontier milestone. No timing ratio decides success.", "",
              "See tail-benchmark.json for all samples, stage timestamps, hashes, preview command counts and failures."]
    return "\n".join(lines) + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    parser.add_argument("--out", type=Path, default=Path("build-reference/tail"))
    parser.add_argument("--samples", type=int, default=20)
    parser.add_argument("--width", type=int, default=390)
    parser.add_argument("--height", type=int, default=844)
    args = parser.parse_args()
    if sys.platform not in ("darwin", "linux"):
        parser.error("Per-process peak RSS requires macOS or Linux")
    if not 1 <= args.samples <= 200:
        parser.error("--samples must be between 1 and 200")
    args.executable = args.executable.resolve(strict=True)
    signal.signal(signal.SIGALRM, deadline)
    with tempfile.TemporaryDirectory() as tmp:
        result = benchmark(args, Path(tmp))
    args.out.mkdir(parents=True, exist_ok=True)
    (args.out / "tail-benchmark.json").write_text(json.dumps(result, indent=2, allow_nan=False) + "\n")
    text = markdown(result)
    (args.out / "tail-benchmark.md").write_text(text, encoding="utf-8")
    print(text)
    return int(bool(result["failures"]))


if __name__ == "__main__":
    sys.exit(main())
