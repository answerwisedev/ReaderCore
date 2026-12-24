"""Probe SMIL bindings and rendered targets in the pinned W3C Media Overlays books.

Use --fixtures with a checkout, a tests directory or a previous run's fixtures
directory for offline runs. Keep --out outside the source tree. This checks the
CLI's observable data, without playing the recordings or synthesizing speech.
"""

from argparse import ArgumentParser
from concurrent.futures import ThreadPoolExecutor
from decimal import Decimal
from hashlib import sha256
import json
from pathlib import Path
import posixpath
import re
import subprocess
import sys
import time
from urllib.request import urlopen
from xml.etree import ElementTree as ET
from zipfile import ZipFile, ZipInfo

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "examples/render"))
from test_paint import read_png


COMMIT = "41a08f90ec71ae3d57bce69f1c69949f884bdca5"
DIGEST = "94d4ad339d73faa54e845caced4eff12ccb732b9b176f17035481aeeccdcd91b"
SOURCE = f"https://github.com/w3c/epub-tests/tree/{COMMIT}/tests"
EPUB = "{http://www.idpf.org/2007/ops}"
LIMIT = 10 * 1024 * 1024


def require(condition, message):
    if not condition:
        raise AssertionError(message)


def fetch(url):
    for attempt in range(3):
        try:
            with urlopen(url, timeout=45) as response:
                data = response.read(LIMIT)
                require(0 < len(data) < LIMIT, f"Unexpected resource size for {url}")
                return data
        except OSError:
            if attempt == 2:
                raise
            time.sleep(attempt + 1)


def download():
    url = f"https://api.github.com/repos/w3c/epub-tests/git/trees/{COMMIT}?recursive=1"
    tree = json.loads(fetch(url))
    require(tree["sha"] == COMMIT and not tree["truncated"], "Wrong revision or incomplete tree")
    # Several books reference byte-identical recordings. Fetch each blob once.
    groups = {}
    for item in tree["tree"]:
        path = item["path"]
        if path.startswith("tests/mol-") and item["type"] == "blob":
            require(".." not in path and item["size"] < LIMIT, f"Invalid fixture {path}")
            groups.setdefault(item["sha"], []).append(path[6:])
    require(len(groups) == 115, "Unexpected W3C fixture inventory")
    base = f"https://raw.githubusercontent.com/w3c/epub-tests/{COMMIT}/tests"
    files = {}
    with ThreadPoolExecutor(6) as pool:
        jobs = pool.map(fetch, [f"{base}/{paths[0]}" for paths in groups.values()])
        for paths, data in zip(groups.values(), jobs):
            files.update(dict.fromkeys(paths, data))
    return files


def prepare(out, fixtures):
    root = fixtures or out / "fixtures"
    if not fixtures or (root / "tests").is_dir():
        root = root / "tests"
    local = fixtures is not None or root.is_dir()
    if local:
        files, blobs = {}, {}
        for file in root.glob("mol-*/**/*"):
            if file.is_file() and not file.name.startswith("."):
                require(file.stat().st_size < LIMIT, f"Oversized fixture {file}")
                data = file.read_bytes()
                files[file.relative_to(root).as_posix()] = blobs.setdefault(sha256(data).digest(), data)
    else:
        files = download()
    # The digest covers every path relative to tests/ in lexical order,
    # a NUL delimiter, and the raw SHA-256 digest of the corresponding file.
    digest = sha256()
    for path in sorted(files):
        digest.update(path.encode() + b"\0" + sha256(files[path]).digest())
    require(digest.hexdigest() == DIGEST, f"Fixture mismatch for {COMMIT}: {digest.hexdigest()}")
    if not local:
        for path, data in files.items():
            dest = root / path
            dest.parent.mkdir(parents=True, exist_ok=True)
            dest.write_bytes(data)
    books = out / "books"
    books.mkdir(exist_ok=True)
    for name in sorted({path.split("/")[0] for path in files}):
        book = books / (name + ".epub")
        paths = [p for p in files if p.startswith(name + "/")]
        with ZipFile(book, "w") as archive:
            for path in sorted(paths, key=lambda p: (not p.endswith("/mimetype"), p)):
                archive.writestr(ZipInfo(path.split("/", 1)[1]), files[path])
        yield book


def microseconds(value):
    if value is None:
        return None
    hours, minutes, seconds = value.split(":")
    return int((int(hours) * 3600 + int(minutes) * 60 + Decimal(seconds)) * 1_000_000)


def resolve(base, href):
    return posixpath.normpath(posixpath.join(posixpath.dirname(base), href))


