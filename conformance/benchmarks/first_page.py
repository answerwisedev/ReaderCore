"""Check and optionally measure the first committed Flow page on a full column."""
import argparse
import json
from pathlib import Path
import platform
import signal
import subprocess
import sys
from tempfile import TemporaryDirectory

sys.dont_write_bytecode = True
from render import FONT, deadline, digest, measure, summarize


def source(count, gap="", opening="", lines=10):
    return ('<!doctype html><html lang="en"><style>body,p{margin:0;font-size:16px;'
            'line-height:24px;orphans:2;widows:2}</style><body><p' + opening + '>' +
            '<br/>'.join(['Line'] * lines) + '</p>' + gap +
            ('<p id="next">' + 'shore the breeze ' * count + '</p>' if count else '') + '</body></html>')


def require(ok, why):
    if not ok:
        raise ValueError(why)


def check(args, folder):
    chapter, image, report, preview = [folder / name for name in
                                       ('story.xhtml', 'page.png', 'page.json', 'preview.png')]

    def render(exe, first, extra=(), timed=False):
        flags = ['--first-page'] if first else ['--writing-mode', 'auto', '--preview', preview]
        cmd = list(map(str, [exe, chapter, '--width', 400, '--height', 240, '--font', FONT,
                            '--output', image, '--json', report, *flags, *extra]))
        if timed:
            wall, rss = measure(cmd)
        else:
            subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL, timeout=30)
        d = json.loads(report.read_bytes())
        require(not d['warnings'] and not d['missingGlyphs'], 'unexpected diagnostics')
        if not first:
            require(image.read_bytes() == preview.read_bytes(), 'preview drift')
        if first:
            require(d['firstPageOnly'] and len(d['pages']) == 1, 'prefix scope')
            require(d['layoutComplete'] == ('LayoutComplete' in dict(d['milestonesMs'])), 'completion')
        m = d['timingsMs']
        if 'firstSlot' in m:
            require(m['open'] <= m['flowReady'] <= m['firstSlot'] <= m['toFrame'], 'timestamps')
        if timed:
            return d, digest(image), dict(firstPaintMs=m.get('previewPaint', m['toFrame']),
                frameMs=m['toFrame'], layoutMs=m['layout'], peakRssBytes=rss, wallMs=wall)
        return d, digest(image)

    for count, gap, opening, lines, extra in [
            (40, '', '', 10, []), (40, '<p id="edge"> </p>', '', 10, ['--reading-order']),
            (40, '<p style="height:24px"></p>', '', 9, []),
            (40, '', ' style="break-before:left"', 10, ['--first-side', 'right']),
            (0, '', '', 2, []), (40, '', '', 10, ['--paragraph', 'optimized'])]:
        chapter.write_text(source(count, gap, opening, lines))
        full, png = render(args.exe, False, extra)
        for flags in [extra, [*extra, '--cache-replay']]:
            part, h = render(args.exe, True, flags)
            require(h == png and part['pages'] == full['pages'][:1], 'first physical page changed')
            require(part['layoutComplete'] == (count == 0), 'unexpected tail work')
            require(part['text'] == full['text'][:len(part['text'])] and
                    ''.join(t['text'] for t in part['text']) == 'Line'*lines, 'wrong source/glyphs')
            require(part['anchors'] == [a for a in full['anchors'] if a['y'] < 240], 'wrong first-page anchors')
            if 'edge' in gap:
                anchors = {a['id']: a['y'] for a in full['anchors']}
                require(anchors['edge'] == anchors['next'] == 240, 'lost empty boundary anchor')
            if lines == 10 and not gap:
                require(len(part['paragraphStats']) == 1, 'unseen paragraph prepared')
    for bad in [['--continuous'], ['--page', '2'], ['--resume'], ['--spread', 'rtl']]:
        test = subprocess.run([args.exe, chapter, '--first-page', '--output', image, *bad],
                              capture_output=True, timeout=10)
        require(test.returncode != 0 and b'--first-page' in test.stderr, 'invalid flags accepted')
    print('First physical page, anchors, glyph ranges, cache replay and tail deferral verified')
    if not args.before:
        return
    chapter.write_text(source(400))
    cases = [('prior', args.before, False), ('current', args.exe, False), ('first', args.exe, True)]
    result = dict(platform=platform.platform(), samples=args.samples, font=digest(FONT),
                  source=digest(chapter), prior=digest(args.before), current=digest(args.exe))
    rows = {name: [] for name, _, _ in cases}
    ref = None
    for i in range(-1, args.samples):
        for name, exe, first in cases:
            d, png, row = render(exe, first, timed=True)
            if ref is None:
                ref = d
                result['png'] = png
                result['pages'] = len(d['pages'])
            require(png == result['png'], 'first frame mismatch')
            if not first:
                for k in ['text','pages','anchors','flowFragments','fragments','links']:
                    require(d[k] == ref[k], 'changed '+k)
            else:
                require(len(d['paragraphStats']) == 1 and not d['layoutComplete'], 'tail leak')
            if i >= 0:
                rows[name].append(row)
        cases = cases[1:] + cases[:1]
    result['runs'] = rows
    result['summary'] = {k:summarize(v) for k,v in rows.items()}
    args.output.write_text(json.dumps(result, indent=2)+'\n')
    print(result['summary'])


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('exe', type=Path)
    parser.add_argument('--before', type=Path)
    parser.add_argument('--output', type=Path, default=Path('first-page.json'))
    parser.add_argument('--samples', type=int, default=20)
    args = parser.parse_args()
    if args.before:
        if not 1 <= args.samples <= 200 or sys.platform not in ('linux', 'darwin'):
            parser.error('Benchmark requires 1 to 200 samples on Linux or macOS')
        signal.signal(signal.SIGALRM, deadline)
    with TemporaryDirectory() as tmp:
        check(args, Path(tmp))
