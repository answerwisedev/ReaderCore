#!/usr/bin/env python3
"""Check the 36 pinned cases and whole books, paged and scrolling, plus reader::layout itself."""
import argparse
from collections import Counter
from hashlib import sha256
import json
import math
from pathlib import Path
import platform
import re
import shutil
import statistics
import subprocess
import sys
from tempfile import TemporaryDirectory

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(HERE.parent / "experiments"))
from modes import run_with_rusage
from expectations import APPROXIMATED, check_content, check_pages

DOC = ROOT / "docs/统一排版内核技术方案与迁移计划.md"
FONT = HERE.parent / "fonts/SourceSerif4-Regular.otf"
SVG = HERE.parent / "layout/assets/swell.svg"
SIZES = [(360, 260), (720, 960)]
BOOK_SIZES = [(390, 640), (720, 960)]
INPUT_HASH = "3a4e5c71f4f85e09e0c97f1352d44ed41a966a9a215cc5672f429f7ea2ed455c"


def digest(data):
    return sha256(data).hexdigest()


def file_hash(path):
    out = sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1024 * 1024), b""):
            out.update(chunk)
    return out.hexdigest()


def fixtures():
    # One source of truth. Read only the literal snippets, never execute Markdown.
    rows = re.findall(r"^\| (\d{2}) \| [^|]+ \| [^|]+ \| `([^`]+)` \|$",
                      DOC.read_text(encoding="utf-8"), re.M)
    if [int(k) for k, _ in rows] != list(range(1, 37)):
        raise ValueError("Expected case IDs 01 through 36 in section 6")
    if digest("\n".join(k + " " + v for k, v in rows).encode()) != INPUT_HASH:
        raise ValueError("Changed inputs: review the new corpus before repinning")
    return rows


EXTRA_FONTS = []  # set from --font, e.g. a CJK face for Chinese and Japanese books


def probe(exe, path, *args):
    args = [":".join(map(str, [FONT, *EXTRA_FONTS])) if a == FONT else a for a in args]
    result = subprocess.run([exe, path, *map(str, args)], capture_output=True, timeout=45)
    if result.returncode:
        raise RuntimeError(f"reader-m0-probe exited {result.returncode}")
    return json.loads(result.stdout)


def signature(items, fields):
    # Only report digests of book content or author-provided IDs.
    values = [[item.get(key) for key in fields] for item in items]
    return digest(json.dumps(values, separators=(",", ":")).encode())


def targets(items, field):
    # Lines and fragments may share a target, and paint order may change.
    return digest(json.dumps(sorted({item[field] for item in items})).encode())


HYPHEN = "\u2010"


def source_run(r):
    """Text of a run as it appears in the source. Automatic hyphenation paints
    a hyphen that is not in the DOM: the run is then exactly that many UTF-8
    bytes longer than its source range. A hyphen in the source is kept."""
    text = r["text"]
    if text.endswith(HYPHEN) and len(text.encode()) - (r["end"] - r["begin"]) == len(HYPHEN.encode()):
        return text[:-1]
    return text


def source_text(scene):
    # A box cut by a page can paint the same DOM range in both parts.
    # Compare content once per range, retain every command in the geometry hash.
    runs = {(r["node"], r["begin"], r["end"], source_run(r))
            for r in scene["text"] if r["node"]}
    return "".join("".join(r[-1] for r in sorted(runs)).split())


LINK_TOLERANCE = 4.0  # CSS px between a hotspot and the content it covers


def gap(a, b):
    """Distance between two rectangles, 0 when they touch or overlap."""
    dx = max(b["x"] - (a["x"] + a["width"]), a["x"] - (b["x"] + b["width"]), 0)
    dy = max(b["y"] - (a["y"] + a["height"]), a["y"] - (b["y"] + b["height"]), 0)
    return max(dx, dy)


