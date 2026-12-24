"""Check vertical note geometry, source identity, backlinks and cold resume."""
import json
from pathlib import Path
import sys
from tempfile import TemporaryDirectory

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT/'experiments'), str(ROOT/'typography')]
from check import COAST, build, render, require
from source_map import mapped

HTML = (ROOT/'experiments/coast/harbor.xhtml').read_bytes()
LABELS = {'#short-note':'[1]', '#long-note':'[2]', '#short-ref':'回到北堤', '#long-ref':'回到信件'}


def inside(outer, inner):
    return all(outer[k]-.01 <= inner[k] and inner[k]+inner[size] <= outer[k]+outer[size]+.01
               for k, size in [('x','width'),('y','height')])


def validate(d, selection, scroll):
    require(not d['warnings'] and d['cacheBytes'] and d['footnotesInFlow'] != scroll, 'note mode')
    require(d['pageResumes'] == (0 if scroll else len(d['pages'])-1), 'restart count')
    source = mapped(d, HTML)
    require(d['selection'] == selection and d['highlights'], 'changed quote')
    text = d['text']
    for mark in d['highlights']:
        require(any(t['node'] == selection['start'][0] and inside(mark, t) for t in text),
                'highlight lost its note')
    anchors = {a['id']:a for a in d['anchors']}
    require(len(anchors) == len(d['anchors']), 'duplicated target')
    require({l['href'] for l in d['links']} == set(LABELS), 'missing target')
    for href, label in LABELS.items():
        links = [l for l in d['links'] if l['href'] == href]
        require(all(bool(l['footnote']) == href.endswith('-note') for l in links), 'link role')
        ink = ''.join(t['text'] for t in text if any(inside(l, t) for l in links))
        require(ink == label, ('link hit region', href, ink))
        if href.endswith('-note'):
            ref = anchors[href[1:-4]+'ref']
            require(inside(links[0], ref), ('citation target', ref))
            if not scroll:
                require(int(ref['y']//d['height']) == int(anchors[href[1:]]['y']//d['height']),
                        'first note line separated from reference')
    if scroll:
        require(d['sceneWidth'] > d['width'], 'continuous specimen too short')
        return
    rl = d['writingMode'] == 'vertical-rl'
    continued = 0
    for f in d['columnFragments']:
        rows = [t for t in text if f['begin'] <= t['command'] < f['end']]
        require(rows and f['vertical'] and all(inside(f, t) for t in rows), ('track overflow', f))
        body, notes = [], []
        for t in rows:
            key = source[t['node']][0]
            (notes if key in ('short-note','long-note') else body).append(t)
        if not notes:
            continue
        continued += any(source[t['node']][0] == 'long-note' for t in notes)
        if body:
            left, right = (notes, body) if rl else (body, notes)
            require(max(t['x']+t['width'] for t in left) <= min(t['x'] for t in right)+.01,
                    ('note overlaps main story', f))
    require(continued > 1, 'letter never continued')


def check(exe, folder, extended):
    book = folder/COAST.name
    book.write_bytes(build(COAST))
    quote = folder/'letter.quote'
    reference = render(exe, book, 1, 360, 540, '--writing-mode', 'horizontal-tb',
                       '--highlight', '橙色的大伞', '--save-quote', quote)
    selection = reference['selection']
    require(selection['text'] == '橙色的大伞', 'missing selection')
    records = []
    for mode in ('vertical-rl','vertical-lr'):
        sizes = [(360,540), (640,740)] if not extended else [(320,480),(360,540),(480,700),(640,740)]
        for w, h in sizes:
            layouts = ['auto','balance','balance-all','scroll'] if extended else (
                ['auto','scroll'] if w == 360 else ['balance'])
            for layout in layouts:
                scroll = layout == 'scroll'
                columns = 2 if h >= 700 else 1
                extra = ['--continuous'] if scroll else ['--columns',str(columns),'--column-fill',layout]
                for strategy in (['greedy','optimized'] if extended else ['optimized']):
                    d = render(exe, book, 1, w, h, '--writing-mode', mode, '--cache-replay', '--resume',
                               '--paragraph', strategy, '--load-quote', quote, *extra)
                    validate(d, selection, scroll)
                    records.append(dict(mode=mode, size=[w,h], columns=1 if scroll else columns,
                                        layout=layout, strategy=strategy, pages=len(d['pages']),
                                        resumes=d['pageResumes'], selection=d['selection']))
    return records


if __name__ == '__main__':
    with TemporaryDirectory() as tmp:
        rows = check(Path(sys.argv[1]).resolve(), Path(tmp), len(sys.argv) > 2)
        if len(sys.argv) > 2:
            Path(sys.argv[2]).write_text(json.dumps(rows, ensure_ascii=False, indent=2))
        print('Checked', len(rows), 'layouts and', sum(r['resumes'] for r in rows), 'cold restarts')
