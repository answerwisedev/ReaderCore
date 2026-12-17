"""Exercise mixed Chinese/English footnotes with the original Tide Notebook EPUB."""

import argparse
from collections import defaultdict
from hashlib import sha256
import json
from pathlib import Path
import sys
import tempfile

sys.dont_write_bytecode = True
SUITES = Path(__file__).resolve().parent.parent
sys.path[:0] = [str(SUITES / "experiments"), str(SUITES / "typography")]
from check import COAST, ROOT, build, render, require
from source_map import mapped


SIZES = ((320, 480), (360, 520), (412, 884), (568, 320), (768, 1024), (1024, 640))
QUERY = "如果你手边也有一支铅笔"
CHAPTER = (ROOT / COAST.spine[0]).read_bytes()


def examine(scene, height, mapping=None):
    total = len(scene["pages"])
    require(scene["footnotesInFlow"] and not scene["warnings"], "Footnotes missing or warnings")
    require(scene["flowResumes"] == total - 1 and scene["resumes"] == total, "Incomplete restore")
    require(scene["cacheBytes"] and scene["earlyPreview"], "Missing cache or first sheet")
    require(all(not p["footnotes"] and not p["blank"] and not p["forced"] for p in scene["pages"]),
            "Duplicate note, empty or clipped sheet")
    if mapping is None:
        mapping = mapped(scene, CHAPTER)
    groups = defaultdict(lambda: defaultdict(list))
    anchors = {a["id"]: a for a in scene["anchors"]}

    def sheet(item):
        return int(item["y"] // height) + 1

    for item in scene["text"]:
        number = sheet(item)
        require(1 <= number <= total and item["y"] + item["height"] <= number * height + .02,
                "Line crossed the physical sheet boundary")
        if item["node"]:
            key, _ = mapping[item["node"]]
            groups[number][key if key in ("long-note", "short-note") else "body"].append(item)
    require(sorted(groups) == list(range(1, total + 1)), "Blank sheet")
    for group in groups.values():
        body = group["body"]
        notes = group["short-note"] + group["long-note"]
        if body and notes:
            require(max(t["y"] + t["height"] for t in body) <= min(t["y"] for t in notes),
                    "Body overlaps note")
    require({link["href"] for link in scene["links"]} ==
            {"#short-note", "#long-note", "#short-ref", "#long-ref"}, "Missing link or return")
    require(all(link["footnote"] == link["href"].endswith("-note") for link in scene["links"]),
            "Return link was turned into a reference")
    result = {}
    for key in ("short", "long"):
        target, call = key + "-note", key + "-ref"
        pages = sorted(i for i, group in groups.items() if group[target])
        require(pages == list(range(pages[0], pages[-1] + 1)), "Interrupted note")
        require(anchors[target]["footnote"] and anchors[target]["footnoteText"] and
                pages[0] == sheet(anchors[target]) == sheet(anchors[call]), "Detached footnote")
        result[key] = pages
    require(scene["selection"]["text"] == QUERY and scene["highlights"] and
            all(sheet(box) in result["long"] for box in scene["highlights"]), "Moved selected note")
    return {"pages": total, "flowResumes": total - 1, "notePages": result,
            "selectedPage": sheet(scene["highlights"][0])}


def run(exe, work, samples):
    book = work / COAST.name
    book.write_bytes(build(COAST))
    if samples:
        samples.mkdir(parents=True, exist_ok=True)
        (samples / book.name).write_bytes(book.read_bytes())
    dark = work / "dark.css"
    dark.write_text("body{background:#122331!important;color:#ece9df!important;}"
                    "h1,h2{color:#b3ebe7!important}a{color:#ffd59d!important}"
                    "aside{color:#edcbb3!important;border-top:1px solid #b99875;padding-top:.4em}",
                    encoding="utf-8")
    profiles = {"publisher": (), "small": ("--mode", "reader", "--font-size", "16"),
                "large": ("--mode", "reader", "--font-size", "28"), "dark": ("--styles", dark)}
    quote = work / "letter.bin"
    preview = work / "preview.png"
    saved = None
    runs = []
    digest = sha256(exe.read_bytes()).hexdigest()
    for width, height in SIZES:
        for name, options in profiles.items():
            for mode in ("greedy", "optimized"):
                flags = ("--load-quote", quote) if saved else ("--highlight", QUERY, "--save-quote", quote)
                args = ("--paragraph", mode, *options)
                case = f"{width}x{height}/{name}/{mode}"
                try:
                    scene = render(exe, book, 1, width, height, *args, "--preview", preview,
                                   "--cache-replay", "--resume", *flags)
                    info = examine(scene, height)
                    if not saved:
                        saved = scene["selection"]
                    require(scene["selection"] == saved, "Quote changed its original source")
                    if samples and (width, height) == (360, 520) and mode == "optimized":
                        for key, page in (("short", info["notePages"]["short"][0]),
                                          ("long", info["notePages"]["long"][0]),
                                          ("quote", info["selectedPage"])):
                            selected = render(exe, book, 1, width, height, *args,
                                              "--page", str(page), "--load-quote", quote)
                            require(selected["selection"] == saved, "Page turn changed quote")
                            (samples / f"{name}-{key}.png").write_bytes((work / "report.png").read_bytes())
                except Exception as exc:
                    raise AssertionError(f"{case} failed, {exc}") from exc
                runs.append({"case": case, **info})
    require(sha256(exe.read_bytes()).hexdigest() == digest, "Renderer changed while running checks")
    return {"bookSHA256": sha256(book.read_bytes()).hexdigest(), "rendererSHA256": digest,
            "selection": saved, "cases": len(runs), "pages": sum(r["pages"] for r in runs),
            "flowResumes": sum(r["flowResumes"] for r in runs), "runs": runs}


def gallery(report, samples):
    rows = {r["case"].split("/")[1]: r for r in report["runs"]
            if r["case"].startswith("360x520/") and r["case"].endswith("/optimized")}
    template = Path(__file__).with_name("coast.html").read_text(encoding="utf-8")
    (samples / "index.html").write_text(template.replace("/*REPORT*/", json.dumps(rows)), encoding="utf-8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("--out", type=Path)
    parser.add_argument("--samples", type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        report = run(args.exe.resolve(), Path(tmp), args.samples)
    print({k: report[k] for k in ("cases", "pages", "flowResumes", "selection")})
    if args.samples:
        gallery(report, args.samples)
    if args.out:
        args.out.parent.mkdir(exist_ok=True, parents=True)
        args.out.write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
