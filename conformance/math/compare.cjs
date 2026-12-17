// One XHTML document, one pinned OpenType font and three independent layouts.
const assert = require('node:assert/strict');
const {execFileSync} = require('node:child_process');
const {createHash} = require('node:crypto');
const fs = require('node:fs/promises');
const http = require('node:http');
const os = require('node:os');
const path = require('node:path');
const {parseArgs} = require('node:util');
const {chromium, webkit} = require('playwright');
const {PNG} = require('pngjs');

const viewport = {width: 316, height: 448};
const font = 'NotoSansMath-Regular.ttf';
const fontDigest = '3f495fe933c06786e4d5f6d86b8ee70b6753a68ee3b9d87528726de0f6e2c47d';
const digest = data => createHash('sha256').update(data).digest('hex');
const engines = ['ReaderCore', 'Chromium', 'WebKit'];
const ns = 'http://www.w3.org/1998/Math/MathML';
const mi = x => ['mi', x], num = x => ['mn', String(x)], op = x => ['mo', x];
const row = (...args) => ['mrow', ...args];
const cells = (a, b) => ['mtr', ['mtd', num(a)], ['mtd', num(b)]];
const samples = [
  ['script', 'A', 'x subscript one squared equals nine',
    row(['msubsup', mi('x'), num(1), num(2)], op('='), num(9))],
  ['fraction', 'B', 's equals twenty-five tenths',
    row(mi('s'), op('='), ['mfrac', num(25), num(10)])],
  ['radical', 'C', 'r equals the square root of seven plus two',
    row(mi('r'), op('='), ['msqrt', row(num(7), op('+'), num(2))])],
  ['matrix', 'D', 'M equals the matrix with rows one two and three four',
    row(mi('M'), op('='), op('('), ['mtable', cells(1, 2), cells(3, 4)], op(')'))]
].map(([id, label, altText, expression]) => {
  const nodes = [{role:'math', parent:0}];
  const element = ([role, ...children], parent) => {
    const index = nodes.push({role, parent});
    if (typeof children[0] === 'string') nodes.at(-1).text = children[0];
    const content = children.map(c => Array.isArray(c) ? element(c, index) : c).join('');
    return `<${role}>${content}</${role}>`;
  };
  const xhtml = `<p>${label} <math xmlns="${ns}" id="${id}" alttext="${altText}">${element(expression, 1)}</math></p>`;
  return {id, label, altText, xhtml, nodes};
});

const fixture = `<!DOCTYPE html>
<html xmlns="http://www.w3.org/1999/xhtml" lang="en">
<head><title>MathML | ReaderCore</title><style>
@font-face{font-family:"Noto Sans Math";src:url("${font}") format("truetype")}
html,body {background:white}
body {margin:20px;padding:0;font:32px/3.1 "Noto Sans Math",serif;color:#ae4b2c}
p {margin:0;padding:0}
math, math * {font-family:"Noto Sans Math",serif;color:#104550}
</style></head>
<body>${samples.map(s => s.xhtml).join('\n')}</body></html>\n`;

async function browserGeometry() {
  const family = '"Noto Sans Math"';
  const fonts = await document.fonts.load('32px ' + family, document.body.textContent);
  await document.fonts.ready;
  if (fonts.length !== 1 || fonts[0].status !== 'loaded') throw Error('Math font did not load');
  const bounds = element => {
    const {x, y, width, height} = element.getBoundingClientRect();
    return {x,y,width,height};
  };
  return [...document.querySelectorAll('math')].map(m => {
    const elements = [m, ...m.querySelectorAll('*')];
    const nodes = elements.map(el => {
      const style = getComputedStyle(el);
      if (!style.fontFamily.includes('Noto Sans Math')) throw Error('Unexpected math family');
      return {role:el.localName, parent:elements.indexOf(el.parentElement)+1,
              ...(el.childElementCount ? {} : {text:el.textContent}), ...bounds(el)};
    });
    // Measure independent HTML and MathML baselines in an offscreen copy.
    // Its math box must retain its original dimensions.
    const copy = m.parentNode.cloneNode(true);
    copy.style.cssText = 'position:absolute;visibility:hidden;top:0;left:-1000px;width:800px';
    const math = copy.querySelector('math');
    const mark = document.createElementNS(m.namespaceURI, 'mspace');
    for (const key of ['width','height','depth']) mark.setAttribute(key, '0px');
    math.append(mark);
    const probe = document.createElementNS(document.documentElement.namespaceURI, 'span');
    probe.style.cssText = 'display:inline-block;vertical-align:baseline;width:0;height:0';
    copy.append(probe);
    document.body.append(copy);
    const clone = bounds(math), offsetY = nodes[0].y - clone.y;
    const baseline = bounds(mark).y + offsetY, lineBaseline = bounds(probe).y + offsetY;
    copy.remove();
    return {id:m.id, altText:m.getAttribute('alttext'), display:m.getAttribute('display')==='block',
            nodes, baseline, lineBaseline, probeWidth:clone.width, probeHeight:clone.height};
  });
}