def expected_overlay(archive, href):
    """Read the test books' SMIL directly, independent of CLI timing and order."""
    document = ET.fromstring(archive.read(href))
    cues, groups = [], []

    def visit(element, parent):
        par = element.tag.endswith("}par")
        ref = element.find("{*}text").get("src") if par else element.get(EPUB + "textref")
        resource, fragment = (None, None)
        if ref:
            path, _, fragment = ref.partition("#")
            resource = resolve(href, path)
        item = dict(id=element.get("id", ""), resource=resource, fragment=fragment,
                    types=element.get(EPUB + "type", "").split())
        if par:
            audio = element.find("{*}audio")
            clip = None
            if audio is not None:
                path = resolve(href, audio.get("src"))
                require(archive.getinfo(path).file_size > 0, f"Empty recording {path}")
                clip = dict(resource=path, beginUs=microseconds(audio.get("clipBegin", "0:00:00")),
                            endUs=microseconds(audio.get("clipEnd")))
            cues.append(dict(item, group=parent, audio=clip))
        else:
            index = len(groups)
            groups.append(dict(item, parent=parent, first=len(cues)))
            for child in element:
                visit(child, index)
            groups[index]["last"] = len(cues)

    visit(document.find("{*}body"), None)
    # The CLI has no decoder. An open-ended clip or a TTS step ends the
    # known prefix even when the package declares a publication duration.
    elapsed = 0
    for cue in cues:
        audio = cue["audio"]
        duration = None
        if audio and audio["endUs"] is not None:
            duration = audio["endUs"] - audio["beginUs"]
        cue.update(startUs=elapsed, durationUs=duration)
        elapsed = None if elapsed is None or duration is None else elapsed + duration
    return groups, cues, elapsed


def check_svg(sheet, target, cue, pixel):
    """The two SVG books position text with translated groups and a 5px imported font."""
    require(not cue["ranges"], "A single SVG drawing must not invent DOM text offsets")
    move = re.fullmatch(r"translate\((\d+),(\d+)\)", target.get("transform"))
    require(move is not None, "Missing translated SVG group")
    tx, ty = map(float, move.groups())
    scale, dest = sheet["scale"], sheet["destination"]
    previous = None
    top = min(b["y"] for b in cue["highlights"])
    bottom = max(b["y"] + b["height"] for b in cue["highlights"])
    require(top >= dest["y"] + (ty - 7) * scale, "Highlight extends above the SVG group")
    for text in target.findall("{*}text"):
        x = dest["x"] + scale * (tx + float(text.get("x")))
        baseline = dest["y"] + scale * (ty + float(text.get("y")))
        # The projected group must cover the first word on each line, with
        # dark text actually visible there against the light gray pattern.
        require(any(b["x"] <= x + 2 * scale <= b["x"] + b["width"] and
                    b["y"] <= baseline - 2 * scale <= b["y"] + b["height"]
                    for b in cue["highlights"]), f"SVG group misses a line in {cue['fragment']}")
        columns = range(round(x), round(x + 25 * scale))
        def ink(y):
            return any(max(pixel(col, y)[:3]) < 135 for col in columns)

        require(any(ink(row) for row in range(round(baseline - 4 * scale), round(baseline))),
                "No visible SVG text at the authored baseline")
        if previous is not None:
            # Losing @import style.css makes the lines overlap and run off the page.
            require(any(not ink(row) for row in range(round(previous + .8 * scale),
                                                     round(baseline - 3.6 * scale))), "Overlapping SVG rows")
        previous = baseline
    require(bottom <= previous + 4 * scale, "Highlight extends below the SVG group")


