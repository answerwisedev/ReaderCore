"""Verify inline SVG plates, HTML lists, and preformatted blocks."""
import json
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
import zipfile

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[1]
PLATE = ROOT / 'publication/plate.xhtml'
ORTHO = ROOT / 'multilingual/ja-vertical-ruby.xhtml'
JP_FONT = ROOT / 'experiments/fonts/FieldJP-Regular.otf'
LEDGER_BUILDER = ROOT / 'tables/publication.py'


def require(condition, detail):
    if not condition:
        raise AssertionError(detail)


def inside(outer, inner, tol=0.02):
    return (outer['x'] - tol <= inner['x'] and
            inner['x'] + inner['width'] <= outer['x'] + outer['width'] + tol and
            outer['y'] - tol <= inner['y'] and
            inner['y'] + inner['height'] <= outer['y'] + outer['height'] + tol)


def run_render(exe, source, folder, name, width, height, *extra):
    report = folder / f'{name}.json'
    png = folder / f'{name}.png'
    cmd = [str(exe), str(source), '--width', str(width), '--height', str(height),
           '--output', str(png), '--json', str(report), *extra]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        raise RuntimeError(f'reader-render failed ({res.returncode}): {res.stderr.strip()}')
    return json.loads(report.read_text(encoding='utf-8'))