async function browserProbe(name, type, origin, output) {
  const browser = await type.launch({headless:true});
  try {
    const context = await browser.newContext({viewport, deviceScaleFactor:1});
    const rejected = [];
    await context.route('**/*', route => {
      const url = new URL(route.request().url());
      if (url.origin === origin) return route.continue();
      rejected.push(url.href);
      return route.abort();
    });
    const page = await context.newPage();
    page.setDefaultTimeout(12000);
    const fontResponse = page.waitForResponse(origin + '/' + font);
    assert((await page.goto(origin + '/sample.xhtml')).ok());
    const math = await page.evaluate(browserGeometry);
    assert.equal(digest(await (await fontResponse).body()), fontDigest);
    const image = name+'.png';
    await page.screenshot({path: path.join(output,image)});
    assert.deepEqual(rejected, []);
    return {image, version:browser.version(), math};
  } finally { await browser.close(); }
}

async function browsers(bytes, output) {
  const server = http.createServer((req,res) => {
    if (req.url === '/sample.xhtml') {
      res.writeHead(200, {'Content-Type':'application/xhtml+xml; charset=utf-8'});
      res.end(fixture);
    } else if (req.url === '/'+font) {
      res.writeHead(200, {'Content-Type':'font/ttf'});
      res.end(bytes);
    } else { res.writeHead(404); res.end(); }
  });
  try {
    await new Promise((resolve,reject) => {
      server.once('error',reject);
      server.listen(0,'127.0.0.1',resolve);
    });
    const origin = 'http://127.0.0.1:'+server.address().port;
    const result = {};
    for (const [name,type] of [['Chromium',chromium], ['WebKit',webkit]])
      result[name] = await browserProbe(name,type,origin,output);
    return result;
  } finally { server.close(); }
}

async function cliProbe(exe, tmp, output) {
  const image = 'ReaderCore.png', json = path.join(tmp, 'scene.json');
  execFileSync(exe, [path.join(tmp, 'sample.xhtml'), '--font', path.join(tmp, font),
    '--width', String(viewport.width), '--height', String(viewport.height),
    '--paragraph', 'greedy', '--output', path.join(output, image), '--json', json],
    {cwd:tmp, timeout:30000});
  const scene = JSON.parse(await fs.readFile(json, 'utf8'));
  assert.equal(scene.layoutEngine, 'flow');
  assert.equal(scene.pages.length, 1);
  assert.equal(scene.missingGlyphs, 0);
  assert.deepEqual(scene.warnings, []);
  assert.equal(scene.math.length, samples.length);
  const printed = scene.text.filter(t => t.text.trim());
  assert(printed.every(t => t.runs.length && t.runs.every(r => r.face === 'book:' + font)));
  const source = printed.filter(t => t.node > 0);
  assert.deepEqual(source.map(t => t.text), samples.flatMap(s =>
    [s.label, ...s.nodes.filter(n => n.text).map(n => n.text)]));
  // Each leaf in this fixture has one independent, complete DOM text node.
  assert(source.every((t,i) => (!i || source[i-1].node < t.node) &&
    t.begin === 0 && t.end === Buffer.byteLength(t.text)));
  const content = n => printed.filter(t => t.command >= n.commandBegin && t.command < n.commandEnd);
  const math = scene.math.map((m, i) => {
    const root = m.nodes[0], label = source.find(t => t.text === samples[i].label);
    const nodes = m.nodes.map(n => {
      const parent = n.parent && m.nodes[n.parent-1];
      assert(n.commandBegin < n.commandEnd && (!parent ||
        (parent.commandBegin <= n.commandBegin && n.commandEnd <= parent.commandEnd)));
      if (!['mi','mn','mo'].includes(n.role)) return n;
      const tokens = content(n);
      assert.equal(tokens.length, 1);
      const {text, node, begin, end, baseline} = tokens[0];
      assert(node > 0);
      return {...n, text, source:{node,begin,end}, paintBaseline:baseline};
    });
    const generated = content(root).filter(t => t.node === 0);
    assert.deepEqual(generated.map(t => t.text), m.id === 'radical' ? ['√'] : []);
    assert(generated.every(t => t.begin === 0 && t.end === 0));
    assert.equal(m.mathFont, true);
    return {...m, nodes, baseline:root.baseline, lineBaseline:label.baseline, generated};
  });
  return {image, version:'Flow · greedy', cacheVersion:scene.cacheVersion, math};
}