def compare(archive, sheet, href, image):
    overlay = sheet["mediaOverlay"]
    groups, expected, duration = expected_overlay(archive, href)
    require(overlay["href"] == href and overlay["groups"] == groups, "SMIL path or group order changed")
    require(overlay["durationUs"] == duration, "Incorrect SMIL timeline duration")
    require(len(overlay["cues"]) == len(expected), "Missing or extra SMIL cues")
    root = ET.fromstring(archive.read(sheet["chapter"]))
    reading = sheet["readingOrder"]
    pixel = read_png(image) if sheet["chapter"].endswith(".svg") else None
    matched = []
    for cue, source in zip(overlay["cues"], expected):
        require({k: cue[k] for k in source} == source, f"SMIL cue mismatch for {source}")
        if source["resource"] != sheet["chapter"]:
            require(cue["node"] is None and not cue["ranges"] and not cue["highlights"],
                    "Cross-document target attached to the wrong chapter")
            continue
        fragment = source["fragment"]
        target = root.find(f".//*[@id='{fragment}']")
        require(target is not None, f"Missing fixture element {fragment}")
        require(cue["node"] and reading["nodes"][cue["node"] - 1]["id"] == fragment,
                f"Wrong reading node for {fragment}")
        require(cue["highlights"] and all(b["width"] > 0 and b["height"] > 0 and b["x"] >= -.01
                and b["y"] >= -.01 and b["x"] + b["width"] <= 960.01
                and b["y"] + b["height"] <= 1280.01 for b in cue["highlights"]),
                f"Missing highlight for {fragment}")
        if pixel:
            check_svg(sheet, target, cue, pixel)
        else:
            steps = [s for s in reading["speech"] if any(r in cue["ranges"] for r in s["ranges"])]
            words = "".join(step["text"] for step in steps)
            require(words and "".join(words.split()) == "".join("".join(target.itertext()).split()),
                    f"Reading ranges differ from source text for {fragment}")
            for field in ("ranges", "highlights"):
                require(cue[field] == [value for step in steps for value in step[field]],
                        f"Overlay and speech disagree on {field} for {fragment}")
        matched.append(fragment)
    require(matched, "No local SMIL targets")
    return dict(overlay=href, matched=matched, cues=len(expected), durationUs=duration,
                audio=sorted({c["audio"]["resource"] for c in expected if c["audio"]}),
                textOnly=sum(c["audio"] is None for c in expected))


def inspect(exe, out, book, result):
    with ZipFile(book) as archive:
        package = ET.fromstring(archive.read("EPUB/package.opf"))
        manifest = {item.get("id"): item for item in package.findall(".//{*}item")}
        for spine, ref in enumerate(package.findall(".//{*}itemref"), 1):
            item = manifest[ref.get("idref")]
            if "media-overlay" not in item.attrib:
                continue
            href = "EPUB/" + manifest[item.get("media-overlay")].get("href")
            name = f"{book.stem}-{spine}"
            image, report = out / (name + ".png"), out / (name + ".json")
            image.unlink(missing_ok=True)
            report.unlink(missing_ok=True)
            args = [exe, book, "--spine", str(spine), "--width", "960", "--height", "1280", "--cache-replay"]
            if book.stem == "mol-navigation":
                args += ["--navigation"]
            run = subprocess.run([*args, "--media-overlay", "--json", report, "--output", image],
                                 capture_output=True, text=True, timeout=30)
            require(not run.returncode, run.stderr or f"Renderer exited {run.returncode}")
            scene = json.loads(report.read_bytes())
            sheet, = scene["pages"] if scene.get("layoutEngine") == "fixed" else [scene]
            require(sheet["chapter"] == "EPUB/" + item.get("href") and sheet["cacheBytes"], "Wrong chapter")
            require(image.read_bytes().startswith(b"\x89PNG\r\n\x1a\n"), "Missing PNG")
            info = compare(archive, sheet, href, image)
            result["views"].append(dict(info, spine=spine, report=report.name, image=image.name))
            if book.stem == "mol-navigation":
                entry = scene["navigation"]["toc"][spine - 1]
                require(entry["resource"] == sheet["chapter"] and entry["spines"] == [spine],
                        "Navigation and overlay spine disagree")
            if book.stem == "mol-ignore":
                # The upstream test applies to systems without overlay support.
                plain = out / "without-overlay.png"
                subprocess.run([*args, "--output", plain], check=True, capture_output=True, timeout=30)
                require(plain.read_bytes() == image.read_bytes(), "Overlay report changed the underlying page")
                result["observation"] = "control"
    require(result["views"], "No media overlay in fixture")


def main():
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--fixtures", type=Path, help="Read existing W3C sources offline")
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    binary = sha256(args.exe.read_bytes()).hexdigest()
    results = []
    for book in prepare(args.out, args.fixtures):
        entry = dict(book=book.stem, observation="mapped", views=[])
        try:
            inspect(args.exe.resolve(), args.out, book, entry)
        except (AssertionError, KeyError, IndexError, ValueError, TypeError, OSError, subprocess.SubprocessError) as err:
            entry.update(observation="fail", reason=str(err))
        results.append(entry)
        print(entry["observation"], entry["book"], entry.get("reason", "").strip(), flush=True)
    scope = ("Checks SMIL order, clip attributes, chapter bindings, reading targets and visible boxes. "
             "Real-time playback, decoder end clipping, voice output, CSS during playback and automatic "
             "navigation require host testing. These observations do not establish W3C conformance.")
    require(sha256(args.exe.read_bytes()).hexdigest() == binary, "Renderer changed during verification")
    report = dict(source=SOURCE, sha256=DIGEST, rendererSHA256=binary,
                  scope=scope, observations=results)
    (args.out / "results.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(scope)
    return int(any(r["observation"] == "fail" for r in results))


if __name__ == "__main__":
    raise SystemExit(main())
