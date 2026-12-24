"""Check vertical table geometry, repeated headers, spans, links, quotes and cold resume."""
import json
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[1]
WATCH = ROOT / 'tables/watch.xhtml'
JP_FONT = ROOT / 'experiments/fonts/FieldJP-Regular.otf'


def require(condition, detail):
    if not condition:
        raise AssertionError(detail)


def inside(outer, inner, tol=0.02):
    return (outer['x'] - tol <= inner['x'] and
            inner['x'] + inner['width'] <= outer['x'] + outer['width'] + tol and
            outer['y'] - tol <= inner['y'] and
            inner['y'] + inner['height'] <= outer['y'] + outer['height'] + tol)


def disjoint(a, b, tol=0.02):
    return (a['x'] + a['width'] <= b['x'] + tol or b['x'] + b['width'] <= a['x'] + tol or
            a['y'] + a['height'] <= b['y'] + tol or b['y'] + b['height'] <= a['y'] + tol)


def run_render(exe, source, folder, name, width, height, *extra):
    report = folder / f'{name}.json'
    png = folder / f'{name}.png'
    cmd = [str(exe), str(source), '--width', str(width), '--height', str(height),
           '--output', str(png), '--json', str(report), *extra]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        raise RuntimeError(f'reader-render failed ({res.returncode}): {res.stderr.strip()}')
    return json.loads(report.read_text(encoding='utf-8'))


