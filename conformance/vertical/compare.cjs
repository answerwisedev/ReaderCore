// Use the same XHTML and OpenType bytes with the CLI, Chromium and WebKit.
const assert = require('node:assert/strict');
const {execFileSync} = require('node:child_process');
const {createHash} = require('node:crypto');
const fs = require('node:fs/promises');
const http = require('node:http');
const os = require('node:os');
const path = require('node:path');
const {parseArgs} = require('node:util');
const {chromium, webkit} = require('playwright');

const viewport = {width: 312, height: 260};
const modes = ['vertical-rl', 'vertical-lr'];
const engines = ['ReaderCore', 'Chromium', 'WebKit'];
const fixtureFont = 'FieldJP-Regular.otf';
const fontPath = path.resolve(__dirname, '../experiments/fonts', fixtureFont);
const hash = data => createHash('sha256').update(data).digest('hex');
const fixture = mode => `<!DOCTYPE html>
<html xmlns="http://www.w3.org/1999/xhtml" lang="ja"><head>
<meta charset="utf-8"/><title>海辺</title><style>
@font-face {font-family:"Field JP"; src:url("${fixtureFont}") format("opentype");}
html {writing-mode:${mode};background:white;}
body {margin:22px; padding:0; color:#153b40; font:32px/2.6 "Field JP",serif;}
p {margin:0; padding:0;}
.all {text-combine-upright:all; color:#b13626;}
#digits {text-combine-upright:digits 4; color:#904413;}
#over {ruby-position:over;} #under {ruby-position:under;}
rt {font-size:0.5em; color:#147664;}
</style></head><body>
<p><span id="lead">日</span><span id="before">付</span><span id="year" class="all">2026</span><span id="after">年</span><span id="code" class="all">RC</span><span id="suffix">線</span></p>
<p><ruby id="over">海<rt>うみ</rt></ruby><span id="join">と</span><ruby id="under">波<rt>は</rt></ruby></p>
<p><span id="ticket">切</span><span id="start">符</span><span id="digits">1234</span><span id="end">番</span></p>
</body></html>\n`;

// The CLI's numeric source ids include invisible nodes. Match nonempty
// painted nodes against known fixture contents before assigning roles.
const text = {lead: '日', before: '付', year: '2026', after: '年', code: 'RC', suffix: '線',
              over: '海', overNote: 'うみ', join: 'と', under: '波', underNote: 'は',
              ticket: '切', start: '符', digits: '1234', end: '番'};

function cliProbe(exe, mode, file, output, tmp) {
  const layout = path.join(tmp, 'scene.json');
  const image = 'ReaderCore-' + mode + '.png';
  execFileSync(exe, [file, '--width', String(viewport.width), '--height', String(viewport.height),
    '--font', path.join(tmp, fixtureFont), '--paragraph', 'greedy', '--cache-replay',
    '--output', path.join(output, image), '--json', layout], {cwd: tmp, timeout: 30000});
  return fs.readFile(layout, 'utf8').then(bytes => {
    const scene = JSON.parse(bytes);
    assert.equal(scene.writingMode, mode);
    assert.equal(scene.pages.length, 1);
    assert.equal(scene.missingGlyphs, 0);
    assert.deepEqual(scene.warnings, []);
    const ids = [...new Set(scene.text.map(t => t.node))].sort((a, b) => a-b);
    assert.equal(ids.length, Object.keys(text).length);
    const boxes = {};
    for (const [i, key] of Object.keys(text).entries()) {
      const words = scene.text.filter(t => t.node === ids[i]);
      assert.equal(words.map(t => t.text).join(''), text[key]);
      assert(words.every(t => t.runs.every(r => r.face === 'book:' + fixtureFont)));
      const x = Math.min(...words.map(t => t.x)), y = Math.min(...words.map(t => t.y));
      boxes[key] = {x, y, width: Math.max(...words.map(t => t.x + t.width)) - x,
                    height: Math.max(...words.map(t => t.y + t.height)) - y};
      if (!['year', 'code', 'digits'].includes(key)) continue;
      assert.equal(words.length, 1, key + ' spans multiple cells');
      const cell = words[0];
      assert.equal(cell.axis, 'combined');
      const gs = cell.runs.flatMap(r => r.glyphs);
      for (const [tag, g] of [['First', gs[0]], ['Last', gs.at(-1)]]) {
        boxes[key + tag] = {x: cell.originX + g[3] * cell.scaleX, y: cell.y,
                            width: g[5] * cell.scaleX, height: cell.height};
      }
    }
    return {image, boxes, cacheVersion: scene.cacheVersion};
  });
}

