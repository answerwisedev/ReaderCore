"""Exercise fixed EPUB sessions without assuming a device, DPR or system fonts."""

from argparse import ArgumentParser
from hashlib import sha256
import json
from pathlib import Path
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory
from zipfile import ZipFile

sys.dont_write_bytecode = True
from publication import build, FONT, NAME, ROOT, SPINE
sys.path.insert(0, str(ROOT.parents[1] / 'examples/render'))
from test_paint import read_png


SIZES = ((390, 780), (960, 640), (1103, 731), (568, 320), (768, 1024), (1200, 800))
QUOTES = {1: 'Seven cranes at dusk', 2: 'Each leaves a little ladder', 3: 'A wing beats twice',
          5: 'I count seven birds', 6: 'The last light goes'}
LINKS = {1: 'west.xhtml#west', 2: 'east.xhtml#east', 3: 'west.xhtml#west',
         5: 'home.xhtml#home', 6: 'cover.xhtml#title'}


def require(condition, message):
    if not condition:
        raise AssertionError(message)


def digest(data):
    return sha256(data).hexdigest()


def center(b):
    return b['x'] + b['width'] / 2, b['y'] + b['height'] / 2


def inside(b, rect):
    return all(b[pos] >= rect[pos] - .001 and b[pos] + b[dim] <= rect[pos] + rect[dim] + .001
               for pos, dim in [('x', 'width'), ('y', 'height')])


def position(page, x, y):
    d = page['destination']
    return d['x'] + x * page['scale'], d['y'] + y * page['scale']


def same_color(pixel, x, y, expected):
    # Probe well inside a solid fill. Antialiasing at a color boundary
    # or the exact shape of a font outline is intentionally irrelevant.
    actual = pixel(int(x), int(y))[:3]
    require(max(abs(a - b) for a, b in zip(expected, actual)) <= 4,
            (x, y, actual, expected))


def painted(file, scene):
    pages, w, h = scene['pages'], scene['width'], scene['height']
    require(struct.unpack('>II', file.read_bytes()[16:24]) == (w, h), 'Page overflow resized the output')
    first = pages[0]
    if first['spine'] == 2 and len(pages) == 2:
        pixel = read_png(file)
        seam = pages[1]['destination']['x']
        for y, rgb in [(245, (255, 239, 186)), (360, (255, 204, 137)), (474, (16, 53, 66))]:
            for x in range(round(seam) - 2, round(seam) + 2):
                same_color(pixel, x, position(first, 0, y)[1], rgb)
    if first['spine'] == 6:
        pixel = read_png(file)
        same_color(pixel, *position(first, 625, 94), (255, 119, 86))
        outside = position(first, 655, 94)
        if outside[0] < w:
            same_color(pixel, *outside, (255, 255, 255))


def verify(scene, size, focus, expected, originals):
    w, h = size
    require(scene['layoutEngine'] == 'fixed' and not scene['warnings'] and not scene['missingGlyphs'],
            (focus, size, scene.get('warnings')))
    require(scene['width'] == w and scene['height'] == h and scene['spine'] == focus, 'Wrong viewport or spine')
    pages = scene['pages']
    require(tuple(p['spine'] for p in pages) == expected, ('Wrong pair', focus, expected, size))
    for page in pages:
        i, d = page['spine'], page['destination']
        width, height = (640, 480) if i == 6 else (480, 640)
        require((page['width'], page['height']) == (width, height), 'Authored viewport changed')
        scale = min(w / (width * len(pages)), h / height)
        require(abs(scale - page['scale']) < .00001 and abs(width * scale - d['width']) < .001
                and abs(height * scale - d['height']) < .001, 'Non-uniform page transform')
        require(abs(center(d)[1] - h / 2) < .001 and inside(d, dict(x=0, y=0, width=w, height=h)),
                'Uncentered or cropped sheet')
        if len(pages) == 1:
            require(page['side'] == 'center' and abs(center(d)[0] - w / 2) < .001, 'Uncentered single')
        for r in page['links'] + page['anchors'] + page['text'] + page['images']:
            require(r['display'] and inside(r['display'], d), (i, 'Unclipped', r))
        if i == 4:
            require(not page['text'] and page['mediaType'] == 'image/svg+xml', 'Expected a single SVG document')
        else:
            require(page['text'] and all(t['faces'] == ['book:EPUB/fonts/' + FONT.name] for t in page['text']),
                    (i, 'Unexpected font'))
            require({a['href'] for a in page['links']} == {LINKS[i]}, (i, 'Broken hyperlink'))
        require(len(page['images']) == 1, 'Expected a full page illustration')
        # The same CSS, publication and faces must yield one author scene
        # regardless of the current screen or the other page in the spread.
        key = [[{k: v for k, v in r.items() if k != 'display'} for r in page[field]]
               for field in ('text', 'anchors', 'links', 'images')]
        require(originals.setdefault(i, key) == key, (i, size, 'Author coordinates or source ranges changed'))
    if len(pages) == 2:
        left, right = sorted(pages, key=lambda p: p['destination']['x'])
        require((left['side'], right['side']) == ('left', 'right') and
                abs(left['destination']['x'] + left['destination']['width'] - right['destination']['x']) < .001,
                'Gap or overlapping pages')


