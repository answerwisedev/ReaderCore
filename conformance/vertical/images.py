"""Upright images and source anchors in horizontal and vertical tracks."""
import json
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory

ROOT = Path(__file__).resolve().parent.parent
sys.dont_write_bytecode = True
sys.path.insert(0, str(ROOT/'experiments'))
from check import build, COAST, render as render_epub

MODES = ('vertical-rl', 'vertical-lr', 'horizontal-tb')


def require(ok, context):
    if not ok:
        raise ValueError(context)


def overlap(a, b):
    def extent(axis, length):
        return min(a[axis]+a[length], b[axis]+b[length])-max(a[axis], b[axis])
    return extent('x', 'width') > .001 and extent('y', 'height') > .001


def geometry(a):
    return [a[k] for k in ('x', 'y', 'width', 'height')]


def check(exe, tmp):
    source, report, png = (tmp/name for name in ('chapter.xhtml','page.json','page.png'))
    shutil.copyfile(ROOT/'layout/assets/hermit.svg', tmp/'hermit.svg')

    def render(mode, html, w=400, h=360, strategy='greedy', scroll=False):
        source.write_text(html)
        subprocess.run([exe, source, '--width', str(w), '--height', str(h), '--writing-mode', mode,
                        '--font', ROOT/'fonts/SourceSerif4-Regular.otf', '--paragraph', strategy,
                        '--output', png, '--json', report, '--cache-replay',
                        '--continuous' if scroll else '--resume'],
                       check=True, timeout=45, stdout=subprocess.DEVNULL)
        d = json.loads(report.read_bytes())
        require(not d['missingGlyphs'] and not d['warnings'], (mode, d['warnings']))
        if not scroll:
            require(d['pageResumes'] == len(d['pages'])-1, 'cold restart')
        a = {row['id']: row for row in d['anchors']}
        require(len(a) == len(d['anchors']), 'duplicate anchor')
        for image in d['images']:
            x, y, width, height = geometry(image)
            require(abs(width*3-height*4) < .001, ('orientation', image))
            require(x >= 19.999 and x+width <= d['sceneWidth']-19.999, (mode, image))
            require(y%h >= 19.999 and y%h+height <= h-19.999, ('track bounds', mode, image))
            require(not any(overlap(t, image) for t in d['text']), ('text overlap', mode, image))
        return d, a

    pair = (ROOT/'layout/vertical-floats.xhtml').read_text().replace('assets/', '')
    base = '<!doctype html><style>body{margin:20px;font:16px/24px serif}p,figure{margin:0}'
    for mode in MODES:
        vertical = mode != 'horizontal-tb'
        rl = mode == 'vertical-rl'
        expected = [[293,24],[293,272]] if rl else ([[31,24],[31,272]] if vertical else [[31,24],[293,24]])
        d, a = render(mode, pair)
        require(len(d['images']) == 2 and [geometry(a[k])[:2] for k in ('first','second')] == expected,
                ('asymmetric margins', mode, a))
        require(any(t['y' if vertical else 'x'] == 20 for t in d['text']), 'float did not release')
        inline = base + 'img{width:48px;margin:3px 6px;vertical-align:middle}</style>' + \
            '<p>A<img id="icon" src="hermit.svg"/>B</p>'
        d, a = render(mode, inline)
        require(geometry(a['icon']) == geometry(d['images'][0]) and
                geometry(a['icon'])[2:] == [48,36], 'inline dimensions or anchor')
        axis = 'y' if vertical else 'x'
        require(d['text'][0][axis] < a['icon'][axis] < d['text'][-1][axis], 'inline order')
        if not vertical:
            continue

        photo = '<img id="photo" src="hermit.svg"/>'
        css = 'figure{padding:4px}img{width:100%;display:block;margin:auto}figcaption{margin:6px 8px}'
        plate = '<figure id="plate">'+photo+'<figcaption id="label">Tide</figcaption></figure>'
        d, a = render(mode, base + css + '</style><p>Open</p>'+plate+'<p>End</p>', 240, 380)
        require(len(d['pages']) == 3, ('atomic plate', len(d['pages'])))
        require(all(380 <= a[k]['y'] < 760 for k in ('photo','plate','label')), 'split caption')
        require(a['photo']['width'] == 152 and a['photo']['y']+a['photo']['height']/2 == 570,
                ('fresh fit and centering', a))
        require(a['label']['height'] == 320 and (a['label']['x'] < a['photo']['x']) == rl,
                'caption track')
        d, a = render(mode, base + 'img{height:25%;margin:auto}</style>'+photo)
        require((a['photo']['y'], a['photo']['height']) == (140, 80), 'percentage basis')
        d, a = render(mode, base + 'body{column-count:2;column-gap:20px;column-fill:auto}'
                      'img{height:60%;break-before:column}</style><p>A</p>'+photo)
        require(a['photo']['y'] == 190 and a['photo']['height'] == 90, ('column', a))
        d, a = render(mode, base + 'img{width:360px}</style><p>Open</p>'+photo+'<p>End</p>',
                      220, 380, scroll=True)
        require(d['sceneWidth'] > 360 and a['photo']['width'] == 360, 'continuous')
        for strategy in ('greedy', 'optimized'):
            text = 'The tide turned. '*34
            for side in ('left','right'):
                body = '<p>One</p><p>Two</p><p>'+photo+text+'</p>'
                d, a = render(mode, base+'img{width:100px;float:'+side+';margin:4px}</style>'+body,
                              180, 280, strategy)
                require(len(d['pages']) > 2 and len(d['images']) == 1 and a['photo']['y'] >= 280,
                        ('deferred float', mode, strategy, a))
                visible = ''.join(t['text'] for t in d['text'])
                require(''.join(visible.split()) == 'OneTwo'+''.join(text.split()), 'lost source')
    print('Checked inline and floating images, captions, columns, continuous layout and cold resume')