// Runs in the test document. Range captures the base text separately from
// the ruby container, which includes both the base and its annotation.
async function browserGeometry(mode) {
  const loaded = await document.fonts.load('32px "Field JP"', document.body.textContent);
  await document.fonts.ready;
  if (loaded.length !== 1 || loaded[0].status !== 'loaded') throw Error('Field JP did not load');
  if (getComputedStyle(document.body).writingMode !== mode) throw Error('Wrong writing mode');
  const boxes = {};
  function measure(node, start = 0, end = node.length) {
    const range = document.createRange();
    range.setStart(node, start);
    range.setEnd(node, end);
    const {x, y, width, height} = range.getBoundingClientRect();
    return {x, y, width, height};
  }
  for (const el of document.querySelectorAll('[id]')) {
    const node = el.firstChild;
    boxes[el.id] = measure(node);
    const rt = el.querySelector('rt');
    if (rt) boxes[el.id + 'Note'] = measure(rt.firstChild);
    if (node.length > 1) {
      boxes[el.id + 'First'] = measure(node, 0, 1);
      boxes[el.id + 'Last'] = measure(node, node.length - 1);
    }
  }
  return {boxes, support: {
    all: CSS.supports('text-combine-upright', 'all'),
    digits: CSS.supports('text-combine-upright', 'digits 4'),
    over: CSS.supports('ruby-position', 'over'),
    under: CSS.supports('ruby-position', 'under')
  }};
}

async function browserProbe(engine, type, origin, output) {
  const browser = await type.launch({headless: true});
  try {
    const context = await browser.newContext({viewport, deviceScaleFactor: 1});
    const rejected = [];
    await context.route('**/*', route => {
      const url = new URL(route.request().url());
      if (url.origin === origin) return route.continue();
      rejected.push(url.href);
      return route.abort();
    });
    const page = await context.newPage();
    page.setDefaultTimeout(10000);
    const results = {};
    for (const mode of modes) {
      const response = await page.goto(origin + '/' + mode + '.xhtml');
      assert(response.ok());
      const detail = await page.evaluate(browserGeometry, mode);
      const image = engine + '-' + mode + '.png';
      await page.screenshot({path: path.join(output, image)});
      assert.deepEqual(rejected, []);
      results[mode] = {image, version: browser.version(), ...detail};
    }
    return results;
  } finally {
    await browser.close();
  }
}

const checks = {
  columns: '三列推进方向',
  down: '列内自上而下',
  year: '2026 占一字格 · all',
  code: 'RC 占一字格 · all',
  yearRange: '年份首尾字符从左到右',
  over: '海的注音在右',
  under: '波的注音在左',
  digits: '1234 占一字格 · digits 4'
};

function inspect(result, mode, engine) {
  const {boxes, support = {}} = result;
  const x = b => b.x + b.width / 2, y = b => b.y + b.height / 2;
  for (const key of Object.keys(text)) {
    const b = boxes[key];
    assert(b && b.width > 0 && b.height > 0 && x(b) >= 0 && x(b) <= viewport.width &&
           y(b) >= 0 && y(b) <= viewport.height, engine + ' has an invalid text box for ' + key);
  }
  const dir = mode === 'vertical-rl' ? -1 : 1;
  const {lead, before, after, suffix, yearFirst, yearLast, over, overNote, join, under, underNote,
         ticket, start, end} = boxes;
  const unit = y(before) - y(lead);
  assert(unit > 0);
  // Neighbor centers measure actual line advance even if a browser returns
  // a DOM Range for the untransformed horizontal string inside the cell.
  const advances = {year: (y(after) - y(before)) / unit - 1,
                    code: (y(suffix) - y(after)) / unit - 1,
                    digits: (y(end) - y(start)) / unit - 1};
  const feature = (name, ok) => support[name] === false ? 'unsupported' : ok ? 'pass' : 'different';
  const fits = n => Math.abs(n - 1) < .1;
  const note = (base, rt, side) => side * (x(rt) - x(base)) > 0 &&
    Math.min(base.y + base.height, rt.y + rt.height) > Math.max(base.y, rt.y);
  const states = {
    columns: feature(null, dir * (x(over) - x(lead)) > 0 && dir * (x(start) - x(over)) > 0),
    down: feature(null, y(lead) < y(before) && y(before) < y(after) && y(after) < y(suffix) &&
                        y(over) < y(join) && y(join) < y(under) && y(ticket) < y(start) && y(start) < y(end)),
    year: feature('all', fits(advances.year)),
    code: feature('all', fits(advances.code)),
    yearRange: feature('all', x(yearLast) > x(yearFirst) && Math.abs(y(yearLast) - y(yearFirst)) < .25 * unit),
    over: feature('over', note(over, overNote, 1)),
    under: feature('under', note(under, underNote, -1)),
    digits: feature('digits', fits(advances.digits))
  };
  if (engine !== 'ReaderCore' && states.yearRange === 'different' && states.year === 'pass' &&
      (!yearFirst.width || !yearFirst.height || !yearLast.width || !yearLast.height))
    states.yearRange = 'range';
  if (engine === 'ReaderCore') assert(Object.values(states).every(v => v === 'pass'), JSON.stringify(states));
  return {...result, unit, advances, states};
}

