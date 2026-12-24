#!/usr/bin/env python3
"""Offline static WPT pilot. Only reviewed files in wpt.json may be opened."""
import argparse
from functools import lru_cache
from hashlib import sha256
from html.parser import HTMLParser
import json
from pathlib import Path
import posixpath
import re
import subprocess
import sys
from tempfile import TemporaryDirectory

sys.dont_write_bytecode = True
from baseline import ROOT, FONT

sys.path.insert(0, str(ROOT / "examples/render"))
from test_paint import read_png


def tolerance(value):
    # A single number is exact. E.g. 2;3 does not allow 0;0.
    limits = {}
    names = ("maxDifference", "totalPixels")
    for name, part in zip(names, value.split(";")):
        key, _, spec = part.rpartition("=")
        key = key.strip() or name
        match = re.fullmatch(r"(\d+)(?:-(\d+))?", spec.strip())
        if not match or key not in names or key in limits:
            raise ValueError("Invalid fuzzy declaration")
        lo = int(match[1])
        hi = int(match[2] or match[1])
        if lo > hi:
            raise ValueError("Inverted fuzzy range")
        limits[key] = range(lo, hi + 1)
    if len(limits) != 2 or value.count(";") != 1:
        raise ValueError("Expected two fuzzy limits")
    return limits[names[0]], limits[names[1]]


class References(HTMLParser):
    def __init__(self, source):
        super().__init__()
        self.links = []
        self.fuzzy = {}
        self.feed(source)
        self.close()

    def handle_starttag(self, tag, attrs):
        a = dict(attrs)
        if tag == "link" and a.get("rel") in ("match", "mismatch"):
            self.links.append((a["rel"], a["href"]))
        if tag == "meta" and a.get("name") == "fuzzy":
            target, _, value = a["content"].rpartition(":")
            self.fuzzy[target] = tolerance(value)
        if tag in ("script", "canvas", "img") or a.get("rel") == "stylesheet":
            raise ValueError("External resources and dynamic tests require another host")

    def accepts(self, href, maximum, pixels):
        channels, count = self.fuzzy.get(href, self.fuzzy.get("", (range(1), range(1))))
        return maximum in channels and pixels in count


def evaluate(key, documents, compare, stack=()):
    if key in stack:
        raise ValueError("Cyclic reference")
    doc = documents[key]
    matches, mismatches = [], []
    for relation, href in doc.links:
        target = posixpath.normpath(posixpath.join(posixpath.dirname(key), href)).lstrip("/")
        if target not in documents:
            raise ValueError("Unpinned reference")
        # Render failures propagate. In particular they cannot satisfy mismatch.
        same = doc.accepts(href, *compare(key, target))
        chain = evaluate(target, documents, compare, (*stack, key))
        if relation == "match":
            matches.append(same and chain)
        else:
            mismatches.append(not same and chain)
    return (not matches or any(matches)) and all(mismatches)


def rgb_delta(left, right, width=800, height=600):
    maximum = pixels = 0
    for y in range(height):
        for x in range(width):
            a, b = left(x, y), right(x, y)
            if a[:3] != b[:3]:
                pixels += 1
                maximum = max(maximum, *(abs(a[i] - b[i]) for i in range(3)))
    return maximum, pixels


class Unavailable(Exception):
    pass


def run(exe, inputs, documents, cases):
    @lru_cache(maxsize=None)
    def paint(key):
        with TemporaryDirectory() as tmp:
            src = Path(tmp) / "input.html"
            src.write_bytes(inputs[key])
            png, report = src.with_suffix(".png"), src.with_suffix(".json")
            cmd = [exe, src, "--width", "800", "--height", "600", "--font", FONT,
                   "--output", png, "--json", report]
            result = subprocess.run(cmd, capture_output=True, timeout=30)
            if result.returncode:
                raise RuntimeError(f"Failed to render {key} (exit {result.returncode})")
            data = json.loads(report.read_bytes())
            if len(data["pages"]) != 1 or data["missingGlyphs"]:
                raise Unavailable("invalid-viewport-or-font")
            return read_png(png), len(data["warnings"])

    rows = []
    for case in cases:
        checks = []

        def compare(a, b):
            left, wa = paint(a)
            right, wb = paint(b)
            delta = rgb_delta(left, right)
            checks.append(dict(source=a, reference=b, maxDifference=delta[0],
                               totalPixels=delta[1], warnings=[wa, wb]))
            return delta

        try:
            if not documents[case].links:
                raise ValueError(f"No reference for {case}")
            status = "match" if evaluate(case, documents, compare) else "different"
        except Unavailable as error:
            status = str(error)
        rows.append(dict(case=case, status=status, comparisons=checks))
    return rows


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("checkout", type=Path)
    args = parser.parse_args()
    manifest = json.loads(Path(__file__).with_name("wpt.json").read_bytes())
    inputs = {}
    for name, expected in manifest["sha256"].items():
        data = (args.checkout / name).read_bytes()
        if sha256(data).hexdigest() != expected:
            raise ValueError(f"WPT input changed: {name}")
        inputs[name] = data
    docs = {key: References(data.decode()) for key, data in inputs.items()}
    result = {"revision": manifest["revision"]}
    result["cases"] = run(args.exe.resolve(), inputs, docs, manifest["cases"])
    print(json.dumps(result, indent=2))


if __name__ == "__main__":
    main()
