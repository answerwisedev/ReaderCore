// Compare inline geometry only. Browser line heights, glyphs and page
// breaks are not a reference for a finite-page reader.
const fs = require('node:fs');
const path = require('node:path');
const { execFileSync } = require('node:child_process');
const { tmpdir } = require('node:os');
const { chromium, webkit } = require('playwright');
const assert = require('node:assert/strict');

const source = path.resolve(__dirname, '../layout/shore.xhtml');
const image = fs.readFileSync(path.resolve(__dirname, '../layout/assets/hermit.svg'));
const html = fs.readFileSync(source, 'utf8')
    .replace('assets/hermit.svg', 'data:image/svg+xml;base64,' + image.toString('base64'));
const widths = [320, 375, 400, 520, 760];

function render(dir, width) {
    const report = path.join(dir, 'scene.json');
    execFileSync(process.argv[2], [source, '--width', String(width), '--height', '620',
        '--writing-mode', 'auto', '--cache-replay', '--resume',
        '--font', path.resolve(__dirname, '../fonts/SourceSerif4-Regular.otf'),
        '--output', path.join(dir, 'page.png'), '--json', report]);
    const d = JSON.parse(fs.readFileSync(report, 'utf8'));
    assert.deepEqual(d.warnings, []);
    assert.equal(d.images.length, 1);
    const result = Object.fromEntries(d.anchors.map(a => [a.id, [a.x, a.width]]));
    result.image = [d.images[0].x, d.images[0].width];
    return result;
}

async function check(engine, native) {
    const browser = await engine.launch();
    try {
        const page = await browser.newPage();
        const rows = [];
        for (const width of widths) {
            await page.setViewportSize({width, height: 620});
            await page.setContent(html);
            const boxes = await page.evaluate(() => Object.fromEntries(
                Array.from(document.querySelectorAll('[id], img'), el => {
                    const rect = el.getBoundingClientRect();
                    return [el.id || 'image', [rect.x, rect.width]];
                })));
            assert.deepEqual(Object.keys(boxes).sort(), Object.keys(native[width]).sort());
            for (const [name, pair] of Object.entries(boxes)) {
                const actual = native[width][name];
                const delta = pair.map((v, i) => Math.abs(v - actual[i]));
                // Allow subpixel rounding to accumulate across three levels.
                assert.ok(delta.every(x => x < 0.1), JSON.stringify({width, name, actual, pair}));
                rows.push({engine: engine.name(), version: browser.version(), width, name,
                           native: actual, browser: pair, delta});
            }
        }
        return rows;
    } finally {
        await browser.close();
    }
}

async function main() {
    const dir = fs.mkdtempSync(path.join(tmpdir(), 'flow-nested-'));
    try {
        const native = Object.fromEntries(widths.map(w => [w, render(dir, w)]));
        const rows = [...await check(chromium, native), ...await check(webkit, native)];
        if (process.argv[3]) fs.writeFileSync(process.argv[3], JSON.stringify(rows, null, 2));
        console.log('Checked', rows.length, 'nested boxes. Maximum delta', Math.max(...rows.flatMap(r => r.delta)));
    } finally {
        fs.rmSync(dir, {recursive: true, force: true});
    }
}

main().catch(e => { console.error(e); process.exitCode = 1; });
