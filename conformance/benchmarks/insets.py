"""Test paragraph content and margin boxes in both inline axes."""
import json
from pathlib import Path
from shutil import copyfile
import subprocess
import sys
from tempfile import TemporaryDirectory

ROOT = Path(__file__).resolve().parents[1]


def check(ok, reason):
    if not ok:
        raise ValueError(reason)


def verify(exe, root):
    copyfile(ROOT/'layout/assets/hermit.svg', root/'hermit.svg')
    source, png, report = [root / name for name in ('book.xhtml','page.png','page.json')]

    def draw(style, body, *args, jp=False):
        source.write_text('<!doctype html><style>body,p{margin:0;font:18px/26px serif}'+style+
                          '</style><body>'+body+'</body>', encoding='utf-8')
        font = ROOT/('experiments/fonts/FieldJP-Regular.otf' if jp else 'fonts/SourceSerif4-Regular.otf')
        subprocess.run([exe,source,'--width','400','--height','390','--font',font,'--output',png,
                        '--json',report,'--writing-mode','auto','--resume','--cache-replay',*args],
                       timeout=45, stdout=subprocess.DEVNULL, check=True)
        d = json.loads(report.read_bytes())
        check(not d['warnings'] and not d['missingGlyphs'], d['warnings'])
        return d

    prose = 'The tide turned and the little crab came back to the beach. '*12
    for side in ['left','right']:
        for nested in [True,False]:
            img = '<img src="hermit.svg">'
            body = ('' if nested else img)+'<p id="start">'+(img if nested else '')+prose+'</p>'
            d = draw('p{margin:0 10%;padding:0 12px}img{width:96px;height:96px;float:'+side+'}',body)
            check(d['flowResumes'] >= 1, 'no cold resume')
            image, = d['images']
            target, = d['anchors']
            check((target['x'],target['width']) == (40,320), 'padding removed from anchor')
            start = 52 if nested else 0
            check(image['x'] == (start if side == 'left' else 400-start-96), 'float origin')
            end = image['x'] + image['width']
            check(''.join(''.join(t['text'] for t in d['text']).split()) == ''.join(prose.split()), 'lost source')
            for t in d['text']:
                check(52 <= t['x'] and t['x']+t['width'] <= 348, 'paragraph escaped padding')
                if t['y'] < image['height']:
                    check(t['x'] >= end or t['x']+t['width'] <= image['x'], 'text overlaps float')
            beside = min(t['x'] for t in d['text'] if t['y'] < image['height'])
            check(beside == (end if side == 'left' else 52), 'double indentation')
            check(min(t['x'] for t in d['text'] if t['y'] > image['height']) == 52, 'stale exclusion')

    for mode in ['vertical-rl','vertical-lr']:
        d = draw('body{writing-mode:'+mode+'}p{margin:24px 0 34px;padding:6px 0 8px}',
                 '<p id="story">'+'海辺の駅から。'*65+'</p>', jp=True)
        check(d['flowResumes'] and d['anchors'][0]['height'] == 332, 'vertical box')
        for t in d['text']:
            y = t['y'] % 390
            check(y >= 30 and y+t['height'] <= 348, 'vertical inset')

    d = draw('body{column-count:2;column-gap:20px}p{margin:0 10%;padding:0 1px}',
             '<p>'+prose+'</p>')
    check(d['columns']['count'] == 2, 'missing columns')
    for t in d['text']:
        local = t['x'] % 210
        check(local >= 20 and local+t['width'] <= 170, 'wrong column basis')
    print('Paragraph insets, nested and sibling floats, vertical axes, columns and cold resume verified')


if __name__ == '__main__':
    with TemporaryDirectory() as folder:
        verify(sys.argv[1], Path(folder))
