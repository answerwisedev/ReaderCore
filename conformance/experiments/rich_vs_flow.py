#!/usr/bin/env python3
"""Compare Rich (litehtml) and Flow across shared conformance fixtures.

Run from the ReaderCore root with a Release build:
  python3 conformance/experiments/rich_vs_flow.py build-reference/examples/reader-render \
      --out build-reference/rich-vs-flow.json
"""
import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory, TemporaryFile
import time
from xml.etree import ElementTree as ET

ROOT = Path(__file__).resolve().parents[2]

FIXTURES = [
    ("图文/浮动", "layout/shore", "conformance/layout/shore.xhtml"),
    ("图文/浮动", "layout/float-both", "conformance/layout/float-both.xhtml"),
    ("图文/浮动", "layout/float-clear", "conformance/layout/float-clear.xhtml"),
    ("图文/浮动", "layout/inline", "conformance/layout/inline.xhtml"),
    ("图文/浮动", "layout/caption", "conformance/layout/caption.xhtml"),
    ("图文/浮动", "layout/tidepool", "conformance/layout/tidepool.xhtml"),
    ("图文/浮动", "layout/vertical-floats", "conformance/layout/vertical-floats.xhtml"),
    ("图文/浮动", "illustrated/logbook", "conformance/illustrated/logbook.xhtml"),
    ("图文/浮动", "publication/plate", "conformance/publication/plate.xhtml"),
    ("表格", "tables/watch", "conformance/tables/watch.xhtml"),
    ("表格", "publication/table", "conformance/publication/table.xhtml"),
    ("脚注", "footnotes/index-cards", "conformance/footnotes/index-cards.xhtml"),
    ("脚注", "footnotes/rain-book", "conformance/footnotes/rain-book.xhtml"),
    ("脚注", "publication/notes", "conformance/publication/notes.xhtml"),
    ("多语种/排版", "multilingual/zh-punctuation", "conformance/multilingual/zh-punctuation.xhtml"),
    ("多语种/排版", "multilingual/de-language", "conformance/multilingual/de-language.xhtml"),
    ("多语种/排版", "multilingual/ar-numbers", "conformance/multilingual/ar-numbers.xhtml"),
    ("多语种/排版", "multilingual/ja-vertical-ruby", "conformance/multilingual/ja-vertical-ruby.xhtml"),
    ("多语种/排版", "typography/hyphens", "conformance/typography/hyphens.xhtml"),
    ("多语种/排版", "typography/languages", "conformance/typography/languages.xhtml"),
    ("多语种/排版", "typography/press", "conformance/typography/press.xhtml"),
    ("多语种/排版", "publication/paragraph", "conformance/publication/paragraph.xhtml"),
    ("多语种/排版", "publication/repeated", "conformance/publication/repeated.xhtml"),
    ("数学/内联", "math/field", "conformance/math/field.xhtml"),
    ("数学/内联", "math/radicals", "conformance/math/radicals.xhtml"),
    ("数学/内联", "publication/fraction", "conformance/publication/fraction.xhtml"),
]


def extract_body_stats(path: Path):
    text = path.read_text(encoding="utf-8")
    try:
        root = ET.fromstring(text.replace("<!doctype html>", "<!DOCTYPE html>", 1))
    except ET.ParseError:
        return {"textLen": -1, "images": -1}

    def local(tag):
        return tag.split("}", 1)[-1].lower()

    body = next((el for el in root.iter() if local(el.tag) == "body"), None)
    if body is None:
        return {"textLen": 0, "images": 0}
    chunks = []
    imgs = 0

    def walk(el):
        nonlocal imgs
        tag = local(el.tag)
        if tag in ("style", "script", "head", "title"):
            return
        if tag == "img":
            imgs += 1
        elif tag == "svg":
            imgs += 1
            return
        if el.text:
            chunks.append(el.text)
        for child in el:
            walk(child)
            if child.tail:
                chunks.append(child.tail)

    walk(body)
    text = "".join("".join(chunks).split())
    return {"textLen": len(text), "textSHA256": sha256(text.encode()).hexdigest(), "images": imgs}