const right = r => r.x + r.width, bottom = r => r.y + r.height;
const cx = r => r.x + r.width/2, cy = r => r.y + r.height/2;
const overlapX = (a,b) => a.x < right(b) && b.x < right(a);
const overlapY = (a,b) => a.y < bottom(b) && b.y < bottom(a);
const within = (a,b) => Math.abs(a-b) < 0.05;

// Sample ink in one engine's own role boxes. Never subtract two screenshots.
function ink(png, box) {
  let count = 0, longest = 0, lineY = null, firstY = null, lastY = null;
  for (let y=Math.max(0,Math.floor(box.y)); y<Math.min(png.height,bottom(box)); ++y) {
    let run = 0;
    for (let x=Math.max(0,Math.floor(box.x)); x<Math.min(png.width,right(box)); ++x) {
      const i = 4 * (y*png.width+x);
      if (png.data[i+3] >= 128 && png.data[i+1] < 185) {
        count++;
        firstY ??= y+0.5;
        lastY = y+0.5;
        if (++run > longest) { longest = run; lineY = y+0.5; }
      } else run = 0;
    }
  }
  return {count, longest, lineY, firstY, lastY};
}

function relations(m, png, reader) {
  const find = role => m.nodes.find(n => n.role === role);
  const group = role => m.nodes.filter(n => n.parent === m.nodes.indexOf(find(role))+1);
  const numbers = m.nodes.filter(n => n.role === 'mn');
  const rule = region => {
    const stripe = ink(png, region);
    m.stripe = {...stripe, region};
    return stripe.longest >= region.width/2 &&
      (!reader || (m.rules.length === 1 && ink(png, m.rules[0]).longest >= region.width/2));
  };
  switch (m.id) {
    case 'script': {
      const [base, sub, sup] = group('msubsup');
      return cx(base) < cx(sub) && cx(base) < cx(sup) && overlapX(sub,sup) &&
        cy(sup) < cy(base) && cy(base) < cy(sub) && bottom(sup) <= sub.y &&
        (!reader || (sup.baseline < base.baseline && base.baseline < sub.baseline));
    }
    case 'fraction': {
      const frac = find('mfrac'), [top, low] = group('mfrac');
      return overlapX(top,low) && bottom(top) < low.y &&
        rule({x:frac.x, width:frac.width, y:bottom(top), height:low.y-bottom(top)}) &&
        (!reader || (top.baseline < m.rules[0].y && bottom(m.rules[0]) < low.baseline));
    }
    case 'radical': {
      const radical = find('msqrt'), [operand] = group('msqrt');
      m.hook = ink(png, {...radical, width:operand.x-radical.x});
      return operand.x > radical.x && operand.y > radical.y && m.hook.count > 0 &&
        m.hook.firstY < cy(operand) && m.hook.lastY > cy(operand) &&
        rule({x:operand.x, width:operand.width, y:radical.y, height:operand.y-radical.y});
    }
    case 'matrix': {
      const [a,b,c,d] = numbers;
      const [left, rightFence] = m.nodes.filter(n => n.text === '(' || n.text === ')');
      return right(a) <= b.x && right(c) <= d.x && bottom(a) <= c.y && bottom(b) <= d.y &&
        overlapY(a,b) && overlapY(c,d) && overlapX(a,c) && overlapX(b,d) &&
        cx(left) < a.x && right(b) < cx(rightFence) && [left,rightFence].every(fence =>
          fence.y < cy(a) && cy(c) < bottom(fence)) &&
        (!reader || (within(a.baseline,b.baseline) && within(c.baseline,d.baseline)));
    }
  }
}

