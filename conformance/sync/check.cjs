// Shared checker for JavaScript-based harnesses (HarmonyOS host tests, Web).
// A platform passes when every case matches the reference result, or matches the
// divergence explicitly recorded for that platform in record-merge.expected.json.
const fs = require('node:fs');
const path = require('node:path');

function equal(a, b) {
  if (typeof a === 'number' && typeof b === 'number') return a === b;
  if (a === null || b === null || typeof a !== 'object' || typeof b !== 'object') return a === b;
  if (Array.isArray(a) !== Array.isArray(b)) return false;
  if (Array.isArray(a)) return a.length === b.length && a.every((item, index) => equal(item, b[index]));
  const keys = Object.keys(a);
  return keys.length === Object.keys(b).length && keys.every(key => Object.prototype.hasOwnProperty.call(b, key) && equal(a[key], b[key]));
}

function check(platform, actual) {
  const expected = JSON.parse(fs.readFileSync(path.join(__dirname, 'record-merge.expected.json'), 'utf8'));
  let failures = 0;
  for (const [id, reference] of Object.entries(expected.cases)) {
    const want = (expected.divergences[platform] || {})[id] || reference;
    const got = actual[id];
    if (!got || !equal(got, want)) {
      failures++;
      console.error(`FAIL ${platform} ${id}\n  expected ${JSON.stringify(want)}\n  actual   ${JSON.stringify(got)}`);
    }
  }
  const extra = Object.keys(actual).filter(id => !(id in expected.cases));
  if (extra.length) { failures += extra.length; console.error(`FAIL ${platform}: cases without expected results: ${extra.join(', ')}`); }
  const known = Object.keys(expected.divergences[platform] || {}).length;
  console.log(`${platform}: ${Object.keys(expected.cases).length - failures}/${Object.keys(expected.cases).length} record-merge cases as expected (${known} known divergences)`);
  return failures === 0;
}

module.exports = { check, equal };
