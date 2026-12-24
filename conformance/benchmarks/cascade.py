"""Compare ordered CSS matches in both layout engines and time the first page."""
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


def require(condition, message):
    if not condition:
        raise ValueError(message)


def run(args, folder):
    chapter, image, report, user = [folder / f for f in ('story.xhtml', 'page.png', 'page.json', 'user.css')]

    def draw(exe, flags, timed=False):
        cmd = list(map(str, [exe, chapter, '--width', 390, '--height', 844, '--font', FONT,
                             '--output', image, '--json', report, *flags]))
        if timed:
            wall, rss = measure(cmd)
        else:
            subprocess.run(cmd, timeout=30, check=True, stdout=subprocess.DEVNULL)
        data = json.loads(report.read_bytes())
        require(not data['warnings'] and not data['missingGlyphs'], str(data['warnings']))
        times = data.pop('timingsMs')
        stages = dict(data.pop('milestonesMs'))
        if not timed:
            return data, digest(image)
        return data, digest(image), dict(
            parseMs=stages['HtmlParsed']-times['open'],
            domMs=stages['DomCreated']-stages['HtmlParsed'],
            authorParseMs=stages['AuthorStylesParsed']-stages['AttributesParsed'],
            authorMatchMs=stages['AuthorStylesApplied']-stages['AuthorStylesParsed'],
            computedMs=stages['ComputedValuesResolved']-stages['ReaderStylesApplied'],
            modelMs=times['pagesReady']-stages['DocumentCreated'],
            firstFrameMs=times['toFrame'], peakMiB=rss/2**20, processMs=wall)

    # The short sheet takes the linear path. Add unmatched rules between
    # declarations without changing the document's text node numbering.
    selectors = ['*{color:#111}', 'body,p{margin:0;font:16px/24px serif}',
                 'body > p{text-indent:2px}', '.b{text-indent:5px}', '.a{text-indent:7px}',
                 'body .a.b{color:blue}', '[title]{font-size:18px}',
                 '.b[title]{text-indent:12px}', '#last{text-indent:20px}',
                 'p#last.a{text-indent:24px}', 'p.a + p.b{text-indent:16px}',
                 'p:not(.b){color:green}', '@media screen{p.c{text-indent:28px}}',
                 '@media print{#last{text-indent:99px}}', '.a{text-indent:9px}']
    body = ('<body><p class="a b b a">One</p><p class="b">Two</p>'
            '<p title="ok" class="b">Three</p><p class="c">Four</p>'
            '<p id="last" class="a">Five</p></body>')
    for flags in ([], ['--writing-mode', 'auto']):
        for prefix in ['<!doctype html>', '']:
            baseline = None
            for mode in ['linear','sparse','dense']:
                padding = {'linear':'', 'sparse':''.join(
                    f'.unused{i},#other{i},q{i} {{text-indent:60px}}' for i in range(8)),
                    'dense':'*{margin-right:0}'*16}[mode]
                sheet = padding.join(selectors)
                user.write_text(padding + '.c{color:#622}' + padding + '#last{color:blue}')
                chapter.write_text(prefix+'<style>'+sheet+'</style>'+body)
                result = draw(args.exe, flags+['--styles',user])
                if baseline is None:
                    baseline = result
                    starts = [t['x'] for t in result[0]['text']]
                    require(starts == [9,16,12,28,24], 'unexpected cascade '+str(starts))
                require(result == baseline, 'changed cascade in '+mode+' '+str(flags))
    # Both layout paths must honor the author margin, independently
    # of indentation and selector count.
    chapter.write_text('<!doctype html><style>body,p{margin:0}p.a{margin-left:31px}</style>'
                       '<p class="a">One</p>')
    for flags in ([], ['--writing-mode', 'auto']):
        data, _ = draw(args.exe, flags)
        require(data['text'][0]['x'] == 31, 'ignored paragraph margin')
    print('Cascade order, repeated classes, specificity, sibling, media and reader rules verified')
    if not args.before:
        return
    output = dict(platform=platform.platform(), before=digest(args.before), current=digest(args.exe),
                  samples=args.samples, font=digest(FONT), cases={})
    for count in [0, 500, 2000]:
        css = ''.join(f'p.c{i} {{text-indent:{i%10}px}}' for i in range(count))
        chapter.write_text('<!doctype html><style>body,p{font:16px/24px serif;margin:0}'+css+
                           '</style>'+''.join(f'<p class="base c{i%99}">So the tide returned. Part {i}</p>'
                                               for i in range(2400)))
        runs = {'before':[], 'current':[]}
        order = [('before',args.before),('current',args.exe)]
        reference = None
        for i in range(-1,args.samples):
            for name,exe in order:
                d,h,row = draw(exe, ['--first-page'], True)
                if reference is None:
                    reference = d,h
                require(reference == (d,h), 'first page changed')
                if i >= 0:
                    runs[name].append(row)
            order.reverse()
        summary = {k:summarize(v) for k,v in runs.items()}
        output['cases'][count] = dict(input=digest(chapter), png=reference[1], summary=summary, runs=runs)
        for name,metrics in summary.items():
            print(count, name, metrics['authorMatchMs'], metrics['firstFrameMs'],metrics['peakMiB'])
    args.output.write_text(json.dumps(output,indent=2)+'\n')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('exe',type=Path)
    parser.add_argument('--before',type=Path)
    parser.add_argument('--output',type=Path,default=Path('cascade.json'))
    parser.add_argument('--samples',type=int,default=20)
    args = parser.parse_args()
    if args.before:
        if sys.platform not in ('linux','darwin') or not 1 <= args.samples <= 200:
            parser.error('Requires Linux or macOS and 1 to 200 samples')
        signal.signal(signal.SIGALRM, deadline)
    with TemporaryDirectory() as tmp:
        run(args,Path(tmp))