def link_hotspots(scene, tolerance=LINK_TOLERANCE):
    """Per link region: "ok", "review" (offset beyond tolerance) or "dead"
    (covers no painted text or image, so a tap cannot hit what it labels)."""
    content = [r for r in scene["text"] if r["width"] > 0 and r["height"] > 0] + \
              [i for i in scene["images"] if i["width"] > 0 and i["height"] > 0]
    out = []
    for link in scene["links"]:
        if link.get("footnote") or link["width"] <= 0 or link["height"] <= 0:
            continue
        offset = min((gap(link, c) for c in content), default=math.inf)
        out.append("ok" if offset <= tolerance else
                   "dead" if offset == math.inf or offset > max(link["width"], link["height"]) else "review")
    return out


def property_loss(output, control, warnings, keyword):
    """Classify one style property: removing it must change the output,
    otherwise it was lost. Only a warning naming this property explains it;
    an unrelated warning in the same chapter does not."""
    if output != control:
        return "applied"
    return "diagnosed" if any(keyword in w for w in warnings) else "silent"


def metrics(scene, rss):
    runs = sorted((r for r in scene["text"] if r["node"]),
                  key=lambda r: (r["node"], r["begin"]))
    times = scene["timingsMs"]
    bounds = ["x", "y", "width", "height"]
    return dict(status="rendered", mode=scene["writingMode"], pages=len(scene["pages"]),
                warnings=len(scene["warnings"]), missing=scene["missingGlyphs"],
                logicalText=digest(source_text(scene).encode()),
                textCommands=signature(runs, ["node", "begin", "end", "axis"] + bounds),
                images=signature(scene["images"], ["src"] + bounds),
                imageSources=targets(scene["images"], "src"),
                anchors=signature(scene["anchors"], ["id"] + bounds),
                links=signature(scene["links"], ["href"] + bounds),
                linkTargets=targets(scene["links"], "href"),
                anchorTargets=targets(scene["anchors"], "id"),
                anchorCount=len({a["id"] for a in scene["anchors"]}),
                imageCount=len(scene["images"]), linkCount=len(scene["links"]),
                badLinks=sum(h != "ok" for h in link_hotspots(scene)),
                previewMs=times.get("previewPaint"), layoutMs=times["layout"],
                restoreMs=times.get("restore"), rssBytes=rss)


def render(exe, root, path, size, spine, scroll=False):
    report, png = root / "scene.json", root / "out.png"
    for target in (report, png):
        target.unlink(missing_ok=True)
    cmd = [str(exe), str(path), "--spine", str(spine), "--width", str(size[0]),
           "--height", str(size[1]), "--output", str(png), "--json", str(report),
           "--preview", str(root / "preview.png"), "--cache-replay", "--font", str(FONT)]
    for extra in EXTRA_FONTS:
        cmd += ["--font", str(extra)]
    if scroll:
        cmd += ["--continuous"]
    code, _, error, _, rss = run_with_rusage(cmd)
    if code:
        if code != 1:
            # A crash or signal: a finding, recorded without dropping the run.
            return None, "crash", dict(status="error", reason="crash", exitCode=code, rssBytes=rss)
        return None, error, dict(status="error", rssBytes=rss)
    scene = json.loads(report.read_text(encoding="utf-8"))
    assert scene["pages"] and scene["cacheBytes"] and png.stat().st_size
    return scene, digest(png.read_bytes()), metrics(scene, rss)


def write_case(path, body):
    path.write_text('<!DOCTYPE html><html><body style="margin:0">' + body +
                    '</body></html>', encoding="utf-8")


def anchor_controls(args, root):
    """Reduced from the EPUB sample. Record both kinds of failure independently."""
    size = (390, 640)
    path = root / "anchors.xhtml"
    for tag in ('<a id="mark"/>', '<a id="mark"></a>'):
        path.write_text('<!DOCTYPE html><html xmlns="http://www.w3.org/1999/xhtml">'
                        f'<body><div>{tag}<p>Text</p></div></body></html>', encoding="utf-8")
        scene, error, _ = render(args.exe, root, path, size, 1)
        assert scene and "".join(t["text"] for t in scene["text"]) == "Text", error
        assert any(a["id"] == "mark" for a in scene["anchors"]), tag
    write_case(path, '<p><a href="#mark">Go</a> <span id="mark">Target</span></p>')
    for scroll in (False, True):
        scene, error, _ = render(args.exe, root, path, size, 1, scroll)
        assert scene and not scene["warnings"], error
        assert any(a["href"] == "#mark" for a in scene["links"])
        assert any(a["id"] == "mark" for a in scene["anchors"])
    return {"selfClosingAnchor": "rendered", "pairedAnchor": "rendered",
            "inlineLinkDestination": "anchored"}


