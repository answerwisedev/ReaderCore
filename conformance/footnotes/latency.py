"""Measure first-sheet cost with the same opening and two different extended tails."""

import argparse
import json
from pathlib import Path
import platform
import signal
import sys
import tempfile
from xml.etree import ElementTree as ET

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parent
sys.path.insert(0, str(ROOT.parent / "benchmarks"))
from render import FONT, deadline, digest, measure, summarize


def fixture(directory, stream):
    doc = ET.parse(ROOT / "rain-book.xhtml")
    ET.register_namespace("", "http://www.w3.org/1999/xhtml")
    body = doc.find("{*}body")
    aside = body.find("{*}aside")
    if stream != "original":
        # Keep the closing paragraph and return link unique. Repeat text
        # only, with no extra id, link or marker in either stream.
        target = aside if stream == "note" else body
        tail = target.findall("{*}p")[1:-1]
        at = list(target).index(tail[-1]) + 1
        for child in tail * 9:
            extra = ET.Element(child.tag)
            extra.text = child.text
            target.insert(at, extra)
            at += 1
    file = directory / (stream + ".xhtml")
    file.write_bytes(b"<!doctype html>\n" + ET.tostring(doc.getroot(), encoding="utf-8"))
    return file, "".join("".join(body.itertext()).split())


def run(exe, directory, samples):
    cases = ["original", "body", "note"]
    sources = {case: fixture(directory, case) for case in cases}
    results = {case: {"sourceSHA256": digest(file), "bytes": file.stat().st_size, "rows": []}
               for case, (file, _) in sources.items()}
    first, final, report = (directory / name for name in ("preview.png", "final.png", "scene.json"))
    renderer = digest(exe)
    for turn in range(-1, samples):
        start = turn % len(cases)
        for case in cases[start:] + cases[:start]:
            file, text = sources[case]
            args = [exe, file, "--font", FONT, "--width", 480, "--height", 560,
                    "--paragraph", "optimized", "--preview", first, "--output", final, "--json", report]
            wall, rss = measure([str(arg) for arg in args])
            scene = json.loads(report.read_bytes())
            ordered = sorted(scene["text"], key=lambda c: (c["node"], c["begin"]))
            decoded = "".join("".join(c["text"] for c in ordered if c["node"]).split())
            if (not scene["earlyPreview"] or not scene["footnotesInFlow"] or decoded != text or
                    scene["warnings"] or scene["missingGlyphs"] or digest(first) != digest(final)):
                raise ValueError(f"Unexpected scene or unstable first sheet in {case}")
            info = results[case]
            if info.setdefault("firstSHA256", digest(first)) != digest(first):
                raise ValueError(f"Unstable repeated run in {case}")
            info["pages"] = len(scene["pages"])
            if turn >= 0:
                timing = scene["timingsMs"]
                stamps = dict(scene["milestonesMs"])
                info["rows"].append({
                    "documentReadyMs": stamps["DocumentCreated"],
                    "prepareFirstMs": timing["previewLayout"] - stamps["DocumentCreated"],
                    "previewPaintMs": timing["previewPaint"],
                    "completeMs": timing["toFrame"], "wallMs": wall, "peakRssBytes": rss,
                })
    if digest(exe) != renderer:
        raise ValueError("Renderer changed during measurement")
    for case, info in results.items():
        info["summary"] = summarize(info["rows"])
        print(case, info["pages"], "pages", info["summary"]["previewPaintMs"], "ms")
    return {"platform": platform.platform(), "machine": platform.machine(), "rendererSHA256": renderer,
            "fontSHA256": digest(FONT), "samples": samples, "warmups": 1, "cases": results}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("--samples", type=int, default=20)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    if sys.platform not in ("darwin", "linux") or args.samples < 1:
        parser.error("Use macOS or Linux and at least one sample")
    signal.signal(signal.SIGALRM, deadline)
    with tempfile.TemporaryDirectory() as tmp:
        data = run(args.exe.resolve(), Path(tmp), args.samples)
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")
