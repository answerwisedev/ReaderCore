"""Build bilingual reading specimens and verify vertical letterforms offline."""

from argparse import ArgumentParser
from hashlib import sha256
import json
from pathlib import Path
import shutil
import sys
from tempfile import TemporaryDirectory

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
sys.path[:0] = [str(HERE.parent / "experiments"), str(HERE.parent / "typography"),
                str(HERE.parents[1] / "examples/render")]
from check import COAST, STATION, build, render, require
from source_map import mapped
from test_vertical_combined import check_cells, check_ruby


TEXT = {
    "zh": """<h1>潮线手记</h1>
<p>北堤，<span>06</span>：<span>35</span></p>
<p>渡船靠岸时，港口的大钟刚敲过六下。</p>
<p>阿宁问：「『潮线手记』是你写的？」</p>
<p>「是。」我翻开绿色封皮的航海日志。</p>
<p>照片编号是<span>RC</span>-<span>27</span>。沙地上有一道弯弯的黑线，到了画面边缘忽然折向海里。</p>
<p>南湾，<span>17</span>：<span>20</span></p>""",
    "ja": """<h1>海辺の駅</h1>
<p><span>2026</span>年<span>4</span>月<span>12</span>日</p>
<p>母と二人で<ruby>海<rt>うみ</rt>辺<rt>べ</rt></ruby>の駅に降りた。</p>
<p>「『海辺の駅』の始発は<span>07</span>時<span>12</span>分。」</p>
<p>母が持ってきた切符には、青いインクで<span>RC</span>-<span>27</span>とだけ印刷されていた。</p>
<p>朝の光が、線路の上まで伸びていた。</p>
<p>遠くの<ruby class="under">防<rt>ぼう</rt>波<rt>は</rt>堤<rt>てい</rt></ruby>の上に小鳥がとまっていた。</p>""",
}
GROUPS = {"zh": ["06", "35", "RC", "27", "17", "20"], "ja": ["2026", "4", "12", "07", "12", "RC", "27"]}
SHEETS = {"zh": (COAST, "coast", '"Field SC", "Source Serif 4"'), "ja": (STATION, "fonts", '"Field JP"')}
MODES = ("vertical-rl", "vertical-lr", "horizontal-tb")
WIDTH, HEIGHT = 472, 648


def chapter(key, composed):
    book, sheet, family = SHEETS[key]
    style = """span { text-combine-upright:all }
    .under { ruby-position:under }""" if composed else """
    body { text-spacing-trim:space-all }
    ruby { ruby-align:center }"""
    return f"""<!DOCTYPE html>
<html xmlns="http://www.w3.org/1999/xhtml" lang="{book.lang}" xml:lang="{book.lang}">
<head><title>{book.title}</title>
<link rel="stylesheet" type="text/css" href="../styles/{sheet}.css"/>
<style>
    html {{ writing-mode:vertical-rl }}
    body {{ font:28px/1.65 {family}, serif; color:#1b3438; margin:28px }}
    h1 {{ font-size:1.32em; font-weight:normal; color:#096558; margin:0 }}
    p {{ margin:0 }}
    span {{ color:#a53b28 }}
    rt {{ font-size:.5em; color:#096558 }}
    {style}
</style></head>
<body>
{TEXT[key]}
</body></html>""".encode()


def run(exe, work, out):
    rows = []
    for key, (book, _, _) in SHEETS.items():
        original = None
        quote = work / f"{key}.quote"
        for composed in (False, True):
            data = chapter(key, composed)
            path = work / (key + ("-styled" if composed else "-plain") + ".epub")
            path.write_bytes(build(book, chapters={book.spine[0]: data}))
            if out:
                shutil.copyfile(path, out / path.name)
            for mode in MODES:
                width, height = (HEIGHT, WIDTH) if mode == 'horizontal-tb' else (WIDTH, HEIGHT)
                args = (exe, path, 1, width, height, "--writing-mode", mode, "--paragraph", "optimized")
                scene = render(*args, "--cache-replay", "--resume")
                require(scene["writingMode"] == mode and scene["cacheBytes"] and not scene["warnings"], mode)
                require(len(scene["pages"]) == 1 and not scene["pages"][0]["forced"], (path.stem, mode, scene["pages"]))
                nodes = mapped(scene, data)
                original = original or nodes
                require(nodes == original, "Changed source map")
                vertical = mode != "horizontal-tb"
                if composed:
                    check_cells(scene, GROUPS[key])
                    check_ruby(scene, data)
                else:
                    require(not any(t["axis"] == "combined" for t in scene["text"]), "Unexpected combination")
                trimmed = [t["text"] for t in scene["text"] if t["text"] in "。「」『』？" and
                           t["axis"] == "upright" and t["height"] < t["size"]]
                require(bool(trimmed) == (composed and vertical), (path.stem, mode, trimmed))
                name = f"{path.stem}-{mode}.png"
                if out:
                    shutil.copyfile(work / "report.png", out / name)
                flags = ("--load-quote", quote) if quote.exists() else ("--highlight", "27", "--save-quote", quote)
                selected = render(*args, *flags)
                if not composed and mode == MODES[0]:
                    saved = selected["selection"]
                require(selected["selection"] == saved and selected["text"] == scene["text"], "Selection moved")
                rows.append(dict(image=name, book=path.name, mode=mode, width=width, height=height, cells=sum(
                    t["axis"] == "combined" for t in scene["text"]), trimmed=trimmed, nodes=len(nodes)))
    if out:
        report = dict(renderer=sha256(exe.read_bytes()).hexdigest(), cases=rows)
        (out / "report.json").write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
        shutil.copyfile(HERE / "gallery.html", out / "index.html")
    print(f"{len(rows)} specimens, {sum(row['cells'] for row in rows)} combined cells, "
          f"{sum(len(row['trimmed']) for row in rows)} contextual marks, two portable quotes.")


if __name__ == "__main__":
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("--out", type=Path)
    options = parser.parse_args()
    if options.out:
        options.out.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory() as folder:
        run(options.exe.resolve(), Path(folder), options.out)