async function main() {
  const {values} = parseArgs({options: {exe: {type: 'string'}, out: {type: 'string'}}});
  if (!values.exe || !values.out) throw Error('Usage: node compare.cjs --exe PATH --out DIRECTORY');
  const exe = path.resolve(values.exe), output = path.resolve(values.out, 'browser');
  await fs.mkdir(output, {recursive: true});
  const tmp = await fs.mkdtemp(path.join(os.tmpdir(), 'reader-vertical-'));
  const assets = new Map();
  const server = http.createServer((req, res) => {
    const asset = assets.get(req.url);
    if (!asset) { res.writeHead(404); res.end(); return; }
    res.writeHead(200, {'Content-Type': asset.type, 'Cache-Control': 'no-store'});
    res.end(asset.data);
  });
  const file = async (name, data, type) => {
    assets.set('/' + name, {type, data});
    const f = path.join(tmp, name);
    await fs.writeFile(f, data);
    return f;
  };
  try {
    const font = await fs.readFile(fontPath);
    const report = {playwrightVersion: require('playwright/package.json').version,
                    rendererSHA256: hash(await fs.readFile(exe)), fontSHA256: hash(font), viewport,
                    fixtureSHA256: {}, results: {ReaderCore: {}}};
    await file(fixtureFont, font, 'font/otf');
    for (const mode of modes) {
      const source = fixture(mode);
      report.fixtureSHA256[mode] = hash(source);
      const name = await file(mode + '.xhtml', source, 'application/xhtml+xml; charset=utf-8');
      report.results.ReaderCore[mode] = await cliProbe(exe, mode, name, output, tmp);
    }
    await new Promise((resolve, reject) => {
      server.once('error', reject);
      server.listen(0, '127.0.0.1', resolve);
    });
    const origin = 'http://127.0.0.1:' + server.address().port;
    for (const [engine, type] of [['Chromium', chromium], ['WebKit', webkit]])
      report.results[engine] = await browserProbe(engine, type, origin, output);
    for (const engine of engines) for (const mode of modes) {
      const detail = inspect(report.results[engine][mode], mode, engine);
      report.results[engine][mode] = detail;
      console.log(engine, mode, detail.states, detail.advances);
    }
    assert.equal(report.rendererSHA256, hash(await fs.readFile(exe)), 'Renderer changed during measurement');
    await fs.writeFile(path.join(output, 'report.json'), JSON.stringify(report, null, 2) + '\n');
    await fs.writeFile(path.join(output, 'index.html'), gallery(report));
  } finally {
    if (server.listening) server.close();
    await fs.rm(tmp, {recursive: true, force: true});
  }
}

