#!/usr/bin/env python3
"""Assemble the static ReaderCore WebAssembly playground bundle.

Builds reproducible EPUB samples directly from conformance/ fixtures, copies the
bundled open-source fonts, web UI assets, and compiled Emscripten WASM artifacts
into a self-contained static directory ready for local preview or GitHub Pages.
"""

from __future__ import annotations

import argparse
import importlib.util
import json
import shutil
import sys
from pathlib import Path

sys.dont_write_bytecode = True

ROOT = Path(__file__).resolve().parents[2]
PLAYGROUND_DIR = Path(__file__).resolve().parent


def load_module(name: str, path: Path):
    spec = importlib.util.spec_from_file_location(name, path)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"Unable to load module {path}")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def build_samples(samples_dir: Path) -> list[dict]:
    samples_dir.mkdir(parents=True, exist_ok=True)
    built: list[dict] = []

    # 1. Floats, Inline SVG & Collapsed Tables (North Bank Ledger)
    tables_mod = load_module("rc_tables_pub", ROOT / "conformance/tables/publication.py")
    (samples_dir / "north-bank-ledger.epub").write_bytes(tables_mod.build())
    built.append({
        "id": "tables",
        "file": "samples/north-bank-ledger.epub",
        "label": "Floats & Tables",
        "subtitle": "CSS float wrap, inline SVG, rowspan",
        "defaultSpine": 0,
        "width": 390,
        "height": 640,
        "writingMode": "auto",
        "columns": 1,
        "hint": "Click any table cell or paragraph to capture a TextQuoteSelector, then resize the font to watch it relocate.",
    })

    # 2. Presentation MathML (Two Lights on the Plate)
    math_mod = load_module("rc_math_pub", ROOT / "conformance/math/publication.py")
    (samples_dir / "two-lights.epub").write_bytes(math_mod.build())
    built.append({
        "id": "math",
        "file": "samples/two-lights.epub",
        "label": "MathML",
        "subtitle": "OpenType MATH fractions & radicals",
        "defaultSpine": 0,
        "width": 390,
        "height": 640,
        "writingMode": "auto",
        "columns": 1,
        "hint": "Click directly on the square root, fraction bar, numerator, or matrix cell to inspect MathNavigator operands.",
    })

    # 3. Vertical Japanese + Ruby + Tate-chu-yoko (Seaside Station)
    exp_build = load_module("rc_exp_build", ROOT / "conformance/experiments/build.py")
    ja_book = exp_build.STATION
    ja_chapter = """<!DOCTYPE html>
<html xmlns="http://www.w3.org/1999/xhtml" lang="ja" xml:lang="ja">
<head><title>海辺の駅</title>
<link rel="stylesheet" type="text/css" href="../styles/fonts.css"/>
<style>
    html { writing-mode:vertical-rl }
    body { font:28px/1.65 "Field JP", serif; color:#1b3438; margin:28px }
    h1 { font-size:1.32em; font-weight:normal; color:#096558; margin:0 }
    p { margin:0 }
    span { color:#a53b28 }
    rt { font-size:.5em; color:#096558 }
    span { text-combine-upright:all }
    .under { ruby-position:under }
</style></head>
<body>
<h1>海辺の駅</h1>
<p><span>2026</span>年<span>4</span>月<span>12</span>日</p>
<p>母と二人で<ruby>海<rt>うみ</rt>辺<rt>べ</rt></ruby>の駅に降りた。</p>
<p>「『海辺の駅』の始発は<span>07</span>時<span>12</span>分。」</p>
<p>母が持ってきた切符には、青いインクで<span>RC</span>-<span>27</span>とだけ印刷されていた。</p>
<p>朝の光が、線路の上まで伸びていた。</p>
<p>遠くの<ruby class="under">防<rt>ぼう</rt>波<rt>は</rt>堤<rt>てい</rt></ruby>の上に小鳥がとまっていた。</p>
</body></html>""".encode("utf-8")
    (samples_dir / "vertical-japanese.epub").write_bytes(
        exp_build.build(ja_book, chapters={ja_book.spine[0]: ja_chapter})
    )
    built.append({
        "id": "vertical",
        "file": "samples/vertical-japanese.epub",
        "label": "Vertical CJK",
        "subtitle": "vertical-rl, Ruby & TCY dates",
        "defaultSpine": 0,
        "width": 472,
        "height": 648,
        "writingMode": "vertical-rl",
        "columns": 1,
        "hint": "Toggle Writing Mode between vertical-rl, vertical-lr, and horizontal-tb to see single-axis logical layout in action.",
    })

    # 4. Page-bottom Promoted Footnotes (Field Cards / The Rain Book)
    fn_mod = load_module("rc_footnotes_pub", ROOT / "conformance/footnotes/publication.py")
    (samples_dir / "field-cards.epub").write_bytes(fn_mod.build())
    built.append({
        "id": "footnotes",
        "file": "samples/field-cards.epub",
        "label": "Footnotes",
        "subtitle": "Page-bottom promotion & splits",
        "defaultSpine": 1,
        "width": 390,
        "height": 640,
        "writingMode": "auto",
        "columns": 1,
        "hint": "Notice footnote [3] promoted to the page bottom and split cleanly across pages. Click [3] to inspect the link hit.",
    })

    # 5. Hyphenation, Illustrations & Multi-Column Reflow (The Lantern Walk)
    ill_mod = load_module("rc_illustrated_pub", ROOT / "conformance/illustrated/publication.py")
    (samples_dir / "lantern-walk.epub").write_bytes(ill_mod.build())
    built.append({
        "id": "illustrated",
        "file": "samples/lantern-walk.epub",
        "label": "Hyphenation",
        "subtitle": "Liang hyphenation & 2-col reflow",
        "defaultSpine": 0,
        "width": 390,
        "height": 640,
        "writingMode": "auto",
        "columns": 1,
        "hint": "Switch to 760x640 + 2 Columns or drag the font slider to watch Knuth-Plass hyphenation and float reflow live.",
    })

    return built