def check_plate(exe, folder):
    quote = folder / 'plate.quote'
    ref = run_render(exe, PLATE, folder, 'plate-ref', 390, 640,
                     '--writing-mode', 'horizontal-tb',
                     '--highlight', 'Reading the tide', '--save-quote', str(quote))
    selection = ref['selection']
    require(selection['text'] == 'Reading the tide', ('bad plate quote', selection))

    for mode in ('horizontal-tb', 'vertical-rl', 'vertical-lr'):
        d = run_render(exe, PLATE, folder, f'plate-{mode}', 390, 640,
                       '--writing-mode', mode, '--resume', '--cache-replay',
                       '--load-quote', str(quote))
        require(not d['warnings'] and d['missingGlyphs'] == 0, (mode, d['warnings'], d['missingGlyphs']))
        require(len(d['pages']) == 3 and d['pageResumes'] == 2 and d['cacheBytes'] > 0, (mode, len(d['pages'])))
        require(d['selection'] == selection and d['highlights'], (mode, d['selection']))
        require(len(d['images']) == 1, ('missing inline svg in plate', mode, d['images']))
        img = d['images'][0]
        require(img['src'].startswith('inline-svg:'), ('expected inline-svg key', img))
        require(abs(img['width'] - 216) < 0.05 and abs(img['height'] - 240) < 0.05, ('svg size', mode, img))
        require(int(img['y'] // 640) == 1, ('svg must sit on page 2', mode, img))


def check_epub_nav(exe, folder):
    books = folder / 'books'
    subprocess.run([sys.executable, str(LEDGER_BUILDER), str(books)], check=True, capture_output=True)
    epub = books / 'north-bank-ledger.epub'
    unpacked = folder / 'unpacked'
    with zipfile.ZipFile(epub) as zf:
        zf.extractall(unpacked)
    nav = unpacked / 'EPUB/nav.xhtml'

    quote = folder / 'nav.quote'
    ref = run_render(exe, nav, folder, 'nav-ref', 390, 640,
                     '--writing-mode', 'horizontal-tb',
                     '--highlight', 'SIL Open Font License', '--save-quote', str(quote))
    selection = ref['selection']
    require(selection['text'] == 'SIL Open Font License', ('bad nav quote', selection))
    expected_source = ''.join(
        ''.join(t['text'] for t in sorted((t for t in ref['text'] if t['node'] != 0),
                                          key=lambda t: (t['node'], t['begin']))).split()
    )

    cases = [
        ('horizontal-tb', 390, 640, False, []),
        ('vertical-rl', 390, 640, False, []),
        ('vertical-lr', 390, 640, False, []),
        ('horizontal-tb', 640, 520, False, ['--columns', '2', '--column-fill', 'balance']),
        ('vertical-rl', 390, 640, True, ['--continuous']),
    ]
    for idx, (mode, w, h, scroll, extra) in enumerate(cases):
        d = run_render(exe, nav, folder, f'nav-{idx}-{mode}', w, h,
                       '--writing-mode', mode, '--resume', '--cache-replay',
                       '--load-quote', str(quote), *extra)
        require(not d['warnings'] and d['missingGlyphs'] == 0, (idx, d['warnings'], d['missingGlyphs']))
        require(d['selection'] == selection and d['highlights'], (idx, d['selection']))
        require(d['pageResumes'] == (0 if scroll else len(d['pages']) - 1), (idx, d['pageResumes']))
        # Generated markers ('1.', '2.') must have node=0 and never pollute source copy.
        markers = [t['text'] for t in d['text'] if t['node'] == 0]
        require('1.' in markers and '2.' in markers, ('missing toc markers', idx, markers))
        require(len(d['links']) == 2, ('missing toc links', idx, d['links']))
        painted = ''.join(
            ''.join(t['text'] for t in sorted((t for t in d['text'] if t['node'] != 0),
                                              key=lambda t: (t['node'], t['begin']))).split()
        )
        require(painted == expected_source, ('nav source mismatch', idx, len(painted), len(expected_source)))


def check_mixed_blocks(exe, folder):
    doc = folder / 'blocks.xhtml'
    doc.write_text('''<!DOCTYPE html>
<html xmlns="http://www.w3.org/1999/xhtml" lang="en">
<head><title>Blocks</title><style>
  html, body, p, pre, ul, ol, li, dl, dt, dd, figure, figcaption { margin: 0; padding: 0; }
  body { padding: 16px; font: 16px/22px serif; color: #1c2f2d; }
  ul, ol { padding-left: 36px; margin-bottom: 10px; }
  .vpad { padding-top: 32px; }
  pre { margin: 8px 0; padding: 6px; border-left: 2px solid #2b6a61; }
  .preline { white-space: pre-line; margin: 6px 0; }
  .badge { float: right; margin: 0 0 6px 10px; }
</style></head>
<body>
<nav hidden="hidden"><ol><li>HiddenLandmark</li></ol></nav>
<svg class="badge" xmlns="http://www.w3.org/2000/svg" width="48" height="48" viewBox="0 0 48 48">
  <circle cx="24" cy="24" r="20" fill="#ed7236"/>
</svg>
<p>Inline icon <svg xmlns="http://www.w3.org/2000/svg" width="14" height="14" viewBox="0 0 14 14"><rect width="14" height="14" fill="#194948"/></svg> and <code>inline code</code>.</p>
<ol start="4" class="vpad">
  <li>Fourth item with <a href="#term">jump</a>
    <ul style="list-style-type:square"><li>Nested square bullet</li></ul>
  </li>
  <li value="9"><p>Ninth item opening paragraph.</p><p>Second paragraph has no repeated marker.</p></li>
</ol>
<ol style="list-style-type:lower-roman" reversed="reversed">
  <li>Roman two</li>
  <li>Roman one</li>
</ol>
<dl><dt id="term">Tide pole</dt><dd>Graduated timber at the landing.</dd></dl>
<pre>  fn read_tide(level: f64) -&gt; bool {
\tlevel &gt; 1.50
  }

  // Long unbroken token wraps cleanly:
  ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ</pre>
<p class="preline">   Line alpha   spaced
   Line beta</p>
</body></html>''', encoding='utf-8')

    quote = folder / 'blocks.quote'
    ref = run_render(exe, doc, folder, 'blocks-ref', 320, 420,
                     '--writing-mode', 'horizontal-tb',
                     '--highlight', 'Graduated timber', '--save-quote', str(quote))
    selection = ref['selection']
    require(selection['text'] == 'Graduated timber', ('bad blocks quote', selection))
    expected_source = ''.join(
        ''.join(t['text'] for t in sorted((t for t in ref['text'] if t['node'] != 0),
                                          key=lambda t: (t['node'], t['begin']))).split()
    )

    for mode in ('horizontal-tb', 'vertical-rl', 'vertical-lr'):
        for scroll in (False, True):
            extra = ['--continuous'] if scroll else []
            d = run_render(exe, doc, folder, f'blocks-{mode}-{"scroll" if scroll else "paged"}',
                           320, 360, '--writing-mode', mode, '--resume', '--cache-replay',
                           '--load-quote', str(quote), *extra)
            require(not d['warnings'] and d['missingGlyphs'] == 0, (mode, scroll, d['warnings'], d['missingGlyphs']))
            require(d['selection'] == selection and d['highlights'], (mode, scroll))
            require(len(d['images']) == 2, ('missing inline+floating svg', mode, d['images']))
            markers = [t['text'] for t in d['text'] if t['node'] == 0]
            for expected_marker in ('4.', '9.', 'ii.', 'i.'):
                require(expected_marker in markers, ('missing marker', mode, expected_marker, markers))
            # Bullets are drawn, whatever the font holds.
            require(not any(m in ('\u25AA', '\u25A0', '\u2022', '-') for m in markers),
                    ('bullet drawn as text', mode, markers))
            require(all(t['text'] != 'HiddenLandmark' for t in d['text']), 'hidden nav rendered')
            for t in d['text']:
                require(t['x'] >= -0.02 and t['y'] >= -0.02, ('negative coord', mode, t))
                require(t['x'] + t['width'] <= d['sceneWidth'] + 0.02 and
                        t['y'] + t['height'] <= d['sceneHeight'] + 0.02, ('overflow', mode, t))
            painted = ''.join(
                ''.join(t['text'] for t in sorted((t for t in d['text'] if t['node'] != 0),
                                                  key=lambda t: (t['node'], t['begin']))).split()
            )
            require(painted == expected_source, ('blocks source mismatch', mode, scroll))

    # An absolute box inside another out-of-flow box never costs the chapter.
    for name, body in [
        ('positioned', '<div style="position:absolute"><div><p style="position:absolute;top:0;left:0">'
                       'Absolute</p></div></div>'),
    ]:
        bad = folder / f'{name}.xhtml'
        report = folder / f'{name}.json'
        bad.write_text(f'<!DOCTYPE html><html xmlns="http://www.w3.org/1999/xhtml"><body>{body}</body></html>',
                       encoding='utf-8')
        res = subprocess.run([str(exe), str(bad), '--writing-mode', 'auto', '--width', '300', '--height', '400',
                              '--output', str(folder / f'{name}.png'), '--json', str(report)],
                             capture_output=True, text=True)
        require(res.returncode == 0, (name, res.stderr))
        scene = json.loads(report.read_bytes())
        require('Absolute' in ''.join(t['text'] for t in scene['text']), f'{name} lost its text')
    bad = folder / 'listimg.xhtml'
    bad.write_text('<!DOCTYPE html><html xmlns="http://www.w3.org/1999/xhtml"><body>'
                   '<ul style="list-style-image:url(dot.png)"><li>Item</li></ul></body></html>', encoding='utf-8')
    res = subprocess.run([str(exe), str(bad), '--writing-mode', 'auto', '--width', '300', '--height', '400',
                          '--output', str(folder / 'listimg.png'), '--json', str(folder / 'listimg.json')],
                         capture_output=True, text=True)
    require(res.returncode == 0, f'listimg fallback failed: {res.stderr}')
    warnings = json.loads((folder / 'listimg.json').read_text(encoding='utf-8'))['warnings']
    require(any('Missing list-style-image' in w for w in warnings), f'listimg fallback not diagnosed: {warnings}')


def check_orthogonal_and_multifig(exe, folder):
    # Orthogonal vertical-rl block inside horizontal-tb body (ja-vertical-ruby.xhtml).
    quote = folder / 'ortho.quote'
    d = run_render(exe, ORTHO, folder, 'ortho-auto', 390, 640,
                   '--font', str(JP_FONT), '--writing-mode', 'auto',
                   '--resume', '--cache-replay',
                   '--highlight', '青い海が見えた', '--save-quote', str(quote))
    require(not d['warnings'] and d['missingGlyphs'] == 0, ('ortho warnings/missing', d['warnings'], d['missingGlyphs']))
    require(d['writingMode'] == 'horizontal-tb' and d['cacheBytes'] > 0, ('ortho mode', d['writingMode']))
    axes = {t['axis'] for t in d['text']}
    require('horizontal' in axes and 'upright' in axes, ('expected mixed axes', axes))
    require(d['selection']['text'] == '青い海が見えた' and d['highlights'], ('ortho quote', d['selection']))

    # Opposite column progression inside a vertical-lr document. The original
    # vertical-rl ruby paragraph must retain its own columns and quote.
    for scroll in (False, True):
        mixed = run_render(exe, ORTHO, folder, f'mixed-{scroll}', 390, 640,
                           '--font', str(JP_FONT), '--writing-mode', 'vertical-lr',
                           '--cache-replay', '--resume', '--load-quote', str(quote),
                           *(['--continuous'] if scroll else []))
        require(not mixed['warnings'] and mixed['missingGlyphs'] == 0, 'missing vertical ruby')
        require(mixed['selection'] == d['selection'] and mixed['highlights'], 'vertical quote changed')
        region = next(a for a in mixed['anchors'] if a['id'] == 'vertical')
        require(all(inside(region, rect) for rect in mixed['highlights']), 'selection escaped block')
        require(mixed['writingMode'] == 'vertical-lr' and mixed['cacheBytes'], 'wrong mixed mode')

    # Multi-image figure with two inline SVGs + shared figcaption.
    mfig = folder / 'multifig.xhtml'
    mfig.write_text('''<!DOCTYPE html>
<html xmlns="http://www.w3.org/1999/xhtml" lang="en">
<head><title>Diptych</title><style>
  html, body, p, figure, figcaption { margin: 0; padding: 0; }
  body { padding: 12px; font: 16px/22px serif; }
  figure { margin: 8px 0; }
  svg { display: block; margin: 4px auto; }
  figcaption { text-align: center; padding-top: 6px; }
</style></head>
<body>
<p>Before the diptych.</p>
<figure id="diptych">
  <svg id="img1" xmlns="http://www.w3.org/2000/svg" width="160" height="140" viewBox="0 0 160 140">
    <rect width="160" height="140" fill="#f9e6be"/><circle cx="80" cy="70" r="40" fill="#ed7236"/>
  </svg>
  <svg id="img2" xmlns="http://www.w3.org/2000/svg" width="160" height="140" viewBox="0 0 160 140">
    <rect width="160" height="140" fill="#21675f"/><circle cx="80" cy="70" r="40" fill="#f9e6be"/>
  </svg>
  <figcaption>Fig. 2. Sunrise and ebb tide.</figcaption>
</figure>
<p>After the diptych.</p>
</body></html>''', encoding='utf-8')
    for mode in ('horizontal-tb', 'vertical-rl', 'vertical-lr'):
        md = run_render(exe, mfig, folder, f'mfig-{mode}', 260, 260,
                        '--writing-mode', mode, '--resume', '--cache-replay')
        require(not md['warnings'] and md['missingGlyphs'] == 0, (mode, md['warnings'], md['missingGlyphs']))
        require(len(md['images']) == 2, ('expected 2 images in diptych', mode, md['images']))
        a, b = md['images']
        require(a['width'] > 0 and b['width'] > 0, (mode, a, b))
        if mode == 'horizontal-tb':
            require(a['y'] + a['height'] <= b['y'] + 0.05, ('horizontal stack order', a, b))
        elif mode == 'vertical-rl':
            require(b['x'] + b['width'] <= a['x'] + 0.05, ('vrl stack order', a, b))
        else:
            require(a['x'] + a['width'] <= b['x'] + 0.05, ('vlr stack order', a, b))


def check_backgrounds_decorations_and_tables(exe, folder):
    doc = folder / 'blocks.xhtml'
    doc.write_text('''<!DOCTYPE html>
<html xmlns="http://www.w3.org/1999/xhtml" lang="en">
<head><title>Typography</title><style>
  html, body, p, div, table { margin: 0; padding: 0; }
  body { padding: 12px; font: 16px/24px serif; }
  .callout { background: #eef4ff; border-left: 3px solid #2b579a; padding: 8px; margin-bottom: 10px; }
  .note { background: #fff9db; padding: 4px; margin-top: 6px; }
  .hl { background: #ffe082; }
  .u { text-decoration: underline; text-decoration-color: #1565c0; }
  .s { text-decoration: line-through; text-decoration-color: #c62828; }
  .o { text-decoration: overline; text-decoration-color: #2e7d32; }
  .nw { white-space: nowrap; }
  table { width: 100%; border-collapse: collapse; margin-top: 8px; direction: rtl; }
  td { border: 1px solid #666; padding: 4px; }
  caption { caption-side: bottom; padding-top: 4px; font-size: 14px; }
</style></head>
<body>
<div class="callout">
  <p>A <span class="hl u">highlighted link</span> with <span class="s">removed</span> and <span class="o">overlined</span> text.</p>
  <p class="note">Keep <span class="nw">Bay Bridge</span> unbroken on one line.</p>
</div>
<table>
  <caption>Table 1. Bottom caption on an RTL table.</caption>
  <tr><td id="r1c1">First</td><td id="r1c2">Second</td></tr>
</table>
</body></html>''', encoding='utf-8')
    d = run_render(exe, doc, folder, 'blocks-h', 320, 360,
                   '--writing-mode', 'horizontal-tb', '--resume', '--cache-replay')
    require(not d['warnings'] and d['missingGlyphs'] == 0, ('blocks warnings', d['warnings'], d['missingGlyphs']))

    vdoc = folder / 'blocks-v.xhtml'
    vdoc.write_text('''<!DOCTYPE html>
<html xmlns="http://www.w3.org/1999/xhtml" lang="ja">
<head><title>Vertical</title><style>
  html { writing-mode: vertical-rl; }
  body, p, div { margin: 0; padding: 0; font: 16px/26px serif; }
  body { padding: 12px; }
  .box { background: #f3f7f0; border-top: 2px solid #2e7d32; padding: 6px; }
  .u { text-decoration: underline; text-decoration-color: #1565c0; }
  .hl { background: #ffe082; }
</style></head>
<body>
<div class="box"><p><span class="u">春の朝</span>に<span class="hl">青い海</span>が見えた。</p></div>
</body></html>''', encoding='utf-8')
    vd = run_render(exe, vdoc, folder, 'blocks-v', 300, 260,
                    '--font', str(JP_FONT), '--writing-mode', 'auto', '--resume', '--cache-replay')
    require(not vd['warnings'] and vd['missingGlyphs'] == 0, ('blocks-v', vd['warnings'], vd['missingGlyphs']))
    require(vd['writingMode'] == 'vertical-rl', ('blocks-v mode', vd['writingMode']))


def check_phase4_advanced(exe, folder):
    # 1. Vertical MathML (inline + display) and vertical Arabic bidi.
    math_sample = ROOT / 'math/field.xhtml'
    for mode in ('vertical-rl', 'vertical-lr'):
        md = run_render(exe, math_sample, folder, f'math-{mode}', 360, 420,
                        '--writing-mode', mode, '--resume', '--cache-replay')
        require(not md['warnings'] and md['missingGlyphs'] == 0, (mode, md['warnings'], md['missingGlyphs']))
        require(md['writingMode'] == mode and md['pageResumes'] == len(md['pages']) - 1, (mode, md['pageResumes']))

    ar_sample = ROOT / 'multilingual/ar-numbers.xhtml'
    ar_font = ROOT / 'multilingual/fonts/ReaderTestArabic-Regular.ttf'
    latin_font = ROOT / 'fonts/SourceSerif4-Regular.otf'
    ard = run_render(exe, ar_sample, folder, 'ar-vrl', 360, 420,
                     '--font', str(latin_font), '--font', str(ar_font),
                     '--writing-mode', 'vertical-rl', '--resume', '--cache-replay')
    require(not ard['warnings'] and ard['missingGlyphs'] == 0, ('ar-vrl', ard['warnings'], ard['missingGlyphs']))
    require(ard['writingMode'] == 'vertical-rl' and ard['pageResumes'] == len(ard['pages']) - 1, ('ar-vrl', ard))

    # 2. Multi-page orthogonal block splitting across pages.
    ortho_doc = folder / 'ortho-split.xhtml'
    paras = ''.join(f'<p>Paragraph {i} inside a tall orthogonal container.</p>' for i in range(1, 15))
    ortho_doc.write_text(f'''<!DOCTYPE html>
<html xmlns="http://www.w3.org/1999/xhtml" lang="en">
<head><title>OrthoSplit</title><style>
  body, p, div {{ margin: 0; padding: 0; font: 15px/22px serif; }}
  body {{ padding: 10px; }}
  .vblock {{ writing-mode: vertical-rl; height: 150px; border: 1px solid #446; padding: 6px; background: #f6f8fc; }}
</style></head>
<body><p>Before orthogonal section.</p><div class="vblock">{paras}</div><p>After orthogonal section.</p></body></html>''',
                         encoding='utf-8')
    od = run_render(exe, ortho_doc, folder, 'ortho-split', 240, 220,
                    '--writing-mode', 'horizontal-tb', '--resume', '--cache-replay')
    require(not od['warnings'] and od['missingGlyphs'] == 0, ('ortho-split', od['warnings'], od['missingGlyphs']))
    require(len(od['pages']) >= 3 and od['pageResumes'] == len(od['pages']) - 1, ('ortho-split pages', len(od['pages'])))

    # 3. CJK justification + word-break (keep-all / break-all) + line-break.
    cjk_doc = folder / 'cjk-typo.xhtml'
    cjk_doc.write_text('''<!DOCTYPE html>
<html xmlns="http://www.w3.org/1999/xhtml" lang="ja">
<head><title>CJK</title><style>
  body, p { margin: 0; padding: 0; font: 16px/24px serif; }
  body { padding: 12px; }
  p.j { text-align: justify; margin-bottom: 8px; }
  p.ka { word-break: keep-all; margin-bottom: 8px; }
  p.ba { word-break: break-all; }
</style></head>
<body>
<p class="j">春の朝に青い海が見えた。春の朝に青い海が見えた。春の朝に青い海が見えた。春の朝に青い海が見えた。</p>
<p class="ka">春の朝に 青い海が 見えた。</p>
<p class="ba">ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789</p>
</body></html>''', encoding='utf-8')
    cd = run_render(exe, cjk_doc, folder, 'cjk-typo', 240, 320,
                    '--font', str(latin_font), '--font', str(JP_FONT),
                    '--writing-mode', 'horizontal-tb', '--resume', '--cache-replay')
    require(not cd['warnings'] and cd['missingGlyphs'] == 0, ('cjk-typo', cd['warnings'], cd['missingGlyphs']))

    # 4. Complex multi-block floating sidebars with borders, lists, competing floats, clear & leading caption.
    flt_doc = folder / 'complex-floats.xhtml'
    flt_doc.write_text('''<!DOCTYPE html>
<html xmlns="http://www.w3.org/1999/xhtml" lang="en">
<head><title>Floats</title><style>
  body, p, aside, div, h3, ul, li, figure, figcaption { margin: 0; padding: 0; font: 15px/21px serif; }
  body { padding: 14px; }
  aside.card { float: right; width: 42%; box-sizing: border-box; padding: 8px;
               border: 2px solid #2b579a; background: #eef4ff; margin: 0 0 8px 10px; }
  aside.card h3 { font-size: 16px; margin-bottom: 4px; }
  aside.card ul { padding-left: 18px; margin-top: 4px; }
  div.pull { float: left; width: 32%; box-sizing: border-box; padding: 6px;
             border-left: 3px solid #c62828; background: #fff8e1; margin: 0 10px 8px 0; }
  p.prose { text-align: justify; margin-bottom: 8px; }
  p.cleared { clear: both; margin-top: 6px; }
  figure { margin: 8px 0; padding: 6px; border: 1px solid #555; }
  figcaption { font-size: 13px; margin-bottom: 4px; }
</style></head>
<body>
<aside class="card">
  <h3>Field Notes</h3>
  <p>Measured at low water.</p>
  <ul><li>North pier</li><li>South shoal</li></ul>
</aside>
<div class="pull"><p>Competing left callout box.</p></div>
<p class="prose">Prose channels cleanly between the left pull-quote and the right multi-block sidebar, widening smoothly as each float finishes along the page edge.</p>
<p class="cleared">Cleared paragraph starts cleanly below both floats.</p>
<figure>
  <figcaption>Figure 1. Leading caption above an inline SVG plate.</figcaption>
  <svg xmlns="http://www.w3.org/2000/svg" width="140" height="60" viewBox="0 0 140 60">
    <rect width="140" height="60" fill="#2e7d32"/>
  </svg>
</figure>
</body></html>''', encoding='utf-8')
    for mode in ('horizontal-tb', 'vertical-rl'):
        fd = run_render(exe, flt_doc, folder, f'cfloat-{mode}', 360, 320,
                        '--writing-mode', mode, '--resume', '--cache-replay')
        require(not fd['warnings'] and fd['missingGlyphs'] == 0, (mode, fd['warnings'], fd['missingGlyphs']))
        require(fd['pageResumes'] == len(fd['pages']) - 1, (mode, fd['pageResumes']))


def check_captioned_groups(exe, folder):
    """Compare both caption orders across a forced break and a constrained float."""
    quote = folder / 'group.quote'
    for mode in ('horizontal-tb', 'vertical-rl', 'vertical-lr'):
        vertical = mode != 'horizontal-tb'
        axis = 'x' if vertical else 'y'
        extent = 'width' if vertical else 'height'
        inline = 'height' if vertical else 'width'
        width, height = (260, 300) if vertical else (300, 260)

        def precedes(a, b):
            if mode == 'vertical-rl':
                return a[axis] >= b[axis] + b[extent] - 0.02
            return a[axis] + a[extent] <= b[axis] + 0.02

        for nested in (False, True):
            for leading in (False, True):
                tag = f'group-{mode}-{nested}-{leading}'
                source = folder / f'{tag}.xhtml'
                caption = '<figcaption id="caption"><a href="#tail">Morning</a></figcaption>'
                images = ''.join(
                    f'<svg id="{key}" xmlns="http://www.w3.org/2000/svg" {inline}="100" {extent}="{size}">'
                    '<rect width="100%" height="100%" fill="#237c82"/></svg>'
                    for key, size in [('large', 400), ('small', 100)])
                body = (caption + images) if leading else (images + caption)
                group = f'<figure id="pair">{body}</figure>'
                if nested:
                    group = ('<div id="box"><p id="title">Field notes</p>' + group +
                             '<p id="end">Finish</p></div><p id="wrap">Along the coast</p>')
                source.write_text(f"""<!DOCTYPE html><html xmlns="http://www.w3.org/1999/xhtml">
<head><style>body,div,p,figure,figcaption{{margin:0;padding:0;font:16px/20px serif}}
div{{float:left;{inline}:140px;border:2px solid green;margin:0}}
svg{{display:block;margin:2px}}#tail{{clear:both;break-before:page}}</style></head>
<body>{group}<p id="tail">Next page</p></body></html>""", encoding='utf-8')
                # Save and restore a quote only across the same DOM structure.
                selector = ('--highlight', 'Morning', '--save-quote', str(quote))
                d = run_render(exe, source, folder, tag, width, height, '--writing-mode', mode,
                               '--resume', '--cache-replay', *selector)
                require(not d['warnings'] and not d['missingGlyphs'], (tag, d['warnings']))
                require(len(d['pages']) == 2 and d['pageResumes'] == 1 and d['cacheBytes'], tag)
                anchors = {a['id']: a for a in d['anchors']}
                pair, cap, a, b = (anchors[k] for k in ('pair', 'caption', 'large', 'small'))
                require(all(inside(pair, r) for r in (cap, a, b)), (tag, 'escaped figure'))
                require(precedes(a, b) and (precedes(cap, a) if leading else precedes(b, cap)), tag)
                require(abs(a[extent] - 4 * b[extent]) < 0.02 and abs(a[inline] - b[inline]) < 0.02,
                        (tag, 'relative scale', a, b))
                require(anchors['tail']['y'] >= height and len(d['images']) == 2, tag)
                require(len(d['links']) == 1 and inside(cap, d['links'][0]), (tag, 'caption link'))
                require(d['selection']['text'] == 'Morning' and d['highlights'] and
                        all(inside(cap, r) for r in d['highlights']), (tag, 'caption selection'))
                if nested:
                    require(inside(anchors['box'], pair) and precedes(anchors['title'], pair)
                            and precedes(pair, anchors['end']), (tag, 'sibling collision'))
                    # A paragraph box spans the whole track. Its glyphs must clear the float.
                    prose = [r for r in d['text'] if r['text'] in ('Along', 'the', 'coast')]
                    require(len(prose) == 3 and all(r['y' if vertical else 'x'] >=
                            anchors['box'][inline] - 0.02 for r in prose),
                            (tag, 'prose overlaps float'))
                scroll = run_render(exe, source, folder, tag + '-scroll', width, height,
                                    '--writing-mode', mode, '--continuous', '--cache-replay',
                                    '--load-quote', str(quote))
                require(scroll['selection'] == d['selection'] and scroll['highlights'], (tag, 'quote'))
                actual = next(r for r in scroll['anchors'] if r['id'] == 'large')
                require(abs(actual[extent] - 400) < 0.02, (tag, 'unexpected scroll shrink', actual))


def check_long_captions(exe, folder, side='none'):
    sentences = [f'River at station {i}.' for i in range(1, 46)]
    expected = ''.join(('Before' + ''.join(sentences) + 'After').split())
    sentences[14] = '<a href="#tail">' + sentences[14] + '</a>'
    caption = '<figcaption id="cap">' + ' '.join(sentences) + '</figcaption>'
    image = ('<svg id="art" xmlns="http://www.w3.org/2000/svg" width="100" height="80">'
             '<rect width="100%" height="100%" fill="blue"/></svg>')
    for mode in ('horizontal-tb', 'vertical-rl', 'vertical-lr'):
        vertical = mode != 'horizontal-tb'
        for leading in (False, True):
            name = f'long-caption-{mode}-{leading}-{side}'
            dim = 'height' if vertical else 'width'
            sizing = f'{dim}:120px;' if side == 'left' else ''
            source = folder / f'{name}.xhtml'
            quote = folder / f'{name}.json'
            body = caption + image if leading else image + caption
            source.write_text(f"""<!DOCTYPE html><html><head><style>
body,p,figure,figcaption{{margin:0;padding:0;font:16px/20px serif;hyphens:none}}
figure{{float:{side};{sizing}border:1px solid green;padding:4px;background:#efe}}
figcaption{{margin:3px 0;orphans:2;widows:2}}</style></head><body>
<p>Before</p><figure id="fig">{body}</figure><p id="tail">After</p></body></html>""",
                              encoding='utf-8')
            for columns in (1, 2):
                tag = f'{name}-{columns}'
                inline = 220 if columns == 1 else 452
                w, h = (200, inline) if vertical else (inline, 200)
                d = run_render(exe, source, folder, tag, w, h, '--writing-mode', mode,
                               '--columns', str(columns), '--column-fill', 'auto',
                               '--resume', '--cache-replay', '--highlight', 'station 15',
                               '--save-quote', str(quote))
                require(not d['warnings'] and not d['missingGlyphs'], (tag, d['warnings']))
                require(len(d['pages']) >= 3 and d['pageResumes'] == len(d['pages']) - 1
                        and d['cacheBytes'], tag)
                require(len(d['images']) == 1 and d['links'] and d['highlights'], tag)
                for key in ('fig', 'cap', 'art', 'tail'):
                    require(sum(a['id'] == key for a in d['anchors']) == 1, (tag, key))
                runs = [r for r in d['text'] if r['node']]
                require(''.join(''.join(r['text'] for r in runs).split()) == expected, tag)
                if side != 'none':
                    # The final track must allow the following prose beside
                    # the float. Compare logical inline bounds in that track.
                    last, prose = runs[-2:]
                    pos = 'y' if vertical else 'x'
                    require(last['y'] // h == prose['y'] // h, (tag, 'lost wrap'))
                    left, right = (last, prose) if side == 'left' else (prose, last)
                    require(left[pos] + left[dim] <= right[pos] + 0.02, (tag, 'float collision'))
                edge = runs[-2] if leading else runs[1]
                picture = d['images'][0]
                require(edge['y'] // h == picture['y'] // h, (tag, 'detached caption'))
                a, b = (edge, picture) if leading else (picture, edge)
                axis, size = ('x', 'width') if vertical else ('y', 'height')
                if mode == 'vertical-rl':
                    a, b = b, a
                require(a[axis] + a[size] <= b[axis] + 0.02, (tag, 'overlap'))
            scroll = run_render(exe, source, folder, name + '-scroll', 220, 200,
                                '--writing-mode', mode, '--continuous', '--cache-replay',
                                '--load-quote', str(quote))
            require(scroll['selection'] == d['selection'] and scroll['highlights'], name)


def check_queued_captions(exe, folder):
    # The first float is deferred, so the second cannot be placed yet.
    # Prose may pass a queued whole figure, never a partial caption.
    for long in (False, True):
        tag = f'queued-caption-{long}'
        source = folder / f'{tag}.xhtml'
        caption = 'River at station. ' * 30 if long else 'Short'
        source.write_text(f"""<!DOCTYPE html><html><head><style>
body,p,figure,figcaption{{margin:0;padding:0;font:16px/20px serif}}
figure{{float:left;width:130px}}</style></head><body>
<p>Before<br/>Second<br/>Third</p>
<svg id="queued" style="float:right" xmlns="http://www.w3.org/2000/svg" width="150" height="170">
<rect width="100%" height="100%"/></svg>
<figure id="fig"><svg xmlns="http://www.w3.org/2000/svg" width="100" height="80">
<rect width="100%" height="100%"/></svg><figcaption>{caption}</figcaption></figure>
<p>After</p></body></html>""", encoding='utf-8')
        d = run_render(exe, source, folder, tag, 260, 200, '--writing-mode', 'auto',
                       '--resume', '--cache-replay')
        require(not d['warnings'] and len(d['images']) == 2 and d['cacheBytes'], tag)
        require(d['pageResumes'] == len(d['pages']) - 1, tag)
        queued, figure = d['images']
        require(200 <= queued['y'] < 400 <= figure['y'], (tag, 'queue order'))
        after = next(r for r in d['text'] if r['text'] == 'After')
        require(after['y'] > figure['y'] if long else after['y'] < 200, (tag, 'prose order'))


def check_sidebar_continuations(exe, folder):
    for mode in ('horizontal-tb', 'vertical-rl', 'vertical-lr'):
        vertical = mode != 'horizontal-tb'
        dim, axis = ('height', 'y') if vertical else ('width', 'x')
        for kind in ('plain', 'prose', 'leading', 'trailing'):
            name = f'sidebar-{mode}-{kind}'
            source = folder / f'{name}.xhtml'
            quote = folder / f'{name}.quote'
            text = ' '.join(f'Bay {i}.' for i in range(1, 50))
            art = ('<svg id="art" xmlns="http://www.w3.org/2000/svg" width="80" height="64">'
                   '<rect width="100%" height="100%" fill="teal"/></svg>')
            label = 'Map' if kind == 'prose' else text
            cap = f'<figcaption id="cap">{label}</figcaption>'
            pair = cap + art if kind == 'leading' else art + cap
            extra = f'<p id="notes">{text}</p>' if kind == 'prose' else ''
            body = (text if kind == 'plain' else
                    f'<p id="title">Title</p>{extra}<figure id="fig">{pair}</figure><p id="end">End</p>')
            expected = text if kind == 'plain' else 'Title' + text + ('Map' if extra else '') + 'End'
            source.write_text(f"""<!DOCTYPE html><html><head><style>
body,p,figure,figcaption,aside{{margin:0;padding:0;font:16px/20px serif;hyphens:none}}
aside{{float:right;{dim}:120px;border:1px solid teal;padding:4px;background:#efe}}
figure{{border:1px solid green;padding:2px}}#clear{{clear:both}}
</style></head><body><p>Before</p><aside id="side">{body}</aside>
<p>Wrap</p><p id="clear">Clear</p></body></html>""", encoding='utf-8')
            for columns in (1, 2):
                tag = f'{name}-{columns}'
                inline = 260 if columns == 1 else 544
                w, h = (200, inline) if vertical else (inline, 200)
                d = run_render(exe, source, folder, tag, w, h, '--writing-mode', mode,
                               '--columns', str(columns), '--column-fill', 'balance',
                               '--resume', '--cache-replay', '--highlight', 'Bay 24',
                               '--save-quote', str(quote))
                require(not d['warnings'] and not d['missingGlyphs'], (tag, d['warnings']))
                require(len(d['pages']) > 1 and d['cacheBytes'] and
                        d['pageResumes'] == len(d['pages']) - 1, tag)
                runs = [r for r in d['text'] if r['node']]
                actual = ''.join(''.join(r['text'] for r in runs).split())
                require(actual == 'Before' + ''.join(expected.split()) + 'WrapClear', (tag, actual))
                ids = [a['id'] for a in d['anchors']]
                require(len(ids) == len(set(ids)) and 'side' in ids and 'clear' in ids, (tag, ids))
                require(len(d['images']) == int(kind != 'plain'), tag)
                if kind != 'plain':
                    require({'art', 'cap', 'fig', 'title', 'end'} <= set(ids), (tag, ids))
                require(d['highlights'] and d['selection']['text'] == 'Bay 24', tag)
                if columns == 1:
                    last, wrap, clear = runs[-3:]
                    require(last['y'] // h == wrap['y'] // h and
                            wrap[axis] + wrap[dim] <= last[axis] + 0.02, (tag, 'wrap'))
                    if last['y'] // h == clear['y'] // h:
                        a, b = (clear, last) if mode == 'vertical-rl' else (last, clear)
                        pos, size = ('x', 'width') if vertical else ('y', 'height')
                        require(a[pos] + a[size] <= b[pos] + 0.02, (tag, 'clear'))
            scroll = run_render(exe, source, folder, name + '-scroll', 260, 260,
                                '--writing-mode', mode, '--continuous', '--cache-replay',
                                '--load-quote', str(quote))
            require(scroll['selection'] == d['selection'] and scroll['highlights'], name)


def main():
    exe = Path(sys.argv[1]).resolve()
    with TemporaryDirectory() as tmp:
        folder = Path(tmp)
        check_plate(exe, folder)
        check_epub_nav(exe, folder)
        check_mixed_blocks(exe, folder)
        check_orthogonal_and_multifig(exe, folder)
        check_backgrounds_decorations_and_tables(exe, folder)
        check_phase4_advanced(exe, folder)
        check_captioned_groups(exe, folder)
        check_queued_captions(exe, folder)
        check_sidebar_continuations(exe, folder)
        for side in ('none', 'left', 'right'):
            check_long_captions(exe, folder, side)
        print('Checked inline SVG plates, EPUB nav lists, preformatted blocks, orthogonal flows, multi-image figures, backgrounds, decorations, tables, vertical MathML/bidi, CJK justification, multi-block floats, and caption continuations')


if __name__ == '__main__':
    main()