function gallery(report) {
  const labels = {pass: '符合', unsupported: '不支持', range: '范围缺失', different: '有差异'};
  const section = mode => {
    const details = engines.map(engine => report.results[engine][mode]);
    const cards = details.map((r, i) => `<figure>
      <figcaption><strong>${engines[i]}</strong> <small>${r.version || report.rendererSHA256.slice(0, 8)}</small></figcaption>
      <a href="${r.image}" target="_blank" rel="noopener"><img src="${r.image}"
         width="${viewport.width}" height="${viewport.height}" alt="${engines[i]} · ${mode}"></a>
      <div>票号 1234 占 <b>${r.advances.digits.toFixed(2)}</b> 格</div>
    </figure>`).join('');
    const rows = Object.entries(checks).map(([key, label]) => {
      const cells = details.map(d => {
        const state = d.states[key];
        return `<td class="${state}">${labels[state]}</td>`;
      }).join('');
      return `<tr><th scope="row">${label}</th>${cells}</tr>`;
    }).join('');
    const missing = details.flatMap((d, i) => d.states.yearRange === 'range' ? [engines[i]] : []);
    const note = missing.length ?
      `<p>${missing.join('、')} 对年份首尾字符的 DOM Range 测量有空框。字符定位这一项无法据此判定，可点开原图查看字形。</p>` : '';
    return `<section class="${mode}"><div class="gallery">${cards}</div>
      <table><thead><tr><th scope="col">观测项</th>${engines.map(e => '<th scope="col">' + e + '</th>').join('')}</tr></thead>
      <tbody>${rows}</tbody></table>${note}</section>`;
  };
  return `<!doctype html>
<html lang="zh-Hans"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width, initial-scale=1">
<meta http-equiv="Content-Security-Policy" content="default-src 'none'; img-src 'self' file: data:; style-src 'unsafe-inline'">
<link rel="icon" href="data:,"><title>日文竖排对照 · ReaderCore</title>
<style>
*{box-sizing:border-box}body{background:#f5f3ea;color:#173b40;margin:0;font:15px/1.6 system-ui,"PingFang SC",sans-serif}
main{width:min(988px,94%);margin:22px auto}
header,figcaption,footer{display:flex;justify-content:space-between;align-items:center;gap:6px;flex-wrap:wrap}
h1{margin:4px 0 0;font:600 28px/1.4 "Songti SC",serif}small,footer,p{color:#486166}p{margin:8px 0 14px}
header small{font:600 15px Georgia,serif;letter-spacing:.05em}a{color:inherit;text-underline-offset:4px}
code{font-size:.94em;color:#824021}input{position:absolute;opacity:0;pointer-events:none}
label{display:inline-block;background:white;cursor:pointer;padding:5px 16px;border:1px solid #acbeba;border-radius:6px;margin:2px 5px 4px 0}
input:checked+label{background:#145d59;color:white;border-color:#145d59}input:focus-visible+label,a:focus-visible{outline:3px solid #c36833}
section{display:none}#rl:checked~.vertical-rl,#lr:checked~.vertical-lr{display:block}
.gallery{display:grid;grid-template-columns:repeat(3,1fr);gap:18px;margin:10px auto 18px}
figure{display:flex;flex-direction:column;align-items:center;background:white;border:1px solid #d8dcd1;border-radius:8px;margin:0;overflow:hidden}
figcaption,figure div{width:100%;padding:6px 14px;background:#e8ede5}figcaption small{font-variant-numeric:tabular-nums}
figure div{text-align:center;color:#60462b;font-size:14px;background:#f0ebe0}b{font-variant-numeric:tabular-nums}
figure a,img{display:block;max-width:100%;height:auto}table{width:100%;border-collapse:collapse;background:white;table-layout:fixed}
th,td{border-bottom:1px solid #d8dcd1;padding:5px 12px;text-align:center;line-height:1.45;font-weight:500}
th:first-child{text-align:left;width:37%}thead th{color:white;background:#214c50;font-weight:600}
.pass{color:#116052}.unsupported,.different,.range{color:#8e4521;background:#fbecdc}
section p,footer{font-size:14px}footer{margin-top:15px;padding-top:12px;border-top:1px solid #d1d4c8}
@media(max-width:680px){main{margin-top:14px}body{font-size:14px}h1{font-size:23px}
.gallery{grid-template-columns:1fr;gap:10px;max-width:360px}th,td{padding:6px 2px;font-size:12px}
thead th{font-size:clamp(9px,2.7vw,12px)}label{padding:5px 11px}th:first-child{width:34%}}
</style></head><body><main>
<header><small>ReaderCore &nbsp; / &nbsp; Field JP</small><a href="report.json">查看测量数据</a></header>
<h1>日文竖排对照</h1>
<p>三种引擎使用同一份 XHTML 和字体。年份与 RC 使用 <code>all</code>，票号使用 <code>digits 4</code>。切换方向，观察各组文字占几格、注音在哪一侧。</p>
<input type="radio" id="rl" name="direction" checked><label for="rl">从右向左排</label>
<input type="radio" id="lr" name="direction"><label for="lr">从左向右排</label>
${modes.map(section).join('')}
<footer>字格按相邻日文字的中心距换算。“不支持”来自当前浏览器的 CSS.supports 检测。<a href="#top">回到页首</a></footer>
</main></body></html>\n`;
}

main().catch(error => {console.error(error); process.exitCode = 1;});