async function inspect(name, result, output) {
  const png = PNG.sync.read(await fs.readFile(path.join(output, result.image)));
  assert.equal(png.width, viewport.width);
  assert.equal(png.height, viewport.height);
  assert.equal(result.math.length, samples.length);
  for (const [i,m] of result.math.entries()) {
    const expected = samples[i], root = m.nodes[0], reader = name === 'ReaderCore';
    const roles = m.nodes.map(({role,parent,text}) => ({role,parent,...(text ? {text} : {})}));
    const leaves = m.nodes.filter(n => n.text);
    m.ink = ink(png,root);
    for (const n of leaves) n.ink = ink(png,n);
    m.checks = {
      source: m.id === expected.id && m.altText === expected.altText && !m.display &&
        JSON.stringify(roles) === JSON.stringify(expected.nodes),
      boxes: m.nodes.every(n => n.width > 0 && n.height > 0 && n.x >= 0 && n.y >= 0 &&
        right(n) <= png.width && bottom(n) <= png.height) &&
        (!i || bottom(result.math[i-1].nodes[0]) < root.y),
      baseline: root.y < m.baseline && m.baseline < bottom(root) &&
        within(m.baseline,m.lineBaseline) && (reader ?
          within(leaves.find(n => n.role === 'mi').paintBaseline,m.baseline) :
          within(m.probeWidth,root.width) && within(m.probeHeight,root.height)),
      ink: m.ink.count > 0 && leaves.every(n => n.ink.count > 0)
    };
    m.checks.structure = m.checks.source && m.checks.boxes && relations(m,png,reader);
    m.pass = Object.values(m.checks).every(Boolean);
    console.log(name, m.id, m.pass ? 'pass' : m.checks, 'baseline Δ', m.baseline-m.lineBaseline);
  }
  result.pass = result.math.every(m => m.pass);
}