STYLED = {16: "flex", 17: "inline-block", 18: "gradient", 19: "background-image"}


def unstyled(n, body):
    """The same case without the property under test, padding kept."""
    keep = 'style="padding:12px"' if n >= 18 else ""
    return re.sub(r'style="[^"]*"', keep, body, count=1)


def counter_examples(args, root, bodies):
    """The detectors themselves must survive two counter-examples."""
    size = (360, 260)
    path, control = root / "counter.xhtml", root / "counter-control.xhtml"
    result = {}
    # 1. An unrelated warning (case 21, transform) must not hide a lost property.
    write_case(path, bodies[16] + bodies[21])
    scene, output, _ = render(args.exe, root, path, size, 1)
    assert any("transform" in w for w in scene["warnings"]), scene["warnings"]
    assert property_loss(output, output, scene["warnings"], "flex") == "silent"
    assert property_loss(output, output, scene["warnings"] + ["display: flex"], "flex") == "diagnosed"
    result["unrelatedWarning"] = "silent"
    for n, keyword in STYLED.items():
        write_case(path, bodies[n] + bodies[21])
        write_case(control, unstyled(n, bodies[n]) + bodies[21])
        scene, output, _ = render(args.exe, root, path, size, 1)
        plain, image, _ = render(args.exe, root, control, size, 1)
        assert scene and plain, n
        assert property_loss(output, image, scene["warnings"], keyword) == "applied", n
        result[f"{n}+21"] = "applied"
    # 2. Same link target, displaced hotspot. Start from a correct scene.
    write_case(path, bodies[25])
    scene, _, _ = render(args.exe, root, path, size, 1)
    assert scene["links"] and link_hotspots(scene) == ["ok"] * len(link_hotspots(scene))
    verdicts = {}
    # Move upwards, where the chapter has no other content to land on.
    shifts = {"withinTolerance": lambda l: -(l["height"] + LINK_TOLERANCE / 2),
              "beyondTolerance": lambda l: -(l["height"] + 2 * LINK_TOLERANCE),
              "offContent": lambda l: 400.0}
    for label, dy in shifts.items():
        moved = dict(scene, links=[dict(l, y=l["y"] + dy(l)) for l in scene["links"]])
        assert {l["href"] for l in moved["links"]} == {l["href"] for l in scene["links"]}
        verdicts[label] = sorted(set(link_hotspots(moved)))
    assert verdicts == {"withinTolerance": ["ok"], "beyondTolerance": ["review"], "offContent": ["dead"]}, verdicts
    # A dead hotspot with no diagnostic is a confirmed silent loss.
    assert not any("link" in w for w in scene["warnings"])
    result["linkHotspot"] = verdicts
    return result


def fixture(args, root, n, body, size):
    path = root / "test.xhtml"
    write_case(path, body)
    actual = probe(args.probe, path, 1, *size, FONT)
    assert not actual["fixed"] and not actual["plain"] and not actual["needsFonts"], actual
    assert actual["columns"] == (n in (11, 24)), actual
    assert actual["math"] == (n == 33) and actual["verticalRL"] == (n == 34), actual
    assert actual["verticalLR"] == (n == 35), actual
    assert actual["commands"], actual
    row = dict(case=n, size=size, reader=actual)
    for name in SURFACES:
        scene, output, row[name] = render(args.exe, root, path, size, 1, name == "scroll")
        assert scene is not None, output
        check_content(n, body, scene, source_text(scene))
        if n in APPROXIMATED:
            assert any(APPROXIMATED[n] in warning for warning in scene["warnings"]), scene["warnings"]
            row[name].update(status="diagnosed", reason=APPROXIMATED[n])
        else:
            assert not scene["warnings"], scene["warnings"]
        if n in STYLED:
            control = root / "control.xhtml"
            write_case(control, unstyled(n, body))
            plain, image, _ = render(args.exe, root, control, size, 1, name == "scroll")
            assert plain is not None and not plain["warnings"]
            assert property_loss(output, image, scene["warnings"], STYLED[n]) == "applied", (n, name)
        if name == "paged":
            check_pages(n, scene)
    row["differences"] = differences(row["paged"], row["scroll"])
    assert not row["differences"], row["differences"]
    return row


