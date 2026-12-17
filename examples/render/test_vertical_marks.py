"""Check contextual punctuation against each font's own GPOS alternatives."""

from pathlib import Path
import sys
from tempfile import TemporaryDirectory

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[2] / "conformance"
sys.path.insert(0, str(ROOT / "experiments"))
from check import render, require
from test_paint import read_png


def verify(exe, work, lang, font, mode, strategy, size):
    path = work / "marks.xhtml"

    def run(content, height):
        path.write_text(f"""<html lang="{lang}"><head><style>
          html {{ writing-mode:{mode} }}
          body,p {{ font:{size}px/2 serif; margin:0; padding:0 }}
          .full {{ text-spacing-trim:space-all }}
          .off {{ font-feature-settings:"vhal" 0 }}
          .half {{ font-feature-settings:"vhal" 1 }}
          </style></head><body>{content}</body></html>""", encoding="utf-8")
        scene = render(exe, path, 1, 8 * size, height, "--paragraph", strategy, "--font", font,
                       "--cache-replay", "--resume")
        require(not scene["warnings"] and scene["cacheBytes"] and len(scene["pages"]) == 1, scene["warnings"])
        return scene["text"]

    marks = "「『海』」「海。」"
    cells = run("".join(f'<p class="{name}">{marks}</p>' for name in ("auto", "full", "off", "half")),
                len(marks) * size)
    auto, full, off, half = (cells[i:i+len(marks)] for i in range(0, len(cells), len(marks)))
    pixel = read_png(work / "report.png")

    def ink(cell):
        x, y, width, height = (int(cell[k]) for k in ("x", "y", "width", "height"))
        return sum(pixel(u, v)[0] < 128 for u in range(x, x+width) for v in range(y, y+height))

    def metrics(cell):
        return cell["text"], cell["height"], cell["runs"]

    cursor = 0
    for i, cell in enumerate(auto):
        compressed = i in (1, 3, 5, 7)
        reference = (half if compressed else full)[i]
        require(metrics(cell) == metrics(reference), f"Wrong vertical feature at {i}")
        require(metrics(full[i]) == metrics(off[i]), "Ignored explicit feature setting")
        require(cell["axis"] == "upright" and cell["y"] == cursor, "Overlapping or detached boxes")
        require((cell["height"] < full[i]["height"]) == compressed, "Unexpected advance")
        # Same binary, font, glyph and integral translation. Only blank
        # space can disappear. No platform-specific ink values are pinned.
        require(ink(cell) == ink(full[i]) > 0, f"Clipped punctuation at {i}")
        cursor += cell["height"]

    for pair, index in (("「『", 1), ("』」", 3), ("」「", 5), ("。」", 7)):
        # Derive the fit threshold from the font. A narrower line breaks
        # the pair, so both glyphs must recover the untrimmed metrics.
        fit = int(full[index]["height"] + half[index]["height"])
        adjacent = run(f"<p>{pair}</p>", fit)
        split = run(f"<p>{pair}</p>", fit - 1)
        require(len(adjacent) == len(split) == 2, "Lost marks at the break")
        require(adjacent[0]["x"] == adjacent[1]["x"] and sum(t["height"] for t in adjacent) == fit,
                "Planner failed to account for the font adjustment")
        require(split[0]["x"] != split[1]["x"] and all(t["height"] == size and not t["y"] for t in split),
                "Cross-line punctuation retained contextual adjustment")


if __name__ == "__main__":
    with TemporaryDirectory() as tmp:
        for lang, code, size in (("ja", "JP", 32), ("zh-Hans", "SC", 44)):
            font = ROOT / f"experiments/fonts/Field{code}-Regular.otf"
            for mode in ("vertical-rl", "vertical-lr"):
                for strategy in ("greedy", "optimized"):
                    verify(Path(sys.argv[1]).resolve(), Path(tmp), lang, font, mode, strategy, size)
    print("Verified contextual vertical punctuation, ink and line breaks with two CJK fonts.")