function gallery({results, playwrightVersion}) {
  const labels = ['上下标', '分式', '根式', '矩阵'];
  const cards = engines.map(name => {
    const r = results[name];
    const guides = r.math.map(m =>
      `<i style="top:${100*m.lineBaseline/viewport.height}%"></i>`).join('');
    return `<figure><figcaption>${name} <small>${r.version}</small></figcaption>
      <a href="${r.image}"><img src="${r.image}" alt="${name} 的上下标、分式、根式和矩阵">${guides}</a></figure>`;
  }).join('');
  const table = samples.map((s,i) => {
    const cells = engines.map(name => {
      const m = results[name].math[i], root = m.nodes[0];
      const failed = Object.keys(m.checks).filter(k => !m.checks[k]);
      return `<td>${m.pass ? '<b>通过</b>' : '<strong>'+failed.join(', ')+'</strong>'}
        <small>${root.width.toFixed(1)} × ${root.height.toFixed(1)}<br>Δ ${(m.baseline-m.lineBaseline).toFixed(2)}</small></td>`;
    }).join('');
    return `<tr><th scope="row">${s.label} · ${labels[i]}<small>${s.nodes.length} 个节点</small></th>${cells}</tr>`;
  }).join('');
  return `<!doctype html>
<html lang="zh-Hans"><meta charset="utf-8"><meta name="viewport" content="width=device-width, initial-scale=1">
<title>ReaderCore · 数学公式排版对照</title>
<style>
*{box-sizing:border-box}body{max-width:1040px;margin:auto;padding:20px;color:#183440;background:#f6f5ef;
 font:15px/1.55 system-ui,sans-serif;font-variant-numeric:tabular-nums}
header,footer,figcaption{display:flex;align-items:center;justify-content:space-between;gap:8px;flex-wrap:wrap}
header{padding-bottom:12px;border-bottom:1px solid #c9d0c9}
h1{font:500 clamp(26px,4vw,40px)/1.25 Georgia,"Songti SC",serif;margin:22px 0 8px}
p,small,footer{color:#485f66}p{margin:8px 0 14px}small{display:block;font-weight:400}
a,b{color:#0a615c;text-underline-offset:4px}strong{color:#ae4b2c}
input{accent-color:#0a615c}label{cursor:pointer}
section{display:grid;grid-template-columns:repeat(3,1fr);gap:clamp(8px,2vw,24px);margin:16px 0}
figure{margin:0}figure a{display:block;position:relative;background:white;box-shadow:0 1px 6px #1c354220}
figcaption{margin-bottom:6px;font-weight:650}img{display:block;width:100%}
i{display:none;position:absolute;left:4%;right:4%;border-top:1px dashed #ba6037ab;pointer-events:none}
input:checked~section i{display:block}table{border-collapse:collapse;width:100%;text-align:left}
th,td{padding:8px 2px;border-block:1px solid #c9d0c9}
footer{font-size:13px;padding-top:12px}
@media(max-width:680px){body{font-size:13px;padding:10px}section{grid-template-columns:1fr}figure{width:min(100%,316px);margin:auto}}
</style>
<header><b>ReaderCore &nbsp; / &nbsp; MathML</b><a href="report.json">查看原始测量数据</a></header>
<h1>四种行内公式的排版对照</h1>
<p>三个引擎读取同一份 XHTML 和 Noto Sans Math 字体。点击图片查看原图，观察分式的字号、根号的横线与矩阵间距。</p>
<input type="checkbox" id="guides"><label for="guides">标出相邻正文的基线</label>
<section>${cards}</section>
<p>检查原文与节点层级、可见墨迹、结构关系和各自的行内基线。下表列出公式宽 × 高，以及公式基线相对正文的偏移 Δ，单位为 CSS 像素。</p>
<table><thead><tr><th>公式</th>${engines.map(n=>'<th>'+n+'</th>').join('')}</tr></thead><tbody>${table}</tbody></table>
<footer><span>${viewport.width} × ${viewport.height} &nbsp; / &nbsp; 32 px &nbsp; / &nbsp; 1×</span>
<span>Playwright ${playwrightVersion}</span></footer></html>\n`;
}

async function main() {
  const {values} = parseArgs({options:{exe:{type:'string'}, out:{type:'string'}}});
  if (!values.exe || !values.out) throw Error('Usage: node compare.cjs --exe PATH --out DIRECTORY');
  const exe = path.resolve(values.exe), output = path.resolve(values.out, 'browser');
  const bytes = await fs.readFile(path.join(__dirname,'fonts',font));
  assert.equal(digest(bytes),fontDigest,'Unexpected math font');
  const report = {playwrightVersion:require('playwright/package.json').version,
    rendererSHA256:digest(await fs.readFile(exe)), fontSHA256:fontDigest,
    fixtureSHA256:digest(fixture), viewport};
  await fs.mkdir(output,{recursive:true});
  const tmp = await fs.mkdtemp(path.join(os.tmpdir(),'reader-math-'));
  try {
    await fs.writeFile(path.join(tmp,font),bytes);
    await fs.writeFile(path.join(tmp,'sample.xhtml'),fixture);
    report.results = {ReaderCore:await cliProbe(exe,tmp,output), ...await browsers(bytes,output)};
    for (const name of engines) await inspect(name,report.results[name],output);
    assert.equal(report.rendererSHA256,digest(await fs.readFile(exe)),'Renderer changed during measurement');
    report.pass = engines.every(name => report.results[name].pass);
    await fs.writeFile(path.join(output,'report.json'),JSON.stringify(report,null,2)+'\n');
    await fs.writeFile(path.join(output,'index.html'),gallery(report));
    assert(report.pass, 'Check failure. See ' + path.join(output,'report.json'));
  } finally { await fs.rm(tmp,{recursive:true,force:true}); }
}

main().catch(e => {console.error(e); process.exitCode = 1;});