SURFACES = ("paged", "scroll")
CONTENT_KEYS = ("logicalText", "imageSources", "linkTargets", "anchorTargets")


def differences(paged, scroll):
    """Turning pages and scrolling have to show the same content."""
    return [k for k in CONTENT_KEYS if paged[k] != scroll[k]]


def chapter(args, root, path, spine, size):
    try:
        actual = probe(args.probe, path, spine, *size, FONT)
    except RuntimeError:
        # The client entry point threw: record it and keep the run going.
        actual = None
    row = dict(spine=spine, size=size, reader=actual)
    if actual and actual["fixed"]:
        row["classification"] = "fixed"
        return row
    for name in SURFACES:
        # Renderer messages can quote the book, so only the status is exported.
        _, _, row[name] = render(args.exe, root, path, size, spine, name == "scroll")
    paged, scroll = row["paged"], row["scroll"]
    if not actual or "error" in (paged["status"], scroll["status"]):
        row["classification"] = "error"
        return row
    row["differences"] = differences(paged, scroll)
    # An unrelated warning cannot explain away a missing anchor or image.
    if row["differences"] or paged["badLinks"] or scroll["badLinks"]:
        row["classification"] = "review"
    elif actual["plain"]:
        row["classification"] = "plain"
    elif paged["warnings"] or paged["missing"]:
        row["classification"] = "diagnosed"
    else:
        row["classification"] = "clean"
    return row


def summary(rows):
    out = {}
    for name in SURFACES:
        entries = [row[name] for row in rows if name in row]
        out[name] = dict(Counter(r["status"] for r in entries))
        for key in ("previewMs", "layoutMs", "restoreMs", "rssBytes"):
            samples = sorted(r[key] for r in entries if r.get(key) is not None and r["status"] != "error")
            if samples:
                out[name][key] = {"n": len(samples), "median": statistics.median(samples),
                                  "p95": samples[math.ceil(len(samples) * .95) - 1], "max": samples[-1]}
    out["fixedItems"] = sum(bool(r["reader"]) and r["reader"]["fixed"] for r in rows)
    out["reflowItems"] = len(rows) - out["fixedItems"]
    out["readerErrors"] = sum(r["reader"] is None for r in rows)
    out["plainItems"] = sum(bool(r["reader"]) and r["reader"]["plain"] > 0 for r in rows)
    return out