def run(exe, book, work, size, spine, *flags, fail=False):
    image, report = work / 'page.png', work / 'layout.json'
    for f in [image, report]:
        f.unlink(missing_ok=True)
    args = [exe, book, '--width', size[0], '--height', size[1], '--spine', spine,
            '--output', image, '--json', report, *flags]
    result = subprocess.run(list(map(str, args)), cwd=work, capture_output=True, text=True, timeout=30)
    if fail:
        require(result.returncode == 1 and not image.exists(), (spine, flags, result.stderr))
        return result.stderr
    require(result.returncode == 0, (spine, size, flags, result.stderr))
    return json.loads(report.read_bytes()), image


def save(out, filename, image):
    key = 'pages/' + filename + '.png'
    data = image.read_bytes()
    if out:
        (out / key).write_bytes(data)
    return dict(path=key, sha256=digest(data))


def fixture(book, work, name, changes):
    path = work / (name + '.epub')
    with ZipFile(book) as src, ZipFile(path, 'w') as dst:
        for info in src.infolist():
            data = src.read(info)
            for old, new in changes.get(info.filename, ()):
                require(old in data, (name, old))
                data = data.replace(old, new)
            dst.writestr(info, data)
    return path


def drag(exe, book, work, size, scene, out, label):
    start = next(p for p in scene['pages'] if p['spine'] == 2)
    end = next(p for p in scene['pages'] if p['spine'] == 3)
    a, b = position(start, 315, 598), position(end, 81, 500)
    forward, image = run(exe, book, work, size, 2, '--drag', *a, *b)
    parts = forward['drag']
    require([r['spine'] for r in parts] == [2, 3] and parts[0]['text'].endswith('02') and
            'EAST BANK' in parts[1]['text'] and 'A win' in parts[1]['text'], (size, label, parts))
    require('The turn' in parts[1]['text'] and parts[1]['text'].count('The turn') == 1,
            'The document title leaked into the selection')
    for r, page in zip(parts, [start, end]):
        require(r['highlights'] and all(inside(box, page['destination']) for box in r['highlights']),
                'Highlight crossed a spine boundary')
    record = save(out, label + '-drag', image)
    reverse, image = run(exe, book, work, size, 3, '--cache-replay', '--drag', *b, *a)
    require(parts == reverse['drag'] and digest(image.read_bytes()) == record['sha256'],
            'Reverse drag changed reading order or highlights')
    return dict(image=record, segments=parts)