def verify_scene(d, selection, expected_compact, scroll, header_words):
    require(not d['warnings'], ('unexpected warnings', d['warnings']))
    require(d['missingGlyphs'] == 0, ('missing glyphs', d['missingGlyphs']))
    require(d['cacheBytes'] > 0, 'empty cache replay')
    require(d['selection'] == selection and d['highlights'], ('changed quote', d['selection']))
    require(d['pageResumes'] == (0 if scroll else len(d['pages']) - 1),
            ('restart count', d['pageResumes'], len(d['pages'])))
    if scroll:
        require(d['sceneWidth'] > d['width'], ('continuous width did not grow', d['sceneWidth'], d['width']))
    else:
        require(d['sceneWidth'] == d['width'], ('paged width mismatch', d['sceneWidth'], d['width']))

    text = d['text']
    for mark in d['highlights']:
        require(any(t['node'] == selection['start'][0] and inside(mark, t) for t in text),
                ('highlight missed text', mark))

    # Every real source text node paints all its non-whitespace bytes once; repeated headers use node=0.
    source_parts = {}
    repeated_headers = []
    text_boxes = []
    for t in text:
        require(t['x'] >= -0.02 and t['y'] >= -0.02, ('negative box', t))
        require(t['x'] + t['width'] <= d['sceneWidth'] + 0.02 and
                t['y'] + t['height'] <= d['sceneHeight'] + 0.02, ('scene overflow', t))
        if not scroll:
            p = int(t['y'] // d['height'])
            require(t['y'] + t['height'] <= (p + 1) * d['height'] + 0.02, ('page overflow', t))
        if t['node'] == 0:
            require(t['begin'] == 0 and t['end'] == 0, ('generated text has source offsets', t))
            repeated_headers.append(t)
        else:
            source_parts.setdefault(t['node'], []).append((t['begin'], t['end'], t['text']))
        # Check pairwise non-overlap only for visible ink commands (skip zero-size).
        if t['width'] > 0 and t['height'] > 0:
            text_boxes.append(t)

    # Check non-overlap within each page/slot.
    by_page = {}
    for t in text_boxes:
        p = 0 if scroll else int(t['y'] // d['height'])
        by_page.setdefault(p, []).append(t)
    for p, boxes in by_page.items():
        for i in range(len(boxes)):
            a = boxes[i]
            for j in range(i + 1, len(boxes)):
                b = boxes[j]
                require(disjoint(a, b), ('overlapping text', p, a['text'], b['text'], a, b))

    # Verify complete source text coverage with no silent drops or duplication.
    painted = []
    for node_id in sorted(source_parts):
        segs = sorted(source_parts[node_id])
        prev_end = -1
        for begin, end, chunk in segs:
            require(begin >= prev_end, ('overlapping source range', node_id, begin, prev_end))
            prev_end = end
            painted.append(chunk)
    compact = ''.join(''.join(painted).split())
    require(compact == expected_compact,
            ('source text mismatch', len(compact), len(expected_compact), compact[:80], expected_compact[:80]))

    if scroll:
        require(not repeated_headers, ('repeated headers in continuous mode', len(repeated_headers)))
    else:
        for h in repeated_headers:
            require(any(w in h['text'] or h['text'].strip() in w for w in header_words),
                    ('unexpected generated text', h['text']))
        for f in d['columnFragments']:
            require(f['vertical'], ('fragment not vertical', f))
            rows = [t for t in text if f['begin'] <= t['command'] < f['end']]
            require(all(inside(f, t) for t in rows), ('track overflow', f))

    anchors = {a['id']: a for a in d['anchors']}
    require(len(anchors) == len(d['anchors']), 'duplicate anchor id')
    return anchors, repeated_headers


def check_watch(exe, folder, extended):
    quote = folder / 'watch.quote'
    ref = run_render(exe, WATCH, folder, 'watch-ref', 375, 640,
                     '--writing-mode', 'horizontal-tb',
                     '--highlight', 'A dozen tiny brass rings', '--save-quote', str(quote))
    selection = ref['selection']
    require(selection['text'] == 'A dozen tiny brass rings', ('bad quote', selection))
    expected = ''.join(
        ''.join(t['text'] for t in sorted((t for t in ref['text'] if t['node'] != 0),
                                          key=lambda t: (t['node'], t['begin']))).split()
    )

    records = []
    sizes = [(375, 640), (640, 740)] if not extended else [(375, 640), (480, 560), (640, 740), (768, 960)]
    for mode in ('vertical-rl', 'vertical-lr'):
        rl = mode == 'vertical-rl'
        for w, h in sizes:
            layouts = ['auto', 'balance', 'scroll'] if extended else (['auto', 'scroll'] if w == 375 else ['balance'])
            for layout in layouts:
                scroll = layout == 'scroll'
                cols = 2 if (not scroll and h >= 700) else 1
                extra = ['--continuous'] if scroll else ['--columns', str(cols), '--column-fill', layout]
                strategies = ['greedy', 'optimized'] if extended else ['optimized']
                for strat in strategies:
                    tag = f'watch-{mode}-{w}x{h}-{layout}-{strat}'
                    d = run_render(exe, WATCH, folder, tag, w, h,
                                   '--writing-mode', mode, '--paragraph', strat,
                                   '--cache-replay', '--resume', '--load-quote', str(quote), *extra)
                    anchors, reps = verify_scene(d, selection, expected, scroll, ('Time', 'Tide', 'Log', 'entry'))
                    require(len(d['images']) == 1, ('missing buoy image', d['images']))
                    # Opening prose, table and closing prose follow block progression.
                    if scroll:
                        pre, tbl, post = anchors['opening'], anchors['watch'], anchors['close']
                        if rl:
                            require(tbl['x'] + tbl['width'] <= pre['x'] + 0.02 and
                                    post['x'] + post['width'] <= tbl['x'] + 0.02, ('rl order', pre, tbl, post))
                        else:
                            require(tbl['x'] + 0.02 >= pre['x'] + pre['width'] and
                                    post['x'] + 0.02 >= tbl['x'] + tbl['width'], ('lr order', pre, tbl, post))
                    else:
                        if len(d['pages']) > 2:
                            require(len(reps) > 0, ('expected repeated headers on multi-page watch', tag))
                    records.append(dict(fixture='watch', mode=mode, size=[w, h], columns=cols,
                                        layout=layout, strategy=strat, pages=len(d['pages']),
                                        resumes=d['pageResumes'], repeatedHeaderCmds=len(reps)))
    return records


def check_cjk_specimen(exe, folder, extended):
    specimen = folder / 'cjk-table.xhtml'
    specimen.write_text('''<!DOCTYPE html>
<html xmlns="http://www.w3.org/1999/xhtml" lang="ja">
<head><title>海辺の記録</title><style>
  html, body, p, table, caption, thead, tbody, tr, th, td { margin: 0; padding: 0; border: 0; }
  body { padding: 16px; font: 16px/22px serif; color: #1f2e2b; }
  #pre { margin: 0 0 0 10px; }
  #post { margin: 0 10px 0 0; }
  table { height: 85%; margin: 12px 8px 18px 6px; border-spacing: 3px 5px; table-layout: fixed; }
  caption { margin: 4px 2px 6px 4px; padding: 2px 3px; text-align: center; }
  thead th { background: #194948; color: #ffffff; padding: 4px 5px; }
  td { padding: 3px 6px 5px 4px; border-bottom: 1px solid #8ea8a3; }
  .tcy { text-combine-upright: all; }
  .bot { vertical-align: bottom; }
</style></head>
<body>
<p id="pre">海辺の駅に降りた。</p>
<table id="ledger">
  <caption id="cap">夏の記録</caption>
  <colgroup><col style="height:56px"/><col style="height:64px"/><col/></colgroup>
  <thead><tr id="hdr"><th id="h1"><a href="#pre">時計</a></th><th>ホーム</th><th>記録</th></tr></thead>
  <tbody>
    <tr><td id="b0" colspan="3">朝の光</td></tr>
    <tr><td id="s0" rowspan="2"><span class="tcy">07</span>時</td><td id="v1">一番</td><td id="n1">小さな島を一つずつ数えた。</td></tr>
    <tr><td id="v2">二番</td><td id="n2"><a id="jump" href="#post">防波堤</a>の先から島へ続く。</td></tr>
    <tr><td class="bot"><span class="tcy">12</span>時</td><td>A線</td><td id="long">窓を開けると、朝の光が遠くの波から線路の上まで伸びてきた。私はその光を指でたどりながら、まだ名前も知らない小さな島を一つずつ数えた。母は何も言わず、私が七つ目を見つけるまでそばに立っていた。やがて踏切の音がして、松の枝が揺れ、時計の針から小鳥が飛び立った。白い電車が一両だけ、朝もやの中から姿を現した。</td></tr>
    <tr><td><span class="tcy">27</span>番</td><td>B線</td><td><ruby>海辺<rt>うみべ</rt></ruby>の地図を開く。</td></tr>
  </tbody>
</table>
<p id="post">今日の海を描いた。</p>
</body></html>''', encoding='utf-8')

    quote = folder / 'cjk.quote'
    ref = run_render(exe, specimen, folder, 'cjk-ref', 340, 520,
                     '--font', str(JP_FONT), '--writing-mode', 'horizontal-tb',
                     '--highlight', '時計の針から小鳥が飛び立った', '--save-quote', str(quote))
    selection = ref['selection']
    require(selection['text'] == '時計の針から小鳥が飛び立った', ('bad cjk quote', selection))
    expected = ''.join(
        ''.join(t['text'] for t in sorted((t for t in ref['text'] if t['node'] != 0),
                                          key=lambda t: (t['node'], t['begin']))).split()
    )

    records = []
    sizes = [(220, 380), (420, 680)] if not extended else [(200, 340), (220, 380), (320, 480), (420, 680)]
    for mode in ('vertical-rl', 'vertical-lr'):
        rl = mode == 'vertical-rl'
        for w, h in sizes:
            layouts = ['auto', 'balance', 'scroll'] if extended else (['auto', 'scroll'] if w < 300 else ['balance'])
            for layout in layouts:
                scroll = layout == 'scroll'
                cols = 2 if (not scroll and h >= 600) else 1
                extra = ['--continuous'] if scroll else ['--columns', str(cols), '--column-fill', layout]
                for strat in (['greedy', 'optimized'] if extended else ['optimized']):
                    tag = f'cjk-{mode}-{w}x{h}-{layout}-{strat}'
                    d = run_render(exe, specimen, folder, tag, w, h,
                                   '--font', str(JP_FONT), '--writing-mode', mode,
                                   '--paragraph', strat, '--cache-replay', '--resume',
                                   '--load-quote', str(quote), *extra)
                    anchors, reps = verify_scene(d, selection, expected, scroll, ('時計', 'ホーム', '記録'))
                    # Links must appear once each (never duplicated by repeated headers).
                    hrefs = [l['href'] for l in d['links']]
                    require(hrefs.count('#pre') == 1 and hrefs.count('#post') == 1, ('link count', tag, hrefs))
                    jump_link = next(l for l in d['links'] if l['href'] == '#post')
                    ink = ''.join(t['text'] for t in d['text'] if inside(jump_link, t))
                    require(ink == '防波堤', ('vertical table cell link hit', tag, ink))
                    # Caption stays aligned within table inline bounds (Y).
                    cap, tbl = anchors['cap'], anchors['ledger']
                    require(cap['y'] >= tbl['y'] - 0.02 and
                            cap['y'] + cap['height'] <= tbl['y'] + tbl['height'] + 0.02,
                            ('caption vertical alignment', cap, tbl))
                    # Rowspan anchor merges across v1 and v2 when both sit on the same page.
                    s0, v1, v2 = anchors['s0'], anchors['v1'], anchors['v2']
                    if scroll or int(v1['y'] // h) == int(v2['y'] // h):
                        if abs(v1['y'] - v2['y']) < 0.02:
                            x0 = min(v1['x'], v2['x'])
                            x1 = max(v1['x'] + v1['width'], v2['x'] + v2['width'])
                            require(abs(s0['x'] - x0) < 0.05 and abs((s0['x'] + s0['width']) - x1) < 0.05,
                                    ('rowspan anchor union', mode, s0, v1, v2))
                    if not scroll and len(d['pages']) > 1:
                        require(len(reps) > 0, ('expected repeated cjk header', tag))
                    records.append(dict(fixture='cjk', mode=mode, size=[w, h], columns=cols,
                                        layout=layout, strategy=strat, pages=len(d['pages']),
                                        resumes=d['pageResumes'], repeatedHeaderCmds=len(reps)))

    # An orthogonal cell inside a vertical table is approximated and reported.
    bad = folder / 'orthogonal.xhtml'
    bad.write_text('<!DOCTYPE html><html xmlns="http://www.w3.org/1999/xhtml"><head><style>'
                   'body{writing-mode:vertical-rl}td{writing-mode:horizontal-tb}'
                   '</style></head><body><table><tr><td>Mix</td></tr></table></body></html>',
                   encoding='utf-8')
    res = subprocess.run([str(exe), str(bad), '--writing-mode', 'auto', '--width', '300', '--height', '400',
                          '--output', str(folder / 'bad.png'), '--json', str(folder / 'bad.json')],
                         capture_output=True, text=True)
    require(res.returncode == 0, res.stderr)
    scene = json.loads((folder / 'bad.json').read_bytes())
    require(any('writing' in w for w in scene['warnings']), ('orthogonal cell was not reported', scene['warnings']))
    require(''.join(t['text'] for t in scene['text']).strip() == 'Mix', 'orthogonal cell lost its text')
    return records


def main():
    exe = Path(sys.argv[1]).resolve()
    extended = len(sys.argv) > 2
    with TemporaryDirectory() as tmp:
        folder = Path(tmp)
        records = check_watch(exe, folder, extended) + check_cjk_specimen(exe, folder, extended)
        if extended:
            Path(sys.argv[2]).write_text(json.dumps(records, ensure_ascii=False, indent=2) + '\n',
                                         encoding='utf-8')
        print('Checked', len(records), 'vertical table layouts and',
              sum(r['resumes'] for r in records), 'cold restarts')


if __name__ == '__main__':
    main()
