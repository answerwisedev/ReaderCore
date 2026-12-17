// Compare cell relationships, independent of font metrics and exact track sizes.
// node conformance/vertical/table_geometry.cjs <reader-render> [report.json]
const assert = require('node:assert/strict');
const { execFileSync } = require('node:child_process');
const fs = require('node:fs');
const path = require('node:path');
const { tmpdir } = require('node:os');
const { chromium, webkit } = require('playwright');

const source = `<!DOCTYPE html><html xmlns="http://www.w3.org/1999/xhtml"><head><style>
html,body{margin:0;padding:0}body{font:24px/34px serif}table{border-spacing:0;height:300px}td{padding:5px}
</style></head><body><table id="grid"><tbody>
<tr><td id="a" rowspan="2">A</td><td id="b">B</td></tr>
<tr><td id="c">C</td></tr><tr><td id="d" colspan="2">D</td></tr></tbody></table></body></html>`;

function geometry(rects) {
    const { grid, a, b, c, d } = rects;
    const near = (x, y) => Math.abs(x - y) < 0.05;
    return {
        rowDirection: Math.sign(c.x - b.x),
        nextRow: Math.sign(d.x - c.x),
        inlineOrder: a.y < b.y && near(b.y, c.y),
        rowSpan: near(a.x, Math.min(b.x, c.x)) &&
            near(a.x + a.width, Math.max(b.x + b.width, c.x + c.width)),
        columnSpan: near(d.y, grid.y) && near(d.height, grid.height),
        contained: [a, b, c, d].every(r => r.width > 0 && r.height > 0 &&
            r.x >= grid.x - 0.05 && r.y >= grid.y - 0.05 &&
            r.x + r.width <= grid.x + grid.width + 0.05 &&
            r.y + r.height <= grid.y + grid.height + 0.05),
    };
}

async function check(dir) {
    const results = [];
    const input = path.join(dir, 'table.xhtml');
    const report = path.join(dir, 'scene.json');
    for (const engine of [chromium, webkit]) {
        const browser = await engine.launch();
        try {
            const page = await browser.newPage({ viewport: { width: 401, height: 533 } });
            for (const mode of ['vertical-rl', 'vertical-lr']) {
                const html = source.replace('body{font:', 'body{writing-mode:' + mode + ';font:');
                fs.writeFileSync(input, html);
                await page.setContent(html);
                const web = await page.evaluate(() => Object.fromEntries(
                    Array.from(document.querySelectorAll('[id]'), el =>
                        [el.id, el.getBoundingClientRect().toJSON()])));
                execFileSync(process.argv[2], [input, '--width', '401', '--height', '533',
                    '--writing-mode', 'auto', '--continuous', '--output', path.join(dir, 'out.png'),
                    '--json', report]);
                const scene = JSON.parse(fs.readFileSync(report, 'utf8'));
                assert.equal(scene.writingMode, mode);
                const native = Object.fromEntries(scene.anchors.map(r => [r.id, r]));
                const direction = mode === 'vertical-rl' ? -1 : 1;
                assert.deepEqual(geometry(native), { rowDirection: direction, nextRow: direction,
                    inlineOrder: true, rowSpan: true, columnSpan: true, contained: true });
                assert.deepEqual(geometry(native), geometry(web), engine.name() + ' ' + mode);
                results.push({ browser: engine.name(), mode, native, web });
            }
        } finally {
            await browser.close();
        }
    }
    if (process.argv[3]) fs.writeFileSync(process.argv[3], JSON.stringify(results, null, 2) + '\n');
    console.log('Checked', results.length, 'vertical table comparisons');
}

const dir = fs.mkdtempSync(path.join(tmpdir(), 'reader-table-'));
check(dir).finally(() => fs.rmSync(dir, { recursive: true, force: true }))
    .catch(error => { console.error(error); process.exitCode = 1; });
