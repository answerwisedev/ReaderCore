"""Compare whole-process RSS for identical prefix and streaming traversals."""
import argparse
import json
from pathlib import Path
import platform
import signal
import subprocess
import sys

sys.dont_write_bytecode = True
from render import deadline, digest, measure, summarize

FONT = Path(__file__).resolve().parents[1] / 'experiments/fonts/FieldJP-Regular.otf'


def run(args):
    rows = {'prefix': [], 'stream': []}
    result = dict(platform=platform.platform(), executable=digest(args.exe), font=digest(FONT),
                  samples=args.samples, paragraphs=1600, viewport=[390, 844], runs=rows)
    commands = {key: [str(args.exe.resolve()), str(FONT), key] for key in rows}
    for mode, cmd in commands.items():
        values = subprocess.check_output(cmd, text=True, timeout=30).split()
        pages, total, peak, checksum = map(int, values)
        if mode == 'prefix':
            if peak != total or pages < 100 or total != 112000:
                raise ValueError('Invalid baseline')
            result.update(pages=pages, commands=total, sourceDigest=checksum)
        elif (pages, total, checksum) != (result['pages'], result['commands'], result['sourceDigest']):
            raise ValueError('Changed slot or source traversal')
        elif not 0 < peak < total:
            raise ValueError('Earlier display lists retained')
        result[mode+'PeakCommittedCommands'] = peak
    for i in range(args.samples):
        for key in list(rows)[::1 if i % 2 else -1]:
            ms, rss = measure(commands[key])
            rows[key].append(dict(wallMs=ms, peakMiB=rss/2**20))
    result['summary'] = {k:summarize(v) for k,v in rows.items()}
    print(result['summary'])
    args.output.write_text(json.dumps(result, indent=2)+'\n')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('exe', type=Path)
    parser.add_argument('--output', type=Path, default=Path('stream.json'))
    parser.add_argument('--samples', type=int, default=20)
    args = parser.parse_args()
    if not 1 <= args.samples <= 200 or sys.platform not in ('darwin', 'linux'):
        parser.error('Benchmark requires 1 to 200 samples on Linux or macOS')
    signal.signal(signal.SIGALRM, deadline)
    run(args)