def corpus_summary(books, sizes):
    """Per viewport, the denominator is the locked reflowable chapter count."""
    out = []
    for size in sizes:
        rows = [c for b in books for c in b["chapters"] if c["size"] == size]
        counts = Counter(c["classification"] for c in rows)
        n = len(rows) - counts["fixed"]
        out.append(dict(size=size, chapters=len(rows), reflowable=n, counts=dict(counts),
                        rates={k: counts[k] / n if n else None for k in ("error", "review", "plain", "diagnosed")},
                        readerErrors=sum(c["reader"] is None for c in rows)))
    return out


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("--probe", type=Path)
    parser.add_argument("--epub", type=Path, action="append", default=[])
    parser.add_argument("--book-size", action="append", default=[],
                        help="viewport for --epub chapters, WxH; repeatable, default 390x640 and 720x960")
    parser.add_argument("--private", action="store_true",
                        help="account books: keep the full report local and also write an anonymous summary")
    parser.add_argument("--font", type=Path, action="append", default=[],
                        help="extra font after Source Serif 4, repeatable (CJK books need a CJK face)")
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    if any(":" in str(f) for f in args.font):
        parser.error("Font paths cannot contain ':'")
    EXTRA_FONTS[:] = [f.resolve() for f in args.font]
    try:
        args.book_size = [tuple(map(int, s.lower().split("x"))) for s in args.book_size] or BOOK_SIZES
    except ValueError:
        parser.error("--book-size takes WxH")
    if not __debug__:
        parser.error("Assertions are required")
    args.exe = args.exe.resolve()
    args.probe = args.probe or args.exe.with_name("reader-m0-probe" + args.exe.suffix)
    if args.out.suffix.lower() != ".json" or args.out.is_symlink():
        parser.error("Choose a JSON output file")
    if args.out.resolve() in {p.resolve() for p in [*args.epub, args.exe, args.probe, DOC]}:
        parser.error("Output cannot replace an input")
    info = dict(schema=2, host=platform.system(), arch=platform.machine(), inputs=INPUT_HASH,
                renderer=file_hash(args.exe), probe=file_hash(args.probe),
                font=file_hash(FONT), svg=file_hash(SVG),
                extraFonts=[dict(name=f.name, sha256=file_hash(f)) for f in EXTRA_FONTS])
    rows, books = [], []
    with TemporaryDirectory() as tmp:
        root = Path(tmp)
        shutil.copy(SVG, root)
        controls = anchor_controls(args, root)
        controls["counterExamples"] = counter_examples(args, root, {int(k): v for k, v in fixtures()})
        for size in SIZES:
            for k, body in fixtures():
                try:
                    rows.append(fixture(args, root, int(k), body, size))
                except Exception as exc:
                    raise RuntimeError(f"Case {k} at {size} failed") from exc
        for number, path in enumerate(args.epub, 1):
            count = probe(args.probe, path, "--count")
            chapters = []
            for size in args.book_size:
                for spine in range(1, count + 1):
                    try:
                        chapters.append(chapter(args, root, path, spine, size))
                    except Exception as exc:
                        raise RuntimeError(f"Book {number}, spine {spine} at {size} failed") from exc
            counts = dict(Counter(c["classification"] for c in chapters))
            per_size = [dict(size=size, counts=dict(Counter(c["classification"] for c in chapters
                                                          if c["size"] == size)),
                             summary=summary([c for c in chapters if c["size"] == size]))
                        for size in args.book_size]
            books.append(dict(book=number, sha256=file_hash(path), spineItems=count, counts=counts,
                              viewports=per_size, chapters=chapters))
            print(f"Book {number}: {count} spine items x {len(args.book_size)} viewports, {counts}")
    totals = summary(rows)
    viewports = [dict(size=size, summary=summary([r for r in rows if r["size"] == size]))
                 for size in SIZES]
    report = dict(environment=info, summary=totals, viewports=viewports, fixtures=rows, books=books,
                  anchorControls=controls)
    if books:
        report["corpus"] = corpus_summary(books, args.book_size)
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text(json.dumps(report, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    if args.private:
        # Shareable part of an account-library run: anonymous numbers and
        # counts only. No digests, paths, titles, text or renderer strings.
        public = dict(schema=2, private=True, environment={k: info[k] for k in ("host", "arch")},
                      corpus=report["corpus"],
                      books=[dict(book=b["book"], spineItems=b["spineItems"],
                                  viewports=[dict(size=v["size"], counts=v["counts"])
                                             for v in b["viewports"]]) for b in books])
        anonymous = args.out.with_name(args.out.stem + ".anonymous.json")
        anonymous.write_text(json.dumps(public, indent=2, sort_keys=True) + "\n", encoding="utf-8")
        print(f"Anonymous summary: {anonymous}")
    print(f"{len(rows)} case/viewports, paged={totals['paged']['rendered']} rendered, "
          f"{totals['paged'].get('diagnosed', 0)} approximated, {totals['plainItems']} plain")
    if any(b["counts"].get("error") for b in books):
        raise SystemExit("Corpus contains render errors. See JSON report.")


if __name__ == "__main__":
    main()
