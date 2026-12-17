// Exercise the generated field notebook directly from disk in both browsers.
const assert = require('node:assert/strict');
const {createHash} = require('node:crypto');
const fs = require('node:fs/promises');
const path = require('node:path');
const {pathToFileURL} = require('node:url');
const {chromium, webkit} = require('playwright');

async function readReport(dir) {
  const report = JSON.parse(await fs.readFile(path.join(dir, 'report.json'), 'utf8'));
  assert.equal(report.book, 'two-lights.epub');
  const book = await fs.readFile(path.join(dir, report.book));
  assert.equal(createHash('sha256').update(book).digest('hex'), report.bookSHA256, 'Wrong EPUB');
  const runs = report.cases.filter(c => c.strategy === 'optimized');
  const keys = Object.keys(report.alternatives);
  assert.equal(keys.length, 8);
  const names = new Set(), profiles = new Set();
  for (const run of runs) {
    profiles.add(run.width + '/' + run.size);
    assert.deepEqual(Object.keys(run.formulas), keys);
    assert.equal(run.images.length, run.pages);
    for (const file of run.images) {
      assert.match(file, /^pages\/[a-z0-9-]+\.png$/);
      assert(!names.has(file), 'Repeated image path ' + file);
      names.add(file);
      assert((await fs.stat(path.join(dir, file))).size > 0, file);
    }
  }
  assert.equal(profiles.size, 8);
  return {report, runs, names};
}

// All coordinates in the report are page-local CSS pixels. Check the
// responsive hit area and enlarged crop at the scale chosen by the browser.
async function inspect({image, width, height, page, pages, key, formula, alt, lang}) {
  const byId = id => document.getElementById(id);
  const rect = id => byId(id).getBoundingClientRect();
  const require = (ok, message) => {
    if (!ok) throw Error([message, image, key, lang, innerWidth].join(' '));
  };
  const sheet = byId('page');
  await sheet.decode();
  const box = rect('page');
  require(sheet.getAttribute('src') === image && byId('png').href === sheet.src, 'Wrong image');
  require([...document.links].every(a => a.href.startsWith(new URL('.', location.href).href)), 'External link');
  require(sheet.naturalWidth === width && sheet.naturalHeight === height &&
          box.width > 0 && Math.abs(box.width * height / width - box.height) < 1, 'Image dimensions');
  require(byId('number').textContent === page + ' / ' + pages &&
          byId('previous').disabled === (page === 1) && byId('next').disabled === (page === pages), 'Navigation');
  require(document.documentElement.lang === lang && document.documentElement.scrollWidth <= innerWidth,
          'Wrong language or horizontal overflow');
  require(byId('target').value === key && byId('detail').hidden === !key, 'Selection did not follow the formula');
  const active = document.querySelectorAll('#sheet button.active');
  require(active.length === (key ? 1 : 0), 'Incorrect focus count');
  if (!key) return;
  await byId('sample').decode();
  require(byId('sample').src === sheet.src && byId('alt').textContent === alt, 'Wrong enlargement or alternative');
  const title = byId('title').textContent;
  require(active[0].getAttribute('aria-label') === title && byId('target').selectedOptions[0].text.startsWith(title) &&
          (lang === 'en' ? /^[A-Za-z]/ : /[\u4e00-\u9fff]/).test(title), 'Untranslated formula');
  const focus = active[0].getBoundingClientRect();
  const sample = rect('sample'), crop = rect('crop');
  for (const [start, extent, pixels] of [['x', 'width', width], ['y', 'height', height]]) {
    const scale = box[extent] / pixels;
    require(Math.abs(focus[start] - box[start] - formula[start] * scale) < 1 &&
            Math.abs(focus[extent] - formula[extent] * scale) < 1, 'Misplaced target');
    const zoom = sample[extent] / pixels;
    const center = sample[start] + (formula[start] + formula[extent] / 2) * zoom;
    require(zoom > scale && crop[extent] >= formula[extent] * zoom &&
            Math.abs(center - crop[start] - crop[extent] / 2) < 1, 'Misplaced crop');
  }
}

async function verify(browser, engine, dir, width, {report, runs, names}) {
  const context = await browser.newContext({viewport: {width, height: 920}, serviceWorkers: 'block'});
  try {
    const failures = [], seen = new Set();
    await context.route(/^https?:/, route => {
      failures.push(route.request().url());
      return route.abort();
    });
    const page = await context.newPage();
    page.setDefaultTimeout(10000);
    page.on('pageerror', error => failures.push(String(error)));
    page.on('websocket', socket => failures.push(socket.url()));
    page.on('console', msg => { if (msg.type() === 'error') failures.push(msg.text()); });
    await page.goto(pathToFileURL(path.join(dir, 'index.html')).href);
    assert.equal(await page.getAttribute('#book', 'href'), report.book);
    assert.equal(await page.locator('a[href="report.json"]').count(), 1);
    let lang = 'zh-Hans';
    async function check(run, key, number = 0) {
      const formula = run.formulas[key];
      const index = number || formula.page;
      const image = run.images[index - 1];
      await page.evaluate(inspect, {width: run.width, height: run.height, page: index, pages: run.pages,
                                    image, key, formula, alt: report.alternatives[key], lang});
      seen.add(image);
    }
    const target = page.locator('#target');
    const keys = Object.keys(report.alternatives);
    for (const language of ['zh-Hans', 'en']) {
      if (lang !== language) await page.click('#language');
      lang = language;
      assert.equal(await page.textContent('#choose'), lang === 'en' ? 'Find a formula' : '定位公式');
      for (const run of runs) {
        const active = await target.inputValue();
        await page.selectOption('#viewport', String(run.width));
        const size = run.size === 19 ? '#small' : '#large';
        await page.click(size);
        assert.equal(await page.getAttribute(size, 'aria-pressed'), 'true');
        if (active) await check(run, active);
        for (const key of keys) {
          await target.selectOption(key);
          await check(run, key);
        }
        if (lang !== 'en') continue;
        // Visit pages containing only prose as well. Use real controls in
        // both directions and exercise the keyboard path on the way back.
        for (let n = run.formulas.rms.page; n > 1; --n) await page.click('#previous');
        if (run.formulas.rms.page === 1) await target.selectOption('star');
        for (let n = 1; n <= run.pages; ++n) {
          const key = keys.find(k => run.formulas[k].page === n) || '';
          await check(run, key, n);
          if (n < run.pages) await page.click('#next');
        }
        if (run.pages > 1) {
          await page.keyboard.press('ArrowLeft');
          assert.equal(await page.textContent('#number'), (run.pages - 1) + ' / ' + run.pages);
        }
      }
    }
    await target.selectOption('star');
    await page.locator('#sheet button').last().click();
    const last = runs.at(-1);
    await check(last, keys.filter(k => last.formulas[k].page === last.formulas.star.page).at(-1));
    assert.deepEqual(seen, names);
    assert.deepEqual(failures, []);
    console.log(engine, width, seen.size, 'local pages,', runs.length, 'layouts,', keys.length, 'formulas, both languages');
  } finally {
    await context.close();
  }
}

async function main() {
  if (process.argv.length !== 3) throw Error('Usage: node check_gallery.cjs GALLERY_DIRECTORY');
  const dir = path.resolve(process.argv[2]);
  const inputs = await readReport(dir);
  for (const [name, type] of Object.entries({chromium, webkit})) {
    const browser = await type.launch({headless: true});
    try {
      for (const width of [1240, 390, 320]) await verify(browser, name, dir, width, inputs);
    } finally {
      await browser.close();
    }
  }
}
main().catch(error => { console.error(error); process.exitCode = 1; });
