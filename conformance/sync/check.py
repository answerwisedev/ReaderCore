"""Shared checker for record-merge conformance outputs (used by the iOS harness).

Usage: python3 check.py <platform> <actual.json>
A platform passes when every case matches the reference result, or the divergence
explicitly recorded for that platform in record-merge.expected.json.
"""
import json
import pathlib
import sys


def equal(a, b):
    if isinstance(a, bool) or isinstance(b, bool):
        return type(a) is type(b) and a == b
    if isinstance(a, (int, float)) and isinstance(b, (int, float)):
        return a == b
    if isinstance(a, dict) and isinstance(b, dict):
        return a.keys() == b.keys() and all(equal(a[k], b[k]) for k in a)
    if isinstance(a, list) and isinstance(b, list):
        return len(a) == len(b) and all(equal(x, y) for x, y in zip(a, b))
    return a == b


def check(platform, actual):
    expected = json.loads((pathlib.Path(__file__).parent / 'record-merge.expected.json').read_text())
    known = expected['divergences'].get(platform, {})
    failures = 0
    for case_id, reference in expected['cases'].items():
        want = known.get(case_id, reference)
        got = actual.get(case_id)
        if got is None or not equal(got, want):
            failures += 1
            print(f'FAIL {platform} {case_id}\n  expected {json.dumps(want)}\n  actual   {json.dumps(got)}', file=sys.stderr)
    extra = [case_id for case_id in actual if case_id not in expected['cases']]
    if extra:
        failures += len(extra)
        print(f'FAIL {platform}: cases without expected results: {", ".join(extra)}', file=sys.stderr)
    total = len(expected['cases'])
    print(f'{platform}: {total - failures}/{total} record-merge cases as expected ({len(known)} known divergences)')
    return failures == 0


if __name__ == '__main__':
    sys.exit(0 if check(sys.argv[1], json.loads(pathlib.Path(sys.argv[2]).read_text())) else 1)
