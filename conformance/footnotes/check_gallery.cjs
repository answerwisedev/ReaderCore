// Offline browser smoke test. Only needed when inspecting --out artifacts.
const assert = require('node:assert/strict');
const fs = require('node:fs/promises');
const path = require('node:path');
const { pathToFileURL } = require('node:url');
const { chromium, webkit } = require('playwright');

async function verify(browser, name, dir, chapters, size) {
  // Emulated offline mode prevents loading local files on WebKit.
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
  assert((await fs.stat(path.join(dir, await page.locator('.download').getAttribute('href')))).size > 0);

  for (const [key, chapter] of Object.entries(chapters)) {
    await page.locator('#chapters button[value="' + key + '"]').click();
    for (const [profile, modes] of Object.entries(chapter.layouts)) {
      await page.locator('#sizes button[value="' + profile + '"]').click();
      for (const [mode, layout] of Object.entries(modes)) {
        await page.locator('#strategy').selectOption(mode);
        assert.equal(await page.locator('#copied').textContent(), chapter.selection.text);
        for (const type of ['paged', 'continuous']) {
          await page.locator('#types button[value="' + type + '"]').click();
          const info = type === 'paged' ? layout : layout.continuous;
          assert.equal(await page.locator('.hit').count(),
                       info.links.reduce((n, link) => n + link.regions.length, 0));
          assert.equal(await page.locator('.links button').count(), info.links.filter(t => t.footnote).length);
          for (const selected of [false, true]) {
            await page.locator('#highlight').setChecked(selected);
            const files = await page.locator('.sheet img').evaluateAll(async imgs => {
              await Promise.all(imgs.map(img => img.decode()));
              return imgs.map(img => [img.getAttribute('src'), img.naturalWidth, img.naturalHeight]);
            });
            assert.equal(files.length, info.pages);
            const prefix = [key, profile, mode].join('/') + '/';
            files.forEach(([src, width, height], i) => {
              const suffix = type === 'paged'
                ? (selected ? 'copy-' : 'page-') + (i + 1) : 'scroll-' + (selected ? 'copy' : 'page');
              assert.equal(src, prefix + suffix + '.png');
              assert.equal(width, info.width);
              assert.equal(height, info.height);
            });
            assert(await page.evaluate(() => {
              const doc = document.documentElement;
              return doc.scrollWidth <= doc.clientWidth && [...document.querySelectorAll('.sheet')].every(el => {
                const rect = el.getBoundingClientRect();
                return [...el.querySelectorAll('.hit')].every(button => {
                  const b = button.getBoundingClientRect();
                  return b.left >= rect.left && b.right <= rect.right && b.top >= rect.top && b.bottom <= rect.bottom;
                });
              });
            }), 'Document overflow or link outside the page');
            if (mode === 'optimized' && profile === '480x560' && !selected) {
              await page.evaluate(() => scrollTo(0, 0));
              if (type === 'paged')
                await page.screenshot({ path: path.join(dir, name + '-' + size.width + '-' + key + '.png') });
              const buttons = page.locator('.hit');
              for (let i = 0; i < await buttons.count(); i++) {
                const hit = buttons.nth(i);
                const destination = await hit.getAttribute('data-target');
                await hit.click();
                const target = page.locator('#at-' + destination + '.reached');
                assert(await target.isVisible(), destination);
                assert(await target.evaluate(t => {
                  const r = t.getBoundingClientRect();
                  return document.activeElement === t && r.top >= 0 && r.bottom <= innerHeight;
                }), 'Jump did not reveal the target ' + destination);
                await page.locator('#undo').click();
                assert(await hit.evaluate(b => document.activeElement === b));
              }
            }
          }
        }
      }
    }
  }
  const coast = path.join(dir, 'coast', 'index.html');
  if (await fs.stat(coast).catch(() => null)) {
    await page.goto(pathToFileURL(coast).href);
    const imgs = page.locator('figure img');
    await imgs.evaluateAll(nodes => Promise.all(nodes.map(img => img.decode())));
    assert.equal(await imgs.count(), 2);
    assert.match(await page.locator('#intro').textContent(), /如果你手边也有一支铅笔/);
    assert(await page.evaluate(() => document.documentElement.scrollWidth <= innerWidth));
    await page.screenshot({ path: path.join(dir, name + '-' + size.width + '-coast.png'), fullPage: true });
    for (const key of ['short', 'long', 'quote']) {
      await page.locator('button[value="' + key + '"]').click();
      for (const id of ['publisher', 'dark', 'small', 'large']) {
        await page.locator('select').first().selectOption(id);
        const img = imgs.first();
        await img.evaluate(image => image.decode());
        assert.equal(await img.getAttribute('src'), id + '-' + key + '.png');
        assert.deepEqual(await img.evaluate(image => [image.naturalWidth, image.naturalHeight]), [360, 520]);
      }
    }
    console.log(name, size.width, 'Chinese styles, note fragments and quote images passed');
  }
  const floats = path.join(dir, 'floats', 'index.html');
  if (await fs.stat(floats).catch(() => null)) {
    await page.goto(pathToFileURL(floats).href);
    const images = page.locator('.pair img');
    const shown = () => images.evaluateAll(async nodes => {
      await Promise.all(nodes.map(img => img.decode()));
      return nodes.map(img => [img.getAttribute('src'), img.naturalWidth, img.naturalHeight]);
    });
    for (const [part, width, height] of [['north', 360, 520], ['south', 568, 320]]) {
      await page.locator('button[value="' + part + '"]').click();
      for (const side of ['left', 'right']) {
        await page.locator('button[value="' + side + '"]').click();
        const key = part + '-' + side;
        const link = await page.locator('#book').getAttribute('href');
        assert.equal(link, key + '.epub');
        assert((await fs.stat(path.join(dir, 'floats', link))).size > 0);
        const start = await shown();
        assert.equal(start.length, 2);
        start.forEach(([src, w, h]) => {
          assert(src.startsWith(key + '-'));
          assert.deepEqual([w, h], [width, height]);
        });
        assert(await page.evaluate(() => document.documentElement.scrollWidth <= innerWidth));
        if (side === 'left') {
          await page.screenshot({ path: path.join(dir, name + '-' + size.width + '-' + key + '.png'), fullPage: true });
        }
        await page.locator('#next').click();
        assert.deepEqual((await shown())[0], start[1]);
        await page.keyboard.press('ArrowLeft');
        assert.deepEqual(await shown(), start);
        await page.keyboard.press('ArrowRight');
        await page.locator('#jump').click();
        assert.deepEqual(await shown(), start);
      }
    }
    console.log(name, size.width, 'deferred figures, adjacent pages and note continuations passed');
  }
  assert.deepEqual(errors, []);
  await context.close();
  console.log(name, size.width, 'offline images, page links, backlinks and restore passed');
}

async function main() {
  if (process.argv.length !== 3) throw new Error('Usage: node check_gallery.cjs OUTPUT_DIRECTORY');
  const dir = path.resolve(process.argv[2]);
  const { chapters } = JSON.parse(await fs.readFile(path.join(dir, 'report.json'), 'utf8'));
  for (const [name, type] of Object.entries({ chromium, webkit })) {
    const browser = await type.launch({ headless: true });
    try {
      for (const size of [{ width: 1320, height: 900 }, { width: 390, height: 844 }]) {
        await verify(browser, name, dir, chapters, size);
      }
    } finally {
      await browser.close();
    }
  }
}
main().catch(error => { console.error(error); process.exitCode = 1; });