def copy_fonts(fonts_dir: Path) -> list[dict]:
    fonts_dir.mkdir(parents=True, exist_ok=True)
    bundled = [
        ("SourceSerif4-Regular.otf", ROOT / "conformance/fonts/SourceSerif4-Regular.otf", "Latin Serif"),
        ("NotoSansMath-Regular.ttf", ROOT / "conformance/math/fonts/NotoSansMath-Regular.ttf", "OpenType MATH"),
        ("FieldJP-Regular.otf", ROOT / "conformance/experiments/fonts/FieldJP-Regular.otf", "Japanese CJK"),
        ("FieldSC-Regular.otf", ROOT / "conformance/experiments/fonts/FieldSC-Regular.otf", "Simplified Chinese"),
        ("ReaderTestArabic-Regular.ttf", ROOT / "conformance/multilingual/fonts/ReaderTestArabic-Regular.ttf", "Arabic RTL"),
    ]
    manifest = []
    for name, src, label in bundled:
        if not src.is_file():
            raise FileNotFoundError(f"Missing bundled font: {src}")
        dst = fonts_dir / name
        shutil.copyfile(src, dst)
        manifest.append({
            "name": name,
            "path": f"fonts/{name}",
            "label": label,
            "bytes": dst.stat().st_size,
        })
    return manifest


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--wasm-dir", type=Path, required=True, help="Directory containing reader_playground.mjs/.wasm")
    parser.add_argument("--out", type=Path, required=True, help="Output static site directory")
    args = parser.parse_args()

    out = args.out.resolve()
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True, exist_ok=True)

    version = (ROOT / "VERSION").read_text(encoding="utf-8").strip() if (ROOT / "VERSION").is_file() else "3.0.1"

    # Copy web UI files and stamp index.html with the exact VERSION so it never flashes a stale badge
    web_dir = PLAYGROUND_DIR / "web"
    for item in web_dir.iterdir():
        if item.is_file():
            if item.name == "index.html":
                html = item.read_text(encoding="utf-8")
                import re
                html = re.sub(
                    r'(<span[^>]*id="version-badge"[^>]*>)[^<]*(</span>)',
                    rf'\g<1>v{version}\g<2>',
                    html,
                )
                (out / item.name).write_text(html, encoding="utf-8")
            else:
                shutil.copyfile(item, out / item.name)

    # Copy compiled WASM artifacts
    wasm_out = out / "wasm"
    wasm_out.mkdir(parents=True, exist_ok=True)
    for artifact in ("reader_playground.mjs", "reader_playground.wasm"):
        src = args.wasm_dir / artifact
        if not src.is_file():
            raise FileNotFoundError(f"Missing compiled WASM artifact: {src}")
        shutil.copyfile(src, wasm_out / artifact)

    samples = build_samples(out / "samples")
    fonts = copy_fonts(out / "fonts")

    manifest = {
        "version": version,
        "wasmBytes": (wasm_out / "reader_playground.wasm").stat().st_size,
        "fonts": fonts,
        "samples": samples,
    }
    (out / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    # Disable Jekyll on GitHub Pages
    (out / ".nojekyll").write_text("", encoding="utf-8")

    print(f"Staged ReaderCore WASM Playground v{version} -> {out}")
    print(f"  WASM: {manifest['wasmBytes'] / 1024 / 1024:.2f} MiB")
    print(f"  Fonts: {len(fonts)} ({sum(f['bytes'] for f in fonts) / 1024:.0f} KiB)")
    print(f"  Samples: {len(samples)}")


if __name__ == "__main__":
    main()