def check_epub(exe, folder):
    # Both spines carry the same plate and caption, encoded as SVG and PNG.
    # Resolve a horizontal quote after changing the axis and page dimensions.
    book = folder/COAST.name
    book.write_bytes(build(COAST))
    quote = folder/'caption.quote'
    reference = {}
    for spine in (2, 3):
        saved = render_epub(exe, book, spine, 360, 540, '--writing-mode', 'horizontal-tb',
                       '--highlight', '灯塔', '--save-quote', quote)
        require(saved['selection']['text'] == '灯塔', 'missing quote')
        for w, h in ((360,540), (640,360)):
            for mode in MODES[:2]:
                d = render_epub(exe, book, spine, w, h, '--writing-mode', mode, '--load-quote', quote,
                           '--cache-replay', '--resume')
                require(not d['warnings'] and len(d['pages']) == 1, 'split plate')
                require(d['selection'] == saved['selection'], 'changed caption source range')
                picture, = d['images']
                require(abs(picture['width']*4-picture['height']*3) < .01, 'distorted plate')
                caption = next(a for a in d['anchors'] if a['id'] == 'caption')
                require(not overlap(caption, picture) and d['highlights'], 'caption overlap')
                for mark in d['highlights']:
                    for axis, extent in [('x','width'),('y','height')]:
                        require(caption[axis] <= mark[axis] and
                                mark[axis]+mark[extent] <= caption[axis]+caption[extent],
                                'highlight outside caption')
                key = mode, w, h
                areas = [geometry(picture), geometry(caption), d['highlights']]
                require(reference.setdefault(key, areas) == areas, 'PNG and SVG layout differ')


if __name__ == '__main__':
    with TemporaryDirectory() as folder:
        check(sys.argv[1], Path(folder))
        check_epub(Path(sys.argv[1]).resolve(), Path(folder))
