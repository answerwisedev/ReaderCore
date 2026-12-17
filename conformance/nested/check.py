"""Nested containing blocks, source order and fragmented decoration."""
import json
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[1]/'examples/render'))
from test_paint import read_png


def require(ok, message):
    if not ok:
        raise ValueError(message)


def verify(exe, folder):
    chapter, png, report = (folder/f for f in ('story.xhtml', 'sheet.png', 'report.json'))
    shutil.copyfile(HERE.parent/'layout/assets/hermit.svg', folder/'hermit.svg')

    def render(source, width=400, height=420, page=1):
        chapter.write_text(source)
        subprocess.run([exe, chapter, '--width', str(width), '--height', str(height),
                        '--font', HERE.parent/'fonts/SourceSerif4-Regular.otf',
                        '--page', str(page), '--writing-mode', 'auto', '--cache-replay', '--resume',
                        '--output', png, '--json', report], check=True, timeout=45, stdout=subprocess.DEVNULL)
        d = json.loads(report.read_bytes())
        require(not d['warnings'] and not d['missingGlyphs'], d['warnings'])
        require(d['flowResumes'] == len(d['pages'])-1, 'restart count')
        a = {r['id']: r for r in d['anchors']}
        require(len(a) == len(d['anchors']), 'repeated anchor')
        return d, a

    shore = (HERE.parent/'layout/shore.xhtml').read_text().replace('assets/', '')
    for width in (320, 400, 520, 760):
        d, a = render(shore, width, 620)
        track = min(width-40, 420)
        left = (width-track)/2
        x = left + track*.1 + 3
        measure = track*.8 - 3
        require(set(a) == {'story', 'shore', 'quote', 'pool', 'later'}, 'source ids')
        require(a['story']['x'] == a['shore']['x'] == left, 'centering')
        require(a['quote']['x'] == left+track*.05 and a['quote']['width'] == track*.9,
                'wrapper id moved to first floating image')
        require(a['pool']['y'] == a['quote']['y']+12, 'opening padding')
        require(a['pool']['x'] == a['later']['x'] == x and a['pool']['width'] == measure,
                'inherited containing track')
        image, = d['images']
        require(image['x'] == x and abs(image['width']-measure*.28) < .001, 'image percentage')
        lines = [t for t in d['text'] if a['pool']['y'] <= t['y'] < a['later']['y']+a['later']['height']]
        require(lines and lines[0]['x'] >= x+image['width']+11.999 and
                any(t['x'] == x and t['y'] >= image['y']+image['height'] for t in lines),
                'float exclusion and release')

    base = '<!doctype html><style>body{margin:20px;font:16px/24px serif}p{margin:0}'
    mixed = base + ('article{width:80%;margin:auto}section{padding:0 10px}</style>'
                    '<article id="root">One <em>two</em><section id="box">'
                    '<p id="a">three</p>four <strong>five</strong><p id="b">six</p>'
                    '</section>seven</article>')
    d, a = render(mixed)
    require(''.join(''.join(t['text'] for t in d['text']).split()) == 'Onetwothreefourfivesixseven',
            'mixed text and paragraph source order')
    require(a['a']['x'] == a['b']['x'] == 66 and a['box']['x'] == 56, 'mixed inset')

    d, a = render(base + '</style><body>Open <em>here</em><section><p>First</p>'
                  '<p>Second</p></section>End</body>')
    require(''.join(''.join(t['text'] for t in d['text']).split()) == 'OpenhereFirstSecondEnd',
            'anonymous body blocks')

    inset = base + ('article{width:260px;margin:auto;padding:10px;border:2px solid teal}'
                    'table{width:80%;margin:auto;border-spacing:0}figure{margin:0}'
                    'img{width:50%}</style>')
    d, a = render(inset + '<article id="wrap"><table id="grid"><tr><td>Cell</td></tr>'
                  '</table><figure id="plate"><img src="hermit.svg"/></figure></article>')
    require(a['wrap']['x'] == 58 and a['grid']['x'] == 96 and a['grid']['width'] == 208 and
            a['grid']['y'] == 32 and a['plate']['x'] == 70 and d['images'][0]['width'] == 130,
            'nested table or figure origin')

    d, a = render(base + 'body{column-count:2;column-gap:20px;column-fill:auto}'
                  'section{width:80%;margin:auto}</style><article><section id="cols">'
                  '<p id="one">First</p><p style="break-before:column" id="two">Second</p>'
                  '</section></article>')
    require(a['one']['x'] == 37 and a['two']['x'] == 227 and a['two']['width'] == 136,
            'nested column progression')

    for mode in ('vertical-rl', 'vertical-lr'):
        d, a = render(base + 'html{writing-mode:'+mode+'}article{height:240px;margin:auto}'
                      'section{padding:20px 0}p{height:50%;margin:auto}</style>'
                      '<article id="book"><section id="group"><p id="last">Test</p></section></article>')
        require(a['book']['y'] == 90 and a['last']['y'] == 160 and a['last']['height'] == 100,
                'vertical containing block')

    forced = base + ('section{break-before:page;break-after:page}</style><article><p>Start</p>'
                     '<section id="jump"><p id="inside">Middle</p></section><p id="end">End</p></article>')
    d, a = render(forced)
    require(len(d['pages']) == 3 and a['jump']['y'] == a['inside']['y'] == 440 and
            a['end']['y'] == 860, 'forced boundary transfer')

    story = (base + 'article{margin:auto;width:300px;border:4px solid teal;padding:6px}'
             'section{margin:0;border:3px solid red;padding:5px}p+p{margin-top:12px}</style>'
             '<article id="chapter"><section id="quote"><p id="a">First</p><p id="b">' +
             'In the bay we saw a crab. '*30 + '</p></section></article>')
    d, a = render(story, height=220)
    count = len(d['pages'])
    require(count >= 3 and a['chapter']['y'] == 20 and a['quote']['y'] == 30 and
            a['a']['y'] == 38 and a['b']['y'] == 74, 'nested fragment geometry')
    for page in range(1, count+1):
        render(story, height=220, page=page)
        pixel = read_png(png)
        for x, color in [(41, (0,128,128,255)), (51, (255,0,0,255))]:
            require(pixel(x, 42) == color, 'side missing on fragment')
            if page == 1:
                require(pixel(x, 68) == color, 'gap between siblings')
            require((pixel(160, 21 if x == 41 else 31) == color) == (page == 1), 'opening')
            require(any(pixel(160, y) == color for y in range(44,200)) == (page == count), 'closing')
    print('Verified nested text, floats, vertical layout, forced breaks and fragmented borders')


if __name__ == '__main__':
    with TemporaryDirectory() as tmp:
        verify(sys.argv[1], Path(tmp))
