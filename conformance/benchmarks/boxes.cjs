// Optional geometric reference. No font installation or network access.
const { chromium, webkit } = require('playwright');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const cases = require('./boxes.json');

async function check(engine) {
    const browser = await engine.launch();
    const results = [];
    try {
        const page = await browser.newPage({ viewport: { width: 400, height: 420 } });
        for (const [name, writing, dir, style, expected] of cases) {
            await page.setContent(`<!doctype html><style>
                html {writing-mode:${writing}}
                body {direction:${dir}; margin:30px 20px; width:360px; height:360px}
                p {margin:0; font:16px/24px serif; ${style}}
                </style><p>A</p>`);
            const metrics = await page.evaluate(vertical => {
                const element = document.querySelector('p');
                const host = document.body.getBoundingClientRect();
                const box = element.getBoundingClientRect();
                const css = getComputedStyle(element);
                const padding = vertical ? css.paddingTop : css.paddingLeft;
                const border = vertical ? css.borderTopWidth : css.borderLeftWidth;
                return [
                    vertical ? box.top - host.top : box.left - host.left,
                    vertical ? box.height : box.width,
                    parseFloat(padding) + parseFloat(border)
                ];
            }, writing !== 'horizontal-tb');
            assert.deepEqual(metrics, expected, engine.name() + ' / ' + name);
            results.push({ name, engine: engine.name(), version: browser.version(), metrics });
        }
    } finally {
        await browser.close();
    }
    return results;
}

Promise.all([check(chromium), check(webkit)]).then(rows => {
    if (process.argv[2]) fs.writeFileSync(process.argv[2], JSON.stringify(rows.flat(), null, 2));
    console.log('Verified', rows.flat().length, 'paragraph boxes in Chromium and WebKit');
}).catch(error => { console.error(error); process.exitCode = 1; });
