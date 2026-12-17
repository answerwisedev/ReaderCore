// Optional browser smoke test. Run after check.py --out OUTPUT.
const assert = require('node:assert/strict');
const fs = require('node:fs/promises');
const path = require('node:path');
const { pathToFileURL } = require('node:url');
const { chromium, webkit } = require('playwright');

const profiles = { desktop: { width: 1320, height: 900 }, mobile: { width: 390, height: 844 } };

async function check(browser, engine, directory, report, profile, viewport) {
  // WebKit's network-offline emulation also rejects file: navigations.
  // Block HTTP(S) explicitly in both engines and reject any remote request.
  const context = await browser.newContext({ viewport, offline: engine === 'chromium' });
  await context.route(/^https?:/, route => route.abort());
  const page = await context.newPage();
  const failures = [];
  page.setDefaultTimeout(5000);
  page.on('pageerror', error => failures.push(error.message));
  page.on('request', request => {
    if (!['data:', 'file:'].includes(new URL(request.url()).protocol)) failures.push(request.url());
  });
  await page.goto(pathToFileURL(path.join(directory, 'index.html')).href);
  const keys = Object.keys(report.greedy);
  assert.equal(await page.locator('#chapters button').count(), keys.length);
  assert.equal(await page.locator('#digest').textContent(), report.bookSHA256);
  const book = await page.locator('[download]').getAttribute('href');
  assert((await fs.stat(path.join(directory, book))).size > 0);
  for (const mode of ['optimized', 'greedy']) {
    await page.locator('#plan').selectOption(mode);
    for (const [i, key] of keys.entries()) {
      const chapter = report[mode][key];
      await page.locator('#chapters button').nth(i).click();
      assert.equal(await page.locator('#choice').isVisible(), !!chapter.selectionPages);
      assert.equal(await page.locator('#captionChoice').isVisible(), !!chapter.selectionPages);
      assert.equal(await page.locator('#comparison').isVisible(), !!chapter.before);
      if (chapter.before) {
        await page.locator('#comparison summary').click();
        const pair = await page.locator('#pair img').evaluateAll(async images => {
          await Promise.all(images.map(img => img.decode()));
          return images.map(img => img.getAttribute('src'));
        });
        assert.deepEqual(pair, [mode + '/logbook/before.png', mode + '/logbook/page-1.png']);
        assert(chapter.before.leadLines < chapter.leadLines);
        assert(await page.evaluate(() => document.documentElement.scrollWidth <= document.documentElement.clientWidth));
        if (mode === 'optimized') {
          await page.locator('#pair').screenshot({ path: path.join(directory, engine + '-' + profile + '-comparison.png') });
        }
        await page.locator('#comparison summary').click();
      }
      for (const marked of chapter.selectionPages ? [false, true] : [false]) {
        if (chapter.selectionPages) await page.locator('#mark').setChecked(marked);
        const images = page.locator('#sheets img');
        assert.equal(await images.count(), chapter.pages);
        const urls = await images.evaluateAll(async items => {
          await Promise.all(items.map(image => image.decode()));
          return items.map(image => image.getAttribute('src'));
        });
        for (const [n, url] of urls.entries()) {
          const file = marked && chapter.selectionPages.includes(n + 1) ? 'selection-' : 'page-';
          assert.equal(url, mode + '/' + key + '/' + file + (n + 1) + '.png');
        }
        assert(await page.evaluate(() => {
          const width = document.documentElement.clientWidth;
          return document.documentElement.scrollWidth <= width &&
            [...document.images].every(img => img.naturalWidth && img.getBoundingClientRect().right <= width + 1);
        }), 'Mobile overflow or broken image');
        if (mode === 'optimized' && key === 'logbook' && !marked) {
          await page.evaluate(() => window.scrollTo(0, 0));
          await page.screenshot({ path: path.join(directory, engine + '-' + profile + '.png') });
        }
      }
      if (chapter.selectionPages) {
        await page.locator('#caption').check();
        assert(!await page.locator('#mark').isChecked());
        const sources = await page.locator('#sheets img').evaluateAll(async images => {
          await Promise.all(images.map(img => img.decode()));
          return images.map(img => img.getAttribute('src'));
        });
        sources.forEach((src, n) => assert.equal(src, mode + '/' + key + '/' +
          (n + 1 === chapter.anchors.caption ? 'caption' : 'page-' + (n + 1)) + '.png'));
        await page.locator('#caption').uncheck();
      }
      const destinations = await page.locator('#tags a').evaluateAll(links => links.map(a =>
        document.getElementById(a.hash.slice(1)) ? a.hash : null));
      assert.deepEqual(destinations, Object.values(chapter.anchors).map(n => '#page-' + n));
    }
  }
  assert.deepEqual(failures, []);
  await context.close();
  console.log(engine, profile, keys.length, 'offline chapters, both strategies, links and highlights passed');
}

async function main() {
  if (process.argv.length !== 3) throw new Error('Usage: node check_gallery.cjs OUTPUT_DIRECTORY');
  const directory = path.resolve(process.argv[2]);
  const report = JSON.parse(await fs.readFile(path.join(directory, 'report.json'), 'utf8'));
  for (const [name, type] of Object.entries({ chromium, webkit })) {
    const browser = await type.launch({ headless: true });
    try {
      for (const [profile, size] of Object.entries(profiles)) {
        await check(browser, name, directory, report, profile, size);
      }
    } finally {
      await browser.close();
    }
  }
}
main().catch(error => { console.error(error); process.exitCode = 1; });
