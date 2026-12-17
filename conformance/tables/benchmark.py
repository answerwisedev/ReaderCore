"""Measure where growing the table tail affects the first confirmed page."""

import argparse
import json
from pathlib import Path
import platform
import signal
import sys
from tempfile import TemporaryDirectory

sys.dont_write_bytecode = True
from publication import FONT
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "experiments"))
from tail_benchmark import deadline, digest, measure, phases, summarize


def chapter(tmp, mode, rows):
    path = tmp / f"{mode}-{rows}.xhtml"
    records = [f"{i:04d}" for i in range(rows)]
    markup = ("<html lang='en'><head><style>"
              "body{font:16px/20px serif;margin:0}"
              "table{width:100%;border-spacing:0;table-layout:" + mode + "}"
              "th,td{text-align:left;font-weight:normal;padding:4px}"
              "</style></head><body><table><thead><tr><th>No.</th><th>Station</th>"
              "<th>Tide</th></tr></thead><tbody>")
    markup += "".join(f"<tr><td>{key}</td><td>East pier</td><td>High</td></tr>" for key in records)
    path.write_text(markup + "</tbody></table></body></html>", encoding="utf-8")
    return path, "No.StationTide" + "".join(key + "East pierHigh" for key in records)


def sample(executable, source, expected):
    tmp = source.parent
    page, preview, report = [tmp / name for name in ("final.png", "preview.png", "scene.json")]
    for path in (page, preview, report):
        path.unlink(missing_ok=True)
    cmd = [executable, source, "--width", "480", "--height", "560", "--font", FONT,
           "--output", page, "--preview", preview, "--json", report, "--paragraph", "greedy"]
    wall, peak = measure([str(i) for i in cmd])
    scene = json.loads(report.read_bytes())
    text = "".join(t["text"] for t in scene["text"] if t["node"])
    if text != expected or scene["missingGlyphs"] or scene["warnings"] or not scene["earlyPreview"]:
        raise ValueError(f"Invalid table output for {source.name}")
    if digest(page) != digest(preview):
        raise ValueError(f"{source.name} preview changed")
    stats = phases(scene)
    stats.update(processWallMs=wall, peakRssBytes=peak, pages=len(scene["pages"]),
                 previewCommands=scene["previewCommands"])
    return stats, digest(preview)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--samples", type=int, default=20)
    args = parser.parse_args()
    if args.samples < 1 or sys.platform not in ("linux", "darwin"):
        parser.error("Run with a positive sample count on Linux or macOS")
    signal.signal(signal.SIGALRM, deadline)
    exe = args.exe.resolve()
    result = {"rendererSHA256": digest(exe), "fontSHA256": digest(FONT), "machine": platform.machine(),
              "os": platform.system(), "strategy": "greedy", "viewport": [480, 560],
              "samples": args.samples, "warmups": 1, "cases": {}}
    with TemporaryDirectory() as directory:
        cases = [(mode, count) for mode in ("fixed", "auto") for count in (100, 1000)]
        inputs = {case: chapter(Path(directory), *case) for case in cases}
        initial = {}
        for i in range(args.samples + 1):
            for mode, count in cases[i % len(cases):] + cases[:i % len(cases)]:
                source, expected = inputs[mode, count]
                run, image = sample(exe, source, expected)
                # The repeated data uses the same fields and tabular numerals.
                # Only this unchanged fixed grid must be independent of its tail.
                key = mode if mode == "fixed" else source.name
                if initial.setdefault(key, image) != image:
                    raise ValueError(f"Unstable first page for {source.name}")
                record = result["cases"].setdefault(source.stem, {
                    "mode": mode, "rows": count, "sourceSHA256": digest(source), "runs": []})
                if i:
                    record["runs"].append(run)
    for key, entry in result["cases"].items():
        stats = entry["stats"] = summarize(entry["runs"])
        print(key, {name: round(stats[name]["p50"], 2) for name in (
            "firstLayoutAndCommandsMs", "firstPaintMs", "layoutCompleteMs", "peakRssBytes")})
    if digest(exe) != result["rendererSHA256"]:
        raise ValueError("The renderer changed during measurement")
    args.out.parent.mkdir(exist_ok=True, parents=True)
    args.out.write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