def run_with_rusage(cmd):
    t0 = time.perf_counter()
    if not hasattr(os, "wait4") or not hasattr(os, "waitstatus_to_exitcode"):
        result = subprocess.run(cmd, capture_output=True, encoding="utf-8")
        wall_ms = (time.perf_counter() - t0) * 1000.0
        return result.returncode, result.stdout, result.stderr, wall_ms, None
    # Waiting for rusage before draining a pipe can block a verbose child.
    with TemporaryFile(mode="w+", encoding="utf-8") as out, TemporaryFile(
            mode="w+", encoding="utf-8") as err:
        with subprocess.Popen(cmd, stdout=out, stderr=err) as proc:
            _, status, rusage = os.wait4(proc.pid, 0)
            proc.returncode = rc = os.waitstatus_to_exitcode(status)
        wall_ms = (time.perf_counter() - t0) * 1000.0
        out.seek(0)
        err.seek(0)
        stdout, stderr = out.read(), err.read()
    rss_bytes = rusage.ru_maxrss if sys.platform == "darwin" else rusage.ru_maxrss * 1024
    return rc, stdout, stderr, wall_ms, rss_bytes


def probe(exe: Path, fixture: Path, extra_args, width: int, height: int):
    fonts = []
    if fixture.parent.name == "multilingual":
        # Match the pinned font order in multilingual/check.py.
        fonts = [ROOT/"conformance/fonts/SourceSerif4-Regular.otf",
                 *(fixture.parent/"fonts"/f for f in ("ReaderTestSC-Regular.otf",
                     "ReaderTestJP-Regular.otf", "ReaderTestArabic-Regular.ttf"))]
    with TemporaryDirectory() as td:
        td = Path(td)
        out_png = td / "page.png"
        out_json = td / "scene.json"
        cmd = [
            str(exe), str(fixture),
            "--width", str(width), "--height", str(height),
            "--output", str(out_png), "--json", str(out_json),
            *(arg for font in fonts for arg in ("--font", str(font))),
            *extra_args,
        ]
        rc, stdout, stderr, wall_ms, rss_bytes = run_with_rusage(cmd)
        if rc != 0:
            lines = (stderr.strip() or stdout.strip()).splitlines()
            return {
                "ok": False,
                "issues": ["renderer error"],
                "rc": rc,
                "error": lines[-1] if lines else f"exit {rc}",
                "wallMs": round(wall_ms, 2),
                "rssMiB": round(rss_bytes / (1024 * 1024), 2) if rss_bytes is not None else None,
            }
        data = json.loads(out_json.read_text(encoding="utf-8"))
        painted = "".join(
            "".join(t.get("text", "") for t in data.get("text", []) if t.get("node", 0) != 0).split()
        )
        # Paint order can differ from DOM order for floats and footnotes.
        runs = sorted((r for r in data["text"] if r["node"]), key=lambda r: (r["node"], r["begin"]))
        logical = "".join("".join(r["text"] for r in runs).split())
        problems = []
        if "--writing-mode" in extra_args:
            mode = extra_args[extra_args.index("--writing-mode") + 1]
            if mode != "auto" and data["writingMode"] != mode:
                problems.append("requested writing mode was ignored")
            if data["warnings"]:
                problems.append("Flow diagnostics")
            if "--resume" in extra_args and data["flowResumes"] != len(data["pages"]) - 1:
                problems.append("skipped flow continuation")
        if data.get("missingGlyphs", 0):
            problems.append("missing glyphs")
        if not painted or not data.get("pages") or not out_png.is_file():
            problems.append("empty output")
        if "--cache-replay" in extra_args and not data.get("cacheBytes"):
            problems.append("skipped cache replay")
        if "--writing-mode" in extra_args and data.get("layoutEngine") != "flow":
            problems.append("wrong layout engine")
        return {
            "ok": not problems,
            "issues": problems,
            "fonts": [str(font.relative_to(ROOT)) for font in fonts],
            "layoutEngine": data.get("layoutEngine"),
            "writingMode": data.get("writingMode"),
            "pages": len(data.get("pages", [])),
            "paintedTextLen": len(painted),
            "logicalSHA256": sha256(logical.encode()).hexdigest(),
            "images": len(data.get("images", [])),
            "links": len(data.get("links", [])),
            "missingGlyphs": data.get("missingGlyphs", 0),
            "warnings": data.get("warnings", []),
            "earlyPreview": data.get("earlyPreview"),
            "footnotesInFlow": data.get("footnotesInFlow"),
            "resumes": data.get("resumes", 0),
            "flowResumes": data.get("flowResumes", 0),
            "flowCheckpointBytes": data.get("flowCheckpointBytes", 0),
            "cacheBytes": data.get("cacheBytes", 0),
            "timingsMs": data.get("timingsMs", {}),
            "wallMs": round(wall_ms, 2),
            "rssMiB": round(rss_bytes / (1024 * 1024), 2) if rss_bytes is not None else None,
        }


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("exe", type=Path)
    ap.add_argument("--width", type=int, default=390)
    ap.add_argument("--height", type=int, default=640)
    ap.add_argument("--out", type=Path)
    ap.add_argument("--check", action="store_true",
                    help="fail on basic Rich/Flow regressions, including both forced vertical modes")
    args = ap.parse_args()

    exe = args.exe.resolve()
    rows = []
    for category, name, rel in FIXTURES:
        path = ROOT / rel
        stats = extract_body_stats(path)
        modes = {}
        modes["rich_full"] = probe(exe, path, ["--cache-replay", "--resume"], args.width, args.height)
        with TemporaryDirectory() as td:
            modes["rich_preview"] = probe(exe, path, ["--preview", f"{td}/p.png"], args.width, args.height)
        modes["flow_auto_full"] = probe(exe, path, ["--writing-mode", "auto", "--cache-replay", "--resume"],
                                        args.width, args.height)
        modes["flow_auto_first"] = probe(exe, path, ["--writing-mode", "auto", "--first-page"],
                                         args.width, args.height)
        modes["flow_opt_full"] = probe(exe, path, ["--writing-mode", "auto", "--paragraph", "optimized",
                                                   "--cache-replay", "--resume"], args.width, args.height)
        modes["flow_vrl"] = probe(exe, path, ["--writing-mode", "vertical-rl", "--cache-replay", "--resume"],
                                  args.width, args.height)
        modes["flow_vlr"] = probe(exe, path, ["--writing-mode", "vertical-lr", "--cache-replay", "--resume"],
                                  args.width, args.height)
        # These full Flow fixtures retain source text without synthetic hyphens.
        # Previews may be partial and Rich includes generated characters.
        for key in ("flow_auto_full", "flow_opt_full", "flow_vrl", "flow_vlr"):
            mode = modes[key]
            if mode["ok"]:
                if mode["paintedTextLen"] != stats["textLen"]:
                    mode["issues"].append("source text length mismatch")
                if mode["logicalSHA256"] != stats.get("textSHA256"):
                    mode["issues"].append("source text mismatch")
                if mode["images"] != stats["images"]:
                    mode["issues"].append("source image count mismatch")
                mode["ok"] = not mode["issues"]
        rows.append({"category": category, "name": name, "path": rel, "source": stats, "modes": modes})
        rf, ff, fv = modes["rich_full"], modes["flow_auto_full"], modes["flow_vrl"]
        print(f"{name:30s} | Rich={'OK' if rf['ok'] else 'ERR':3s} p={rf.get('pages','-'):>2} w={len(rf.get('warnings',[]))} "
              f"| Flow(auto)={'OK' if ff['ok'] else 'ERR':3s} p={ff.get('pages','-'):>2} "
              f"| Flow(vrl)={'OK' if fv['ok'] else 'ERR':3s} p={fv.get('pages','-'):>2}")

    if args.out:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(rows, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")


    if args.check:
        failures = [(row["name"], key, mode["issues"])
                    for row in rows for key, mode in row["modes"].items()
                    if not mode["ok"]]
        if failures:
            raise SystemExit(f"Failed checks: {failures}")


if __name__ == "__main__":
    main()
