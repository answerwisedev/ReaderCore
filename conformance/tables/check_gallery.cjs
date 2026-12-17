// Verify the local HTML deliverable independently of the native layout checks.
const assert = require('node:assert/strict');
const fs = require('node:fs/promises');
const path = require('node:path');
const { pathToFileURL } = require('node:url');
const { chromium, webkit } = require('playwright');

async function check(browser, name, dir, chapters, size) {
  // WebKit also blocks local file navigation in emulated offline mode.
  const context = await browser.newContext({ viewport: size, offline: name === 'chromium' });
  await context.route(/^https?:/, route => route.abort());
  const page = await context.newPage();
  page.setDefaultTimeout(5000);
  const errors = [];
  page.on('pageerror', error => errors.push(error.message));
  page.on('request', req => {
    if (!['file:', 'data:'].includes(new URL(req.url()).protocol)) errors.push(req.url());
  });
  await page.goto(pathToFileURL(path.join(dir, 'index.html')).href);
  assert((await fs.stat(path.join(dir, await page.locator('[download]').getAttribute('href')))).size > 0);
  for (const [key, chapter] of Object.entries(chapters)) {
    await page.locator('#chapters button[value="' + key + '"]').click();
    for (const [profile, modes] of Object.entries(chapter.layouts)) {
      await page.locator('#sizes button[value="' + profile + '"]').click();
      for (const [mode, info] of Object.entries(modes)) {
        await page.locator('#mode').selectOption(mode);
        assert.equal(await page.locator('#copied').textContent(), chapter.selection.text);
        assert.equal(await page.locator('#continuation').getAttribute('href'), '#page-' + info.headerPages[0]);
        assert.equal(await page.locator('#longRow').isVisible(), !!info.longRowPages.length);
        assert.equal(await page.locator('#rowspan').isVisible(), !!chapter.rowspanProbe);
        if (chapter.rowspanProbe) {
          const hrefs = await page.locator('#crosslinks a').evaluateAll(links => links.map(a => a.getAttribute('href')));
          assert.deepEqual(hrefs, chapter.rowspanProbe[mode].rowPages.map(n => 'rowspan/' + mode + '/page-' + n + '.png'));
          for (const file of hrefs) assert((await fs.stat(path.join(dir, file))).size > 0);
        }
        for (const selected of [false, true]) {
          await page.locator('#highlight').setChecked(selected);
          const images = page.locator('figure img');
          const urls = await images.evaluateAll(async imgs => {
            await Promise.all(imgs.map(img => img.decode()));
            return imgs.map(img => img.getAttribute('src'));
          });
          assert.equal(urls.length, info.pages);
          const prefix = [key, profile, mode, selected ? 'copy-' : 'page-'].join('/');
          urls.forEach((url, i) => assert.equal(url, prefix + (i + 1) + '.png'));
          assert(await page.evaluate(() => {
            const width = document.documentElement.clientWidth;
            return document.documentElement.scrollWidth <= width &&
              [...document.images].every(img => img.naturalWidth && img.getBoundingClientRect().right <= width + 1);
          }), 'Image or document overflows the viewport');
          if (key === 'watch' && profile === '480x560' && mode === 'optimized' && !selected) {
            await page.screenshot({ path: path.join(dir, name + '-' + size.width + '.png') });
          }
        }
      }
    }
  }
  assert.deepEqual(errors, []);
  await context.close();
  console.log(name, size.width, 'offline chapters, profiles and selection images passed');
}

async function main() {
  if (process.argv.length !== 3) throw new Error('Usage: node check_gallery.cjs OUTPUT_DIRECTORY');
  const dir = path.resolve(process.argv[2]);
  const { chapters } = JSON.parse(await fs.readFile(path.join(dir, 'report.json'), 'utf8'));
  for (const [name, type] of Object.entries({ chromium, webkit })) {
    const browser = await type.launch({ headless: true });
    try {
      for (const size of [{ width: 1320, height: 900 }, { width: 390, height: 844 }]) {
        await check(browser, name, dir, chapters, size);
      }
    } finally {
      await browser.close();
    }
  }
}

main().catch(error => { console.error(error); process.exitCode = 1; });
