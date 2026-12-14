"""Regenerate record-merge.expected.json from each platform's actual outputs.

Usage: python3 update-expected.py --reference android android=a.json ios=i.json harmony=h.json web=w.json
The reference platform's outputs become the expected results; any other platform
output that differs is recorded as an explicit, reviewed divergence.
"""
import argparse
import json
import pathlib
from check import equal

here = pathlib.Path(__file__).parent
parser = argparse.ArgumentParser()
parser.add_argument('--reference', default='android')
parser.add_argument('outputs', nargs='+')
args = parser.parse_args()
actual = {}
for item in args.outputs:
    name, path = item.split('=', 1)
    actual[name] = json.loads(pathlib.Path(path).read_text())
cases = [case['id'] for case in json.loads((here / 'record-merge.cases.json').read_text())['cases']]
reference = actual[args.reference]
expected = {'reference': args.reference, 'cases': {}, 'divergences': {}}
for case_id in cases:
    expected['cases'][case_id] = reference[case_id]
    for name, outputs in actual.items():
        if name != args.reference and not equal(outputs.get(case_id), reference[case_id]):
            expected['divergences'].setdefault(name, {})[case_id] = outputs.get(case_id)
(here / 'record-merge.expected.json').write_text(json.dumps(expected, indent=2, ensure_ascii=False, sort_keys=True) + '\n')
for name in sorted(actual):
    if name != args.reference:
        print(f"{name}: {len(expected['divergences'].get(name, {}))} divergent cases: {', '.join(expected['divergences'].get(name, {}))}")
