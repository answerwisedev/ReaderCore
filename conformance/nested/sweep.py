"""Stress a chapter with a floated image inside a quotation at changing reader sizes."""
from itertools import product
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory

HERE = Path(__file__).resolve().parent.parent
SOURCE = (HERE/'layout/shore.xhtml').read_text().replace('assets/', '')


def overlaps(a, b):
    def span(axis, size):
        return min(a[axis]+a[size], b[axis]+b[size]) - max(a[axis], b[axis])
    return span('x', 'width') > .01 and span('y', 'height') > .01


def run(exe, root, width, height, size, side):
    chapter, png, report = (root/f for f in ('story.xhtml', 'page.png', 'report.json'))
    source = SOURCE.replace('18px/26px', f'{size}px/1.45')
    if side == 'right':
        source = source.replace('float:left', 'float:right').replace('0 12px 6px 0', '0 0 6px 12px')
    chapter.write_text(source)
    subprocess.run([exe, chapter, '--width', str(width), '--height', str(height),
                    '--font', HERE/'fonts/SourceSerif4-Regular.otf', '--writing-mode', 'auto',
                    '--resume', '--cache-replay', '--output', png, '--json', report],
                   check=True, timeout=45, stdout=subprocess.DEVNULL)
    d = json.loads(report.read_bytes())
    entry = dict(width=width, height=height, size=size, side=side,
                 pages=len(d['pages']), resumes=d['pageResumes'])
    expected = re.sub('<[^>]+>', '', source.split('<body>')[1])
    text = ''.join(t['text'] for t in d['text'])
    if ''.join(text.split()) != ''.join(expected.split()):
        raise ValueError(('reading order', entry))
    ids = [a['id'] for a in d['anchors']]
    if sorted(ids) != ['later', 'pool', 'quote', 'shore', 'story']:
        raise ValueError(('anchors', entry))
    if d['warnings'] or d['missingGlyphs'] or entry['resumes'] != entry['pages']-1:
        raise ValueError(('render or checkpoint', entry))
    image, = d['images']
    if any(overlaps(t, image) for t in d['text']):
        raise ValueError(('image overlap', entry))
    if any(t['x'] < 19.99 or t['x']+t['width'] > width-19.99 for t in d['text']):
        raise ValueError(('outer edges', entry))
    return entry


if __name__ == '__main__':
    with TemporaryDirectory() as folder:
        shutil.copyfile(HERE/'layout/assets/hermit.svg', Path(folder)/'hermit.svg')
        cases = product([260,320,375,520,760], [230,320,540], [15,18,22,26], ['left','right'])
        rows = [run(sys.argv[1], Path(folder), *case) for case in cases]
        if len(sys.argv) > 2:
            Path(sys.argv[2]).write_text(json.dumps(rows, indent=2))
        print(len(rows), 'layouts,', sum(r['pages'] for r in rows), 'pages,',
              sum(r['resumes'] for r in rows), 'resumes')
