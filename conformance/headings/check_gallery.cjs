// Browser checks for the portable gallery and its report-derived markers.
const assert = require('node:assert/strict');
const fs = require('node:fs/promises');
const path = require('node:path');
const { pathToFileURL } = require('node:url');
const { chromium, webkit } = require('playwright');

async function verify(browser, engine, size, dir, report) {
  // WebKit's emulated offline mode blocks file: URLs. Reject remote
  // requests at interception time for both engines.
  const context = await browser.newContext({ viewport: size, offline: engine === 'chromium' });
  await context.route(/^https?:/, route => route.abort());
  const errors = [];
  const page = await context.newPage();
  page.setDefaultTimeout(5000);
  page.on('pageerror', e => errors.push(e.message));
  page.on('request', r => {
    if (!['file:', 'data:'].includes(new URL(r.url()).protocol)) errors.push(r.url());
  });
  await page.goto(pathToFileURL(path.join(dir, 'index.html')).href);
  const chapters = await page.locator('#chapters button').evaluateAll(list => list.map(b => b.value));
  assert.equal(chapters[0], 'south-left');
  assert.equal(chapters.length, 4);
  for (const name of chapters) {
    await page.locator('#chapters button[value="' + name + '"]').click();
    const filename = await page.locator('#source').getAttribute('href');
    assert((await fs.stat(path.join(dir, filename))).size > 0);
    for (const mode of ['optimized', 'greedy']) {
      await page.locator('#mode').selectOption(mode);
      for (const focus of ['heading', 'body']) {
        await page.locator('#focus button[value="' + focus + '"]').click();
        assert.equal(await page.locator('article').count(), Object.keys(report).length);
        for (const [version, matrix] of Object.entries(report)) {
          const article = page.locator('article.' + version);
          const file = await article.locator('img').evaluate(async img => {
            await img.decode();
            return { width: img.naturalWidth, height: img.naturalHeight,
                     leaf: new URL(img.src).pathname.split('/').pop() };
          });
          const key = [name, file.width + 'x' + file.height, mode].join('/');
          const run = matrix.runs.find(r => r.case === key);
          const title = await page.locator('#title').textContent();
          const pair = run.pairs.find(p => title.startsWith(p.title));
          assert.equal(file.leaf, pair[focus + 'Page'] + '.png');
          for (const role of ['heading', 'body']) {
            const exists = pair[role + 'Page'] === pair[focus + 'Page'];
            assert.equal(await article.locator('.guide.' + role).isVisible(), exists);
          }
        }
        assert(await page.evaluate(() => {
          const doc = document.documentElement;
          return doc.scrollWidth <= doc.clientWidth && [...document.querySelectorAll('.guide')].every(marker => {
            const b = marker.getBoundingClientRect(), img = marker.parentElement.getBoundingClientRect();
            return b.width > 0 && b.height > 0 && b.left >= img.left - .1 && b.right <= img.right + .1 &&
                   b.top >= img.top - .1 && b.bottom <= img.bottom + .1;
          });
        }), 'Clipped marker or horizontal overflow');
        if (mode === 'optimized' && focus === 'heading' && name === 'south-left') {
          await page.evaluate(() => scrollTo(0, 0));
          await page.screenshot({ path: path.join(dir, engine + '-' + size.width + '.png'), fullPage: true });
        }
      }
      await page.locator('#show').uncheck();
      assert.equal(await page.locator('.guide:visible').count(), 0);
      await page.locator('#show').check();
      for (const version of Object.keys(report)) {
        const card = page.locator('article.' + version);
        for (const d of [-1, 1]) {
          const before = Number(await card.getAttribute('data-page'));
          const turn = card.locator('button').nth(d === -1 ? 0 : 1);
          if (!await turn.isEnabled()) continue;
          await turn.click();
          await card.locator('img').evaluate(img => img.decode());
          assert.equal(Number(await card.getAttribute('data-page')), before + d);
        }
      }
    }
  }
  assert.deepEqual(errors, []);
  await context.close();
  console.log(engine, size.width, 'sample navigation, adjacent pages, marker geometry and offline images passed');
}

async function main() {
  if (process.argv.length !== 3) throw new Error('Usage: node check_gallery.cjs GALLERY_DIRECTORY');
  const dir = path.resolve(process.argv[2]);
  const report = JSON.parse(await fs.readFile(path.join(dir, 'report.json'), 'utf8'));
  for (const [name, type] of Object.entries({ chromium, webkit })) {
    const browser = await type.launch({ headless: true });
    try {
      for (const size of [{width: 1320, height: 900}, {width: 390, height: 844}]) {
        await verify(browser, name, size, dir, report);
      }
    } finally {
      await browser.close();
    }
  }
}

main().catch(error => { console.error(error); process.exitCode = 1; });