def variants(exe, book, work, out, originals):
    size = (960, 640)
    opf = 'EPUB/package.opf'
    rtl = fixture(book, work, 'rtl', {opf: [(b'direction="ltr"', b'direction="rtl"'),
                            (b'properties="page-spread-left"', b'properties="rendition:page-spread-right"'),
                            (b'properties="page-spread-right"', b'properties="page-spread-left"')]})
    rtl_scene, _ = run(exe, rtl, work, size, 3, '--cache-replay')
    verify(rtl_scene, size, 3, (2, 3), originals)
    require(rtl_scene['progression'] == 'rtl' and rtl_scene['pages'][0]['side'] == 'right', 'Lost RTL binding')
    rtl_drag = drag(exe, rtl, work, size, rtl_scene, out, 'rtl')
    single, _ = run(exe, book, work, size, 3, '--fixed-spread', 'single')
    verify(single, size, 3, (3,), originals)
    mixed = fixture(book, work, 'mixed', {
        opf: [(b'properties="page-spread-right"', b'properties="rendition:layout-reflowable page-spread-right"')],
        'EPUB/east.xhtml': [(b'<head>', b'<head><style>body {break-before:left}</style>')]})
    mixed_fixed, _ = run(exe, mixed, work, size, 2)
    require([p['spine'] for p in mixed_fixed['pages']] == [2] and mixed_fixed['pages'][0]['side'] == 'left'
            and mixed_fixed['nextSpine'] == 3, 'Reflowable neighbor consumed as fixed')
    mixed_flow, _ = run(exe, mixed, work, (480, 640), 3, '--spread', 'ltr', '--cache-replay', '--resume')
    require('layoutEngine' not in mixed_flow and mixed_flow['openingSide'] == 'right' and
            mixed_flow['pages'][0]['blank'] and not mixed_flow['pages'][1]['blank'] and
            mixed_flow['fragments'][0]['destination']['x'] == 480, 'Spine must override CSS in a spread')
    broken = fixture(book, work, 'missing', {'EPUB/east.xhtml': [(b'name="viewport"', b'name="invalid"')]})
    run(exe, broken, work, (390, 780), 2)  # An unread neighbor stays lazy.
    unsized, _ = run(exe, broken, work, size, 2)
    require(any('does not give its size' in w for w in unsized['warnings']), 'Diagnose missing viewport')
    run(exe, book, work, size, 2, '--page', 2, fail=True)
    run(exe, book, work, size, 2, '--continuous', fail=True)
    # A clipped-out link must never activate. A drag across two visible
    # paragraphs must skip a wholly off-page paragraph between them.
    original = (ROOT / 'west.xhtml').read_bytes()
    test = b"""<x:html xmlns:x="http://www.w3.org/1999/xhtml"><x:head>
    <x:meta name="viewport" content="width=480,height=640"/><x:title>Title</x:title>
    <x:style>p,body,html{margin:0;padding:0}p{font:24px/30px serif;position:absolute}</x:style>
    </x:head><x:body><x:div style="position:absolute;top:50px;left:10px;overflow:hidden;width:40px;height:30px">
    <x:p style="width:500px;top:0;left:0"><x:a href="#west">InvisibleLink</x:a></x:p></x:div>
    <x:p style="top:200px;left:630px">Hidden</x:p><x:p id="west" style="top:100px;left:10px">Last</x:p>
    </x:body></x:html>"""
    clipped = fixture(book, work, 'clip', {'EPUB/west.xhtml': [(original, test)]})
    result, _ = run(exe, clipped, work, (480, 640), 2, '--cache-replay', '--hit', 100, 65,
                    '--drag', 12, 65, 50, 115)
    require(not result['hit']['href'] and not result['hit']['cluster'], 'Clipped link remained active')
    require(len(result['drag']) == 1 and 'Hidden' not in result['drag'][0]['text'] and
            'Last' in result['drag'][0]['text'] and len(result['drag'][0]['ranges']) == 2,
            'Copied invisible text')
    require(result['pages'][0]['text'][0]['text'].startswith('Invisible'), 'Printed XML style or title')
    inside_clip, _ = run(exe, clipped, work, (480, 640), 2, '--hit', 20, 65)
    require(inside_clip['hit']['href'] == '#west', 'Lost visible link')
    return rtl_drag


