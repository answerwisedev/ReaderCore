"""Embed the verified link geometry in a portable offline gallery."""

import json
from pathlib import Path
import sys


def generate(directory):
    template = Path(__file__).with_name("gallery.html").read_text(encoding="utf-8")
    data = json.loads((directory / "report.json").read_bytes())["chapters"]
    raw = json.dumps(data, ensure_ascii=False, separators=(",", ":")).replace("<", "\\u003c")
    (directory / "index.html").write_text(template.replace("/*CHAPTERS*/", raw), encoding="utf-8")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: gallery.py CHECK_OUTPUT")
    generate(Path(sys.argv[1]))
