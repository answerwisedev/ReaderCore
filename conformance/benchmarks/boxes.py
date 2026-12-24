"""Block inline size, page geometry and reader-specific overflow policy."""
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


def require(ok, msg):
    if not ok:
        raise ValueError(msg)


def verify(exe, directory):
    chapter, png, report = (directory/f for f in ('case.xhtml', 'sheet.png', 'report.json'))
    shutil.copyfile(HERE.parent/'layout/assets/hermit.svg', directory/'hermit.svg')

    def page(styles, body='A', mode='horizontal-tb', direction='ltr', width=400, height=420,
             ordinal=1, extra='', size=16):
        chapter.write_text(f'<!doctype html><html><style>html{{writing-mode:{mode}}}'
            f'body{{direction:{direction};margin:30px 20px}}p{{margin:0;font:{size}px/1.5 serif;{styles}}}'
            f'{extra}</style><body><p id="target">{body}</p></body></html>')
        subprocess.run([exe,chapter,'--width',str(width),'--height',str(height),'--writing-mode','auto',
                        '--page',str(ordinal),'--output',png,'--json',report,'--resume','--cache-replay'],
                       timeout=45,check=True,stdout=subprocess.DEVNULL)
        d = json.loads(report.read_bytes())
        require(not d['missingGlyphs'] and not d['warnings'], str(d['warnings']))
        return d

    for name,mode,direction,css,expected in json.loads((HERE/'boxes.json').read_text()):
        d = page(css, mode=mode, direction=direction)
        anchor, = d['anchors']
        first = d['text'][0]
        axis,extent,origin = ('x','width',20) if mode == 'horizontal-tb' else ('y','height',30)
        actual = [anchor[axis]-origin, anchor[extent], first[axis]-anchor[axis]]
        require(actual == expected, f'{name}: expected {expected}, got {actual}')

    # Finite tracks constrain desktop widths and keep negative edges inside the sheet.
    for width in [240,400,760]:
        for size in [16,24]:
            d = page('width:580px;margin:auto;padding:0 8px;box-sizing:border-box',
                     'The boat crossed the bay. '*4,width=width,size=size)
            expected = min(580,width-40)
            a, = d['anchors']
            require(a['width'] == expected and a['x'] == (width-expected)/2, 'reader measure')
            for t in d['text']:
                require(t['x'] >= a['x']+8 and t['x']+t['width'] <= a['x']+expected-8, 'overflow')
    d = page('margin:0 -90px')
    require(d['anchors'][0]['x'] == 0 and d['anchors'][0]['width'] == 400, 'bleed at page edge')
    d = page('margin:0 -12px', 'A long day at the beach. '*7,
             extra='body{column-count:2;column-gap:20px}')
    require(d['anchors'][0]['width'] == 170, 'bleed into column gap')
    d = page('margin:0 -12px','<img src="hermit.svg"/>'+'A day by the sea. '*74,
             extra='img{float:left;width:80px;height:80px;margin-right:8px}')
    require(d['images'][0]['x'] == 8 and d['text'][0]['x'] == 96 and
            min(t['x'] for t in d['text']) == 8 and d['pageResumes'], 'bleed around image')

    # Page-local coordinates. Only the opening and closing fragments paint
    # the horizontal edges. Side rules continue through the middle sheet.
    css = 'width:240px;margin:auto;box-sizing:border-box;border:4px solid #008080;padding:8px'
    body = 'We found a shell. '*23
    data = page(css,body,height=210)
    count = len(data['pages'])
    require(count >= 3 and data['pageResumes'] == count-1, 'cold restart coverage')
    for ordinal in [1,2,count]:
        d = page(css,body,height=210,ordinal=ordinal)
        pixel = read_png(png)
        teal = (0,128,128,255)
        first = next(t for t in d['text'] if (ordinal-1)*210 <= t['y'] < ordinal*210)
        y = int(first['y']%210 + first['height']/2)
        require(pixel(82,y) == pixel(318,y) == teal, 'missing side rule')
        require((pixel(140,31) == teal) == (ordinal == 1), 'opening edge repeated')
        require(any(pixel(140,y) == teal for y in range(40,180)) == (ordinal == count),
                'closing edge at incorrect fragment')
    print('Verified paragraph geometry, RTL, both vertical axes, bleed, reflow and fragmented borders')


if __name__ == '__main__':
    with TemporaryDirectory() as folder:
        verify(sys.argv[1],Path(folder))