def check(exe, work, out, smoke):
    binary = digest(exe.read_bytes())
    book = work / NAME
    data = build()
    require(data == build(), 'Unstable publication')
    book.write_bytes(data)
    if out:
        (out / 'pages').mkdir(parents=True, exist_ok=True)
        (out / NAME).write_bytes(data)
    report = dict(rendererSHA256=binary, book=NAME, bookSHA256=digest(data), profiles=[], ranges={},
                  views=0, sheets=0, hyperlinkHits=0, selections=0, spreads=0, blankHits=0)
    originals = {}
    for size in SIZES[:2] if smoke else SIZES:
        w, h = size
        plan = [(1,), (2, 3), (4, 5), (6,)] if w > h else [(i,) for i in range(1, 7)]
        profile = dict(width=w, height=h, views=[])
        report['profiles'].append(profile)
        for index, leaves in enumerate(plan):
            focus = leaves[0]
            stem = f'{w}x{h}-{focus}'
            previous = plan[index - 1][0] if index else None
            following = plan[index + 1][0] if index + 1 < len(plan) else None
            scene, image = run(exe, book, work, size, focus)
            verify(scene, size, focus, leaves, originals)
            painted(image, scene)
            require((scene['previousSpine'], scene['nextSpine']) == (previous, following), 'Spine traversal')
            row = dict(image=save(out, stem, image), previous=previous, following=following, sheets=[])
            profile['views'].append(row)
            preview = work / 'first.png'
            preview.unlink(missing_ok=True)
            replay, image = run(exe, book, work, size, leaves[-1], '--cache-replay', '--resume',
                                '--mode', 'reader', '--font-size', 42, '--preview', preview)
            verify(replay, size, leaves[-1], leaves, originals)
            require(replay['resumes'] == len(leaves) and all(p['cacheBytes'] for p in replay['pages']) and
                    replay['cacheBytes'] == sum(p['cacheBytes'] for p in replay['pages']) and
                    replay['mode'] == 'publisher' and replay['requestedMode'] == 'reader' and
                    (replay['previousSpine'], replay['nextSpine']) == (previous, following) and
                    digest(preview.read_bytes()) == digest(image.read_bytes()) == row['image']['sha256'],
                    (stem, 'Preview, resume, reader override or cache replay changed the artwork'))
            report['views'] += 1
            report['spreads'] += int(len(leaves) == 2)
            row['cacheBytes'] = replay['cacheBytes']
            if scene['pages'][0]['destination']['x'] > 1 or scene['pages'][0]['destination']['y'] > 1:
                blank, _ = run(exe, book, work, size, focus, '--hit', 0, 0)
                require(blank['hit'] is None, 'Letterbox routed to book content')
                report['blankHits'] += 1
            if leaves == (2, 3):
                row['drag'] = drag(exe, book, work, size, scene, out, stem)
            for page in scene['pages']:
                report['sheets'] += 1
                i = page['spine']
                sheet = {k: page[k] for k in ('spine', 'chapter', 'side', 'scale', 'width', 'height', 'destination',
                                               'anchors', 'links')}
                row['sheets'].append(sheet)
                if i == 4:
                    continue
                link = max(page['links'], key=lambda a: a['author']['width'])
                x, y = center(link['display'])
                path = work / f'quote-{i}.bin'
                quote = ['--load-quote', path] if path.exists() else ['--highlight', QUOTES[i], '--save-quote', path]
                selected, image = run(exe, book, work, size, i, '--hit', x, y, '--cache-replay', *quote)
                hit = selected['hit']
                require(hit and hit['spine'] == i and hit['href'] == LINKS[i] and hit['cluster'] and
                        hit['cluster']['text'] and
                        all(abs(a - b) < .001 for a, b in zip(center(link['author']), (hit['x'], hit['y']))),
                        (stem, i, 'Wrong link or original cluster', hit))
                report['hyperlinkHits'] += 1
                selection = selected['selection']
                require(selection['text'] == QUOTES[i] and selection['spine'] == i and
                        selection == report['ranges'].setdefault(str(i), selection), 'Quote moved in the source')
                highlights = selected['highlights']
                require(highlights and all(inside(b, page['destination']) for b in highlights)
                        and (i != 2 or len(highlights) >= 2), (i, 'Incorrect highlights'))
                selected_image = save(out, f'{stem}-quote-{i}', image)
                require(selected_image['sha256'] != row['image']['sha256'], 'Empty highlight')
                sheet.update(image=selected_image, highlights=highlights, hit=hit)
                report['selections'] += 1
    report['reverseBinding'] = variants(exe, book, work, out, originals)
    require(digest(exe.read_bytes()) == binary, 'Executable changed during tests')
    if out:
        (out / 'report.json').write_text(json.dumps(report, indent=2, ensure_ascii=False) + '\n', encoding='utf-8')
        template = (ROOT / 'gallery.html').read_text(encoding='utf-8')
        page = template.replace('/*DATA*/', json.dumps(report).replace('<', r'\u003c'))
        (out / 'index.html').write_text(page, encoding='utf-8')
    print({k: v for k, v in report.items() if isinstance(v, int)})


if __name__ == '__main__':
    parser = ArgumentParser(description=__doc__)
    parser.add_argument('exe', type=Path)
    parser.add_argument('--out', type=Path)
    parser.add_argument('--smoke', action='store_true')
    args = parser.parse_args()
    with TemporaryDirectory() as tmp:
        check(args.exe.resolve(), Path(tmp), args.out, args.smoke)
