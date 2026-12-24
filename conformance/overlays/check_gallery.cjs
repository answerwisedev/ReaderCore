// Test actual local MP3 decoding and playback. Keep both engines muted.
const {chromium, webkit} = require('playwright');
const {pathToFileURL} = require('node:url');
const {readFileSync} = require('node:fs');
const {join} = require('node:path');
const assert = require('node:assert/strict');
const root = process.argv[2];
const read = file => JSON.parse(readFileSync(join(root, file), 'utf8'));
const report = read('report.json');
const views = report.profiles.map(profile => ({
  ...profile, pages: profile.pages.map(item => ({
    src: item.image.path, boxes: read(item.report.path).mediaOverlay.cues.map(c => c.highlights)
  }))
}));

async function verify({view, cues}) {
  const get = id => document.getElementById(id);
  function check(value, name) {
    if (!value) throw Error([innerWidth, view.strategy, view.width, view.fontSize, name].join(' / '));
  }
  const buttons = get('list').children;
  for (const [i, cue] of cues.entries()) {
    buttons[i].click();
    const pages = view.pages.flatMap((p,j) => p.boxes[i].length ? [j] : []);
    const sheets = [...get('sheets').children];
    check(pages.length === sheets.length && pages.length > 0, 'wrong sheet count '+i);
    check(get('passage').textContent === cue.text && buttons[i].matches('[aria-current=step]'), 'text '+i);
    check(+get('seek').value === cue.startUs/1000, 'start '+i);
    await Promise.all(sheets.map(s => s.querySelector('img').decode()));
    check(document.documentElement.scrollWidth <= innerWidth, 'overflow '+i);
    for (const [k,j] of pages.entries()) {
      const sheet = sheets[k], img = sheet.querySelector('img'), page = view.pages[j];
      const box = img.getBoundingClientRect(), frame = sheet.getBoundingClientRect();
      check(+sheet.dataset.page === j+1 && img.getAttribute('src') === page.src &&
            img.naturalWidth === view.width && img.naturalHeight === view.height, 'page '+i);
      const marks = [...sheet.querySelectorAll('.active')];
      check(marks.length === page.boxes[i].length, 'mark count '+i);
      for (const [n, mark] of marks.entries()) {
        const m = mark.getBoundingClientRect(), target = page.boxes[i][n];
        check(+mark.dataset.cue === i && m.width > 0 && m.height > 0, 'mark '+[i,mark.dataset.cue,m.width,m.height,mark.isConnected,get('audio').currentTime,get('audio').seeking,get('seek').value]);
        // Same visual page and proportional position after the responsive crop.
        const x = box.x+(target.x+target.width/2)*box.width/view.width;
        const y = box.y+(target.y+target.height/2)*box.height/view.height;
        check(x >= m.left && x <= m.right && y >= m.top && y <= m.bottom &&
              x >= frame.left && x <= frame.right && y >= frame.top && y <= frame.bottom,
              'source center outside visible highlight '+i);
      }
    }
  }
}

