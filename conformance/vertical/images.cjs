// Use the same upright SVG in each writing mode. Compare the physical
// image rectangles, independent of glyph rendering and line breaks.
const assert = require('node:assert/strict');
const { execFileSync } = require('node:child_process');
const fs = require('node:fs');
const path = require('node:path');
const { tmpdir } = require('node:os');
const { pathToFileURL } = require('node:url');
const { chromium, webkit } = require('playwright');

const modes = ['horizontal-tb', 'vertical-rl', 'vertical-lr'];
const source = path.resolve(__dirname, '../layout/vertical-floats.xhtml');

function native(dir, mode) {
    const report = path.join(dir, 'scene.json');
    execFileSync(process.argv[2], [source, '--width', '400', '--height', '360',
        '--writing-mode', mode, '--cache-replay', '--resume',
        '--font', path.resolve(__dirname, '../fonts/SourceSerif4-Regular.otf'),
        '--output', path.join(dir, 'page.png'), '--json', report]);
    const d = JSON.parse(fs.readFileSync(report, 'utf8'));
    assert.equal(d.images.length, 2);
    return d.images.map(i => [i.x, i.y, i.width, i.height]);
}

async function compare(engine, reference) {
    const browser = await engine.launch();
    try {
        const page = await browser.newPage({viewport: {width: 400, height: 360}});
        await page.goto(pathToFileURL(source).href);
        const rows = [];
        for (const mode of modes) {
            const images = await page.evaluate(async mode => {
                document.documentElement.style.writingMode = mode;
                const images = [...document.images];
                await Promise.all(images.map(i => i.decode()));
                return images.map(i => {
                    const r = i.getBoundingClientRect();
                    return [r.x, r.y, r.width, r.height];
                });
            }, mode);
            assert.deepEqual(images, reference[mode], engine.name()+' '+mode);
            rows.push({engine: engine.name(), version: browser.version(), mode,
                       browser: images, reader: reference[mode]});
        }
        return rows;
    } finally {
        await browser.close();
    }
}

async function main() {
    const dir = fs.mkdtempSync(path.join(tmpdir(), 'reader-image-'));
    try {
        const reference = Object.fromEntries(modes.map(m => [m, native(dir, m)]));
        const rows = [...await compare(chromium, reference), ...await compare(webkit, reference)];
        if (process.argv[3]) fs.writeFileSync(process.argv[3], JSON.stringify(rows, null, 2));
        console.log('Verified', rows.length*2, 'float boxes across three writing modes');
    } finally {
        fs.rmSync(dir, {recursive: true, force: true});
    }
}
main().catch(error => { console.error(error); process.exitCode = 1; });
