// The offline spread viewer should keep each original image intact, even
// on a narrow screen. No network or browser output is used for pagination.
const assert = require('node:assert/strict');
const fs = require('node:fs/promises');
const path = require('node:path');
const { pathToFileURL } = require('node:url');
const { chromium, webkit } = require('playwright');

async function verify(browser, engine, dir, width) {
  const page = await browser.newPage({viewport: {width, height: 880}});
  const requests = [];
  await page.route(/^https?:/, route => { requests.push(route.request().url()); return route.abort(); });
  await page.goto(pathToFileURL(path.join(dir, 'index.html')).href);
  const books = await page.locator('section').evaluateAll(async sections => Promise.all(sections.map(async s => {
    const images = [...s.querySelectorAll('img')];
    await Promise.all(images.map(i => i.decode()));
    const first = images[0].getBoundingClientRect(), spread = s.querySelector('.sheet').getBoundingClientRect();
    return {
      id: s.id, book: s.querySelector('a[download]').getAttribute('href'),
      align: Math.abs(s.id === 'ltr' ? first.right - spread.right : first.left - spread.left),
      half: Math.abs(first.width * 2 - spread.width),
      intact: images.every(i => i.naturalWidth === Number(i.getAttribute('width')) &&
                                i.naturalHeight === Number(i.getAttribute('height'))),
      labels: [...s.querySelectorAll('figcaption b')].map(el => Number(el.textContent))
    };
  })));
  assert.deepEqual(books.map(b => b.id), ['ltr', 'rtl']);
  for (const book of books) {
    assert((await fs.stat(path.join(dir, book.book))).size > 0);
    assert(book.intact && book.half < 1 && book.align < 1);
    assert(book.labels.length && book.labels.sort((a,b) => a-b).every((n, i) => n === i + 1));
  }
  assert.deepEqual(requests, []);
  assert(await page.evaluate(() => document.documentElement.scrollWidth <= innerWidth));
  await page.screenshot({path: path.join(dir, engine + '-' + width + '.png')});
  await page.close();
  console.log(engine, width, 'spread alignment, labels and offline resources passed');
}

async function main() {
  if (process.argv.length !== 3) throw new Error('Usage: node check_gallery.cjs GALLERY_DIRECTORY');
  for (const [name, type] of Object.entries({chromium, webkit})) {
    const browser = await type.launch();
    try {
      for (const width of [1320, 390]) await verify(browser, name, path.resolve(process.argv[2]), width);
    } finally {
      await browser.close();
    }
  }
}
main().catch(e => { console.error(e); process.exitCode = 1; });
