"""Compare native EPUB Media Overlays timing and projected regions with the original book."""

from argparse import ArgumentParser
from hashlib import sha256
from io import BytesIO
import json
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
from xml.etree import ElementTree as ET
from zipfile import ZipFile

sys.dont_write_bytecode = True
from publication import AUDIO_SHA, END_MS, IDS, LINES, NAME, build


def require(ok, message):
    if not ok:
        raise AssertionError(message)


def digest(data):
    return sha256(data).hexdigest()


def save(out, path, data):
    if out:
        (out / path).write_bytes(data)
    return dict(path=path, sha256=digest(data))


def original(book):
    with ZipFile(BytesIO(book)) as archive:
        smil = ET.fromstring(archive.read("EPUB/post.smil"))
        chapter = ET.fromstring(archive.read("EPUB/post.xhtml"))
        audio = archive.read("EPUB/audio/post.mp3")
    require(digest(audio) == AUDIO_SHA, "EPUB narration differs from the fixture")
    text = {e.get("id"): "".join(e.itertext()) for e in chapter.iter() if e.get("id")}
    cues = []
    for i, par in enumerate(smil.findall(".//{*}par")):
        ref = par.find("{*}text").get("src")
        resource, fragment = ref.split("#")
        require(resource == "post.xhtml" and fragment == IDS[i] and text[fragment] == LINES[i], ref)
        timing = par.find("{*}audio")
        require(timing.get("src") == "audio/post.mp3", "Unexpected recording")
        def micros(name):
            h, m, seconds = timing.get(name).split(":")
            s, ms = seconds.split(".")
            return (((int(h)*60 + int(m))*60 + int(s))*1000 + int(ms))*1000
        start, end = micros("clipBegin"), micros("clipEnd")
        require(start == (END_MS[i-1]*1000 if i else 0) and end == END_MS[i]*1000, fragment)
        cues.append(dict(id=par.get("id"), fragment=fragment, text=text[fragment], startUs=start, endUs=end))
    require(len(cues) == len(LINES), "Incomplete SMIL")
    return audio, cues


def verify(scene, expected, reference, visible):
    overlay, order = scene["mediaOverlay"], scene["readingOrder"]
    require(overlay["href"] == "EPUB/post.smil" and overlay["durationUs"] == END_MS[-1]*1000, "Clock drift")
    groups = overlay["groups"]
    require([(g["id"], g["parent"], g["first"], g["last"]) for g in groups] ==
            [("", None, 0, 13), ("story", 0, 0, 13), ("walk", 1, 7, 8)], groups)
    require(groups[1]["types"] == ["chapter"] and groups[2]["fragment"] == IDS[7], groups)
    cues = overlay["cues"]
    require(len(cues) == len(order["speech"]) == len(expected), "Wrong number of narrated targets")
    source = {}
    for i, (cue, speech, target) in enumerate(zip(cues, order["speech"], expected)):
        start, end = target["startUs"], target["endUs"]
        require(cue["audio"] == dict(resource="EPUB/audio/post.mp3", beginUs=start, endUs=end) and
                cue["startUs"] == start and cue["durationUs"] == end-start, ("clock", cue))
        require(cue["id"] == target["id"] and cue["group"] == (2 if i == 7 else 1) and
                cue["resource"] == scene["chapter"] == "EPUB/post.xhtml" and
                cue["fragment"] == target["fragment"], ("binding", cue))
        require(cue["node"] and order["nodes"][cue["node"]-1]["id"] == target["fragment"], cue)
        require(speech["text"] == target["text"] and speech["ranges"] == cue["ranges"] and
                speech["highlights"] == cue["highlights"], ("source", speech, cue))
        stable = {key: value for key, value in cue.items() if key != "highlights"}
        require(reference.setdefault(i, stable) == stable, ("reflow changed the target", i))
        for r in cue["ranges"]:
            a, b = r["start"], r["end"]
            require(a[0] == b[0] and a[0] not in source and a[1] == 0 and
                    b[1] == len(target["text"].encode()), r)
            source[a[0]] = i
        for box in cue["highlights"]:
            for axis, size in (("x", "width"), ("y", "height")):
                require(0 <= box[axis] < box[axis]+box[size] <= scene[size]+.001, ("clip", box))
    # Independent check against painted command centers within each actual
    # page slice. Different layouts need not cut a sentence at the same word.
    seen = set()
    for t in scene["text"]:
        if t["node"] not in source or not t["text"].strip():
            continue
        i = source[t["node"]]
        for fragment in scene["fragments"]:
            s, d = fragment["source"], fragment["destination"]
            x = t["x"] + t["width"]/2 - s["x"]
            y = t["y"] + t["height"]/2 - s["y"]
            if not (0 <= x < s["width"] and 0 <= y < s["height"]):
                continue
            x, y = x+d["x"], y+d["y"]
            require(any(b["x"] <= x < b["x"]+b["width"] and b["y"] <= y < b["y"]+b["height"]
                        for b in cues[i]["highlights"]), ("wrong region", i, t["text"], x, y))
            key = (i, t["begin"], t["end"])
            require(key not in visible, ("duplicate word", key))
            visible.add(key)
            seen.add(i)
    require(seen == {i for i, c in enumerate(cues) if c["highlights"]}, ("extra region", seen))
    return sorted(seen)


