// Open the same local files as a reader. Every page image comes from the CLI.
const assert = require('node:assert/strict');
const fs = require('node:fs/promises');
const path = require('node:path');
const {pathToFileURL} = require('node:url');
const {chromium, webkit} = require('playwright');

async function verify(browser, engine, width, dir, cases) {
  const page = await browser.newPage({viewport:{width, height:920}});
  const errors = [];
  const seen = new Set();
  page.on('pageerror', e=>errors.push(String(e)));
  await page.route(/^https?:/, route=>{errors.push(route.request().url()); return route.abort();});
  await page.goto(pathToFileURL(path.join(dir, 'index.html')).href);
  for (const lang of ['zh-Hans','en']) {
    if (lang === 'en') await page.click('#language');
    assert.equal(await page.locator('html').getAttribute('lang'), lang);
    for (const book of ['zh','ja']) {
      await page.click('#'+book);
      assert.equal(await page.getAttribute('#'+book, 'aria-pressed'), 'true');
      for (const mode of ['vertical-rl','vertical-lr','horizontal-tb']) {
        await page.selectOption('#mode', mode);
        const views = await page.locator('figure').evaluateAll(figures=>Promise.all(figures.map(async fig=>{
          const img=fig.querySelector('img');
          await img.decode();
          const box=img.getBoundingClientRect();
          return {image:img.getAttribute('src'), book:fig.querySelector('a').getAttribute('href'),
            size:[img.naturalWidth,img.naturalHeight], fits:box.width>0 && box.x>=0 && box.right<=innerWidth &&
              Math.abs(box.height*img.naturalWidth/img.naturalHeight-box.width)<1};
        })));
        assert.equal(views.length, 2);
        for (const [index, view] of views.entries()) {
          const expected=cases.find(row=>row.book === book+(index ? '-styled.epub' : '-plain.epub') && row.mode===mode);
          assert.equal(view.image, expected.image);
          assert.equal(view.book, expected.book);
          assert.deepEqual(view.size, [expected.width, expected.height]);
          assert(view.fits && (await fs.stat(path.join(dir,view.book))).size > 0);
          seen.add(view.image);
        }
        assert(await page.evaluate(()=>document.documentElement.scrollWidth<=innerWidth));
        if (lang==='zh-Hans' && mode==='vertical-rl' && book==='zh')
          await page.screenshot({path:path.join(dir,engine+'-'+width+'.png'), fullPage:true});
      }
    }
  }
  assert.equal(seen.size, 12);
  assert.deepEqual(errors, []);
  await page.close();
}

(async()=>{
  const dir = path.resolve(process.argv[2]);
  const {cases} = JSON.parse(await fs.readFile(path.join(dir,'report.json'),'utf8'));
  for (const [name,engine] of Object.entries({chromium, webkit})) {
    const browser = await engine.launch();
    try {
      for (const width of [360, 1200]) await verify(browser,name,width,dir,cases);
      console.log(name+' opened 12 offline images and 4 EPUB links in both languages at 360 and 1200 CSS px.');
    } finally { await browser.close(); }
  }
})().catch(error=>{console.error(error); process.exitCode=1;});
