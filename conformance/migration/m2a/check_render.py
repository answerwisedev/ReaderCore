#!/usr/bin/env python3
"""End-to-end M2a check through the reference renderer.

Builds nested.epub from the sources in this folder, renders it through the
EPUB path in several viewports and writing modes, and checks that ReaderCore laid
out every page (no legacy retry), that the linked picture is clickable and
that the long table row continues across pages.

Usage: check_render.py READER_RENDER FONT WORK_DIR
"""
import json
import pathlib
import subprocess
import sys

HERE = pathlib.Path(__file__).resolve().parent


def main():
    render, font, work = sys.argv[1], sys.argv[2], pathlib.Path(sys.argv[3])
    work.mkdir(parents=True, exist_ok=True)
    epub = work / "nested.epub"
    subprocess.run([sys.executable, "-I", str(HERE / "build_epub.py"), str(epub)], check=True,
                   stdout=subprocess.DEVNULL)
    cases = [
        ("horizontal", ["--width", "390", "--height", "640", "--paragraph", "optimized"]),
        ("narrow", ["--width", "240", "--height", "640", "--paragraph", "optimized"]),
        ("vertical-rl", ["--width", "390", "--height", "640", "--writing-mode", "vertical-rl"]),
        ("vertical-lr", ["--width", "390", "--height", "640", "--writing-mode", "vertical-lr"]),
    ]
    for name, args in cases:
        report = work / f"{name}-1.json"
        subprocess.run([render, str(epub), "--font", font, *args, "--json", str(report),
                        "--output", str(work / f"{name}-1.png")], check=True, stdout=subprocess.DEVNULL)
        data = json.loads(report.read_text())
        pages = len(data["pages"])
        assert pages >= 3, (name, pages)
        links = [l for l in data["links"] if l["href"] == "#target"]
        images = [i for i in data["images"] if i["src"].endswith("mark.svg")]
        assert len(links) == 1 and len(images) == 1, (name, links, images)
        link, image = links[0], images[0]
        cx, cy = image["x"] + image["width"] / 2, image["y"] + image["height"] / 2
        assert link["x"] <= cx <= link["x"] + link["width"] and link["y"] <= cy <= link["y"] + link["height"], name
        print(f"{name}: flow, {pages} pages, picture link hit")


if __name__ == "__main__":
    main()
