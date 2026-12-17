// Offline gallery smoke check. Run after check.py --out <dir>.
const { chromium, webkit } = require('playwright');
const { join } = require('node:path');
const { pathToFileURL } = require('node:url');
const { readFileSync } = require('node:fs');
const assert = require('node:assert/strict');
const folder = process.argv[2];
const data = JSON.parse(readFileSync(join(folder, 'report.json'), 'utf8'));
const url = pathToFileURL(join(folder, 'index.html')).href;

async function test(engine) {
  const browser = await engine.launch();
  try {
    const page = await browser.newPage();
    await page.route(/^https?:/, route => route.abort());
    page.setDefaultTimeout(5000);
    const errors = [];
    page.on('pageerror', e => errors.push(e.message));
    page.on('request', r => { if (!r.url().startsWith('file:')) errors.push(r.url()); });
    await page.goto(url);
    async function check(image, focus) {
      const result = await page.evaluate(async () => {
        const art = document.querySelector('#art');
        await art.decode();
        return [art.getAttribute('src'), Number(document.querySelector('[aria-current=page]').textContent),
          document.documentElement.scrollWidth <= innerWidth, art.naturalWidth, art.naturalHeight];
      });
      const profile = data.profiles[Number(await page.inputValue('#size'))];
      assert.deepEqual(result, [image.path, focus, true, profile.width, profile.height]);
    }
    for (const [width, height] of [[1240, 960], [390, 844], [320, 640]]) {
      await page.setViewportSize({width, height});
      const start = data.profiles[1].views[1];
      await check(start.image, 2);
      await page.click('#drag');
      await check(start.drag.image, 2);
      assert.deepEqual(await page.locator('#note q').allTextContents(), start.drag.segments.map(s => s.text));
      await page.click('#next');
      await page.keyboard.press('ArrowLeft');
      await check(start.image, 2);
      await page.click('#links');
      await page.click('#marks [data-from="2"]');
      assert(await page.isVisible('#anchor'));
      await page.click('#quote');
      for (const [i,p] of data.profiles.entries()) {
        await page.selectOption('#size', String(i));
        const s = p.views.flatMap(v => v.sheets).find(s => s.spine === 3);
        await check(s.image, 3);
        assert.equal(await page.textContent('#note q'), data.ranges[3].text);
      }
      await page.selectOption('#size', '1');
      await page.click('#pages button:nth-child(2)');
    }
    const targets = {1:2,2:3,3:2,5:6,6:1};
    for (const [i,p] of data.profiles.entries()) {
      await page.selectOption('#size', String(i));
      for (const v of p.views) for (const s of v.sheets) {
        await page.click('#pages button:nth-child('+s.spine+')');
        await check(v.image, s.spine);
        assert.equal(await page.isDisabled('#quote'), s.spine === 4);
        assert.equal(await page.isDisabled('#drag'), !v.drag);
        if (!targets[s.spine]) continue;
        await page.click('#marks [data-from="'+s.spine+'"]');
        const target = targets[s.spine];
        await check(p.views.find(v => v.sheets.some(l => l.spine === target)).image, target);
        assert(await page.isVisible('#anchor'));
      }
    }
    assert.deepEqual(errors, []);
    console.log(engine.name(), 'OK', data.profiles.length, 'profiles, 3 window sizes,',
      data.sheets, 'pages,', data.hyperlinkHits, 'destinations');
  } finally { await browser.close(); }
}
(async () => { await test(chromium); await test(webkit); })()
  .catch(e => { console.error(e); process.exitCode = 1; });
