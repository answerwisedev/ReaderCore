// Only the viewer is under test here. The native renderer produced every page.
const assert = require('node:assert/strict');
const fs = require('node:fs/promises');
const path = require('node:path');
const { pathToFileURL } = require('node:url');
const { chromium, webkit } = require('playwright');

async function verify(browser, engine, root, width) {
  const page = await browser.newPage({viewport:{width, height:880}});
  const failures = [];
  await page.route(/^https?:/, route => { failures.push(route.request().url()); return route.abort(); });
  page.on('pageerror', error => failures.push(String(error)));
  await page.goto(pathToFileURL(path.join(root,'index.html')).href);
  const book = page.locator('#book'), profile = page.locator('#profile');
  const counter = page.locator('#counter');
  const seen = new Set();
  async function inspect(count) {
    const images = await page.locator('img').evaluateAll(nodes => Promise.all(nodes.map(async img => {
      await img.decode();
      const r = img.getBoundingClientRect();
      return {name:img.getAttribute('src'), size:[img.naturalWidth,img.naturalHeight],
        fits:r.left >= 0 && r.right <= innerWidth && r.width > 0 && r.height > 0 &&
          Math.abs(r.width * img.naturalHeight / img.naturalWidth - r.height) < 1};
    })));
    assert.equal(images.length, count === 1 ? 1 : 2);
    assert(images.every(image => image.fits));
    assert.deepEqual(images[0].size, images.at(-1).size);
    for (const image of images) seen.add(image.name);
    assert(await page.evaluate(() => document.documentElement.scrollWidth <= innerWidth));
  }

  await inspect(3);
  await page.screenshot({path:path.join(root,engine+'-'+width+'.png')});
  await page.click('#language');
  assert.equal(await page.locator('html').getAttribute('lang'), 'en');
  let changes = 0;
  for (const key of ['tide','ledger','station']) {
    await book.selectOption(key);
    const file = await page.locator('#download').getAttribute('href');
    assert((await fs.stat(path.join(root,file))).size > 0);
    for (const count of [1,2,3]) {
      await profile.selectOption(String(count));
      assert(await page.isDisabled('#prev'));
      if (await page.isEnabled('#change')) {
        await page.click('#change');
        assert.equal(await page.locator('#status').innerText(),'Columns rebalanced');
        ++changes;
        await profile.selectOption(String(count));
      }
      const n = Number((await counter.innerText()).split('/')[1]);
      for (let i=1;i<=n;i++) {
        assert.equal(await counter.innerText(),i+' / '+n);
        await inspect(count);
        if (i < n) await page.click('#next');
      }
      assert(await page.isDisabled('#next'));
      if (n > 1) {
        await page.click('#prev');
        assert.equal(await counter.innerText(),(n-1)+' / '+n);
      }
    }
  }
  assert(changes > 0);
  assert.deepEqual(failures,[]);
  console.log(engine,width,seen.size,'offline page images checked,',changes,'comparisons');
  await page.close();
}
async function main(){
  if (process.argv.length !== 3) throw new Error('Usage: node check_gallery.cjs GALLERY_DIRECTORY');
  for (const [name,type] of Object.entries({chromium,webkit})) {
    const browser = await type.launch();
    try {
      for (const width of [1360,390]) await verify(browser,name,path.resolve(process.argv[2]),width);
    } finally { await browser.close(); }
  }
}
main().catch(error=>{console.error(error);process.exitCode=1});
