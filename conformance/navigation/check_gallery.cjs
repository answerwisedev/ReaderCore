const {chromium, webkit} = require('playwright');
const {pathToFileURL} = require('node:url');
const {readFileSync} = require('node:fs');
const {join} = require('node:path');
const assert = require('node:assert/strict');

const dir = process.argv[2];
const data = JSON.parse(readFileSync(join(dir, 'report.json'), 'utf8'));
const words = {morning:'Morning', 'détour':'Beyond', 'folio-7':'Kingfishers'};
async function inspect(engine) {
  const browser = await engine.launch();
  try {
    const page = await browser.newPage();
    const errors = [];
    page.on('pageerror', error => errors.push(error.message));
    page.on('request', request => { if (!request.url().startsWith('file:')) errors.push(request.url()); });
    await page.route(/^https?:/, route => route.abort());
    await page.goto(pathToFileURL(join(dir, 'index.html')).href);
    let views = 0;
    for (const width of [1360, 390, 320]) {
      await page.setViewportSize({width, height:860});
      for (const w of [360, 640]) for (const font of [18,26]) {
        await page.selectOption('#size', String(w));
        await page.selectOption('#font', String(font));
        for (const [id,word] of Object.entries(words)) {
          await page.click('[data-key="'+id+'"]');
          assert.equal(await page.textContent('#word'), word);
          const pair = await page.evaluate(async () => {
            await Promise.all(Array.from(document.images, i => i.decode()));
            return [document.documentElement.scrollWidth<=innerWidth, ...Array.from(document.images, i => [
              i.getAttribute('src'), i.naturalWidth, i.naturalHeight, i.parentElement.querySelector('strong').textContent
            ])];
          });
          const profiles = data.profiles.filter(p=>p.width===w && p.fontSize===font);
          assert.deepEqual(pair,[true,...profiles.map(p=>[p.destinations[id].path,w,500,
            '第 '+p.physicalPages[id]+' / '+p.pageCount+' 页'])]);
          ++views;
        }
      }
    }
    assert.deepEqual(errors,[]);
    console.log(engine.name(), views, 'comparisons OK');
  } finally { await browser.close(); }
}
(async()=>{await inspect(chromium); await inspect(webkit);})().catch(e=>{console.error(e);process.exitCode=1});
