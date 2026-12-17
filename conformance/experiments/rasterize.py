"""Regenerate the bitmap plate from the original SVG with the reference renderer."""

from pathlib import Path
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: rasterize.py /path/to/reader-render")
    images = Path(__file__).resolve().parent / "images"
    source = images / "beacon.svg"
    svg = ET.parse(source).getroot()
    w, h = svg.attrib["width"], svg.attrib["height"]
    with tempfile.TemporaryDirectory() as tmp:
        doc = Path(tmp) / "plate.xhtml"
        (doc.parent / source.name).write_bytes(source.read_bytes())
        doc.write_text(f'<!DOCTYPE html><html xmlns="http://www.w3.org/1999/xhtml"><head>'
                       f'<title>Source plate</title><style>body {{ margin:0 }} img {{ display:block }}'
                       f'</style></head><body><img src="{source.name}" width="{w}" height="{h}" '
                       f'alt="Beacon"/></body></html>', encoding="utf-8")
        out = doc.with_suffix(".png")
        subprocess.run([sys.argv[1], doc, "--continuous", "--width", w, "--height", h,
                        "--output", out], check=True)
        (images / "beacon.png").write_bytes(out.read_bytes())