def run(exe, book, work, out, expected, reference, strategy, width, font):
    prefix = f"{strategy}-{width}-{font}"
    png, report = work/"page.png", work/"page.json"
    args = [exe, book, "--mode", "reader", "--width", width, "--height", 500,
            "--font-size", font, "--output", png, "--json", report]
    args += ["--writing-mode", "horizontal-tb", "--paragraph", strategy]

    def render(*opts):
        png.unlink(missing_ok=True)
        report.unlink(missing_ok=True)
        result = subprocess.run(list(map(str, [*args, *opts])), capture_output=True, text=True, timeout=30)
        require(result.returncode == 0, (prefix, opts, result.returncode, result.stderr))
        data = json.loads(report.read_bytes())
        require(data["paragraphStrategy"] == strategy and not data["warnings"] and not data["missingGlyphs"],
                (prefix, data["warnings"]))
        return data, png.read_bytes()

    plain, image = render()
    require("mediaOverlay" not in plain and "readingOrder" not in plain, "Opt-in changed")
    cold, active = render("--media-overlay")
    require(active == image and plain["pages"] == cold["pages"], "Overlay collection changed the layout")
    pages, visible = [], set()
    for number in range(1, len(plain["pages"])+1):
        scene, pixels = render("--media-overlay", "--cache-replay", "--resume", "--page", number)
        require(scene["cacheBytes"] > 0 and scene["resumes"] > 0 and scene["page"] == number and
                scene["pages"] == plain["pages"], ("resume", prefix, number))
        if number == 1:
            require(pixels == active and scene["mediaOverlay"] == cold["mediaOverlay"], "Cache replay changed cues")
        current = verify(scene, expected, reference, visible)
        stem = f"{prefix}-{number}"
        pages.append(dict(page=number, cues=current, image=save(out, stem+".png", pixels),
                          report=save(out, stem+".json", report.read_bytes())))
    for i, cue in enumerate(expected):
        raw = cue["text"].encode()
        covered = bytearray(len(raw))
        for j, a, b in visible:
            if i == j:
                covered[a:b] = b"1"*(b-a)
        require(all(covered[k] or raw[k] == 32 for k in range(len(raw))), (prefix, "missing source bytes", i))
    if width == 360 and font == 26:
        require(sum(7 in p["cues"] for p in pages) >= 2, "Long sentence should cross pages")
    return dict(strategy=strategy, width=width, height=500, fontSize=font, pages=pages)


def gallery(out, summary):
    views = []
    for p in summary["profiles"]:
        pages = []
        for item in p["pages"]:
            overlay = json.loads((out/item["report"]["path"]).read_bytes())["mediaOverlay"]
            pages.append(dict(src=item["image"]["path"], boxes=[c["highlights"] for c in overlay["cues"]]))
        views.append({**p, "pages":pages})
    payload = dict(book=NAME, audio=summary["audio"]["path"], cues=summary["cues"], views=views)
    template = Path(__file__).with_name("gallery.html").read_text(encoding="utf-8")
    (out/"index.html").write_text(template.replace("/*DATA*/", json.dumps(payload).replace("<", r"\u003c")),
                                  encoding="utf-8")


def check(exe, work, out):
    binary = digest(exe.read_bytes())
    data = build()
    require(data == build(), "Non-reproducible EPUB")
    audio, expected = original(data)
    if out:
        out.mkdir(parents=True, exist_ok=True)
    book = work/NAME
    book.write_bytes(data)
    reference = {}
    profiles = [run(exe, book, work, out, expected, reference, strategy, w, f)
                for strategy in ("greedy", "optimized") for w in (360, 640) for f in (18, 26)]
    require(digest(exe.read_bytes()) == binary, "Renderer changed during the check")
    # Use the verified native clock for playback. This recording happens to
    # be continuous and begins at zero. Other SMILs can jump between tracks.
    cues = [dict(text=target["text"], fragment=reference[i]["fragment"],
                 startUs=reference[i]["startUs"], endUs=reference[i]["startUs"]+reference[i]["durationUs"])
            for i, target in enumerate(expected)]
    if out:
        summary = dict(rendererSHA256=binary, book=save(out, NAME, data), audio=save(out, "post.mp3", audio),
                       cues=cues, profiles=profiles)
        (out/"report.json").write_text(json.dumps(summary, indent=2)+"\n", encoding="utf-8")
        gallery(out, summary)
    print("Verified 13 timed passages across", len(profiles), "layouts and",
          sum(len(p["pages"]) for p in profiles), "pages including reflow, cache replay and visible text")


if __name__ == "__main__":
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("--out", type=Path)
    args = parser.parse_args()
    with TemporaryDirectory() as tmp:
        check(args.exe.resolve(), Path(tmp), args.out)