async function inspect(engine) {
  const browser = await engine.launch();
  try {
    const page = await browser.newPage({viewport:{width:1280,height:870}});
    page.setDefaultTimeout(10000);
    const errors = [];
    page.on('pageerror', e => errors.push(e.message));
    page.on('request', r => { if (!r.url().startsWith('file:')) errors.push(r.url()); });
    await page.route(/^(?!file:)/, route => route.abort());
    await page.goto(pathToFileURL(join(root,'index.html')).href);
    await page.evaluate(() => { document.querySelector('audio').muted = true; });
    await page.waitForFunction(() => document.querySelector('audio').readyState >= 2);
    const duration = await page.evaluate(() => document.querySelector('audio').duration);
    assert(Number.isFinite(duration) && duration >= report.cues.at(-1).endUs/1e6);
    assert.equal(await page.getAttribute('#sound','href'), report.audio.path);
    assert.equal(await page.getAttribute('#book','href'), report.book.path);
    await page.click('#sheets [data-cue="1"]');
    assert.equal(await page.textContent('#passage'),report.cues[1].text);
    await page.click('#forward');
    assert.match(await page.textContent('#page'), /第 2/);
    await page.click('#back');
    assert.match(await page.textContent('#page'), /第 1/);
    for (const width of [1280,390,320]) {
      await page.setViewportSize({width,height:870});
      for (const view of views) {
        await page.selectOption('#strategy', view.strategy);
        await page.selectOption('#font', String(view.fontSize));
        await page.selectOption('#width', String(view.width));
        await page.evaluate(verify, {view,cues:report.cues});
      }
    }
    await page.setViewportSize({width:1180,height:860});
    await page.selectOption('#width','360');
    await page.selectOption('#font','26');
    const seek = async us => {
      await page.locator('#seek').evaluate((bar, value) => {
        bar.value = value;
        bar.dispatchEvent(new Event('input'));
      }, us/1000);
      await page.waitForFunction(() => !document.querySelector('audio').seeking);
      const found = await page.evaluate(() => document.querySelector('audio').currentTime);
      assert(Math.abs(found-us/1e6) < .001, 'seek failed '+us+' '+found);
    };
    const selected = () => page.getAttribute('[aria-current=step]','data-cue');
    for (const [i, cue] of report.cues.entries()) {
      await seek(cue.startUs);
      assert.equal(await selected(),String(i));
      await seek(cue.endUs-1000);
      assert.equal(await selected(),String(i));
    }
    await seek(21000000);
    await page.click('#play');
    await page.waitForFunction(() => document.querySelector('audio').currentTime > 21.12);
    // Reflow the split sentence while the decoder is running. The same
    // recording must continue without a hidden seek or a pause/restart.
    await page.evaluate(() => {
      const audio = document.querySelector('audio');
      window.disruptions = [];
      window.beforeReflow = audio.currentTime;
      for (const type of ['pause','seeking','loadstart'])
        audio.addEventListener(type, () => window.disruptions.push(type), {once:true});
    });
    let profile = {strategy:'greedy', width:360, fontSize:26};
    for (const [id,key,value] of [['font','fontSize',18], ['width','width',640],
                                 ['strategy','strategy','optimized'], ['font','fontSize',26]]) {
      await page.selectOption('#'+id,String(value));
      profile[key] = value;
      const target = views.find(v => Object.keys(profile).every(k => v[k] === profile[k]));
      assert.equal(await selected(),'7');
      const visible = await page.locator('.sheet').evaluateAll(sheets =>
        sheets.filter(s => s.querySelector('.active[data-cue="7"]')).map(s => +s.dataset.page));
      assert.deepEqual(visible,target.pages.flatMap((p,j)=>p.boxes[7].length?[j+1]:[]));
    }
    await page.waitForFunction(() => document.querySelector('audio').currentTime > window.beforeReflow);
    assert.deepEqual(await page.evaluate(() => window.disruptions),[]);
    await page.click('#play');
    const paused = await page.evaluate(() => {
      const a = document.querySelector('audio');
      if (!a.muted || !a.paused) throw Error('Audio must be muted and paused');
      return a.currentTime;
    });
    await page.selectOption('#strategy','greedy');
    await page.selectOption('#width','360');
    assert.equal(await selected(),'7');
    assert.equal(await page.evaluate(() => document.querySelector('audio').currentTime),paused);
    await page.click('#prev');
    assert.equal(await selected(),'6');
    await page.click('#next');
    assert.equal(await selected(),'7');
    await page.selectOption('#rate','2');
    await seek(0);
    await page.evaluate(() => {
      const a = document.querySelector('audio');
      if (!a.muted || a.playbackRate !== 2) throw Error('Expected muted double speed');
      window.visits = [];
      const collect = () => {
        const el = document.querySelector('[aria-current=step]');
        if (el) window.visits.push([+el.dataset.cue,
          [...document.querySelectorAll('.sheet')].map(s => +s.dataset.page)]);
      };
      collect();
      new MutationObserver(collect).observe(document.getElementById('passage'), {childList:true});
    });
    await page.click('#play');
    await page.waitForFunction(() => document.querySelector('audio').paused &&
      !document.querySelector('[aria-current=step]') && !document.querySelector('.active'), null, {timeout:45000});
    const visited = await page.evaluate(() => window.visits);
    const v = views.find(p => p.strategy==='greedy' && p.width===360 && p.fontSize===26);
    assert.deepEqual(visited,report.cues.map((c,i)=>[i,v.pages.flatMap((p,j)=>p.boxes[i].length?[j+1]:[])]));
    assert.equal(await page.textContent('#issue'),'');
    assert.deepEqual(errors,[]);
    console.log(engine.name(), 'decoded', duration, 'seconds, muted playback traversed', visited.length,
                'cues, 4 live layout changes, 26 seeks and', 3*views.length*report.cues.length, 'visual selections OK');
  } finally { await browser.close(); }
}
Promise.all([inspect(chromium), inspect(webkit)]).catch(error=>{console.error(error);process.exitCode=1});
