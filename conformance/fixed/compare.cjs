// The same EPUB, its unmodified spine documents and three independent renderers.
const assert = require('node:assert/strict');
const {execFileSync} = require('node:child_process');
const {createHash} = require('node:crypto');
const fs = require('node:fs/promises');
const os = require('node:os');
const path = require('node:path');
const {parseArgs} = require('node:util');
const {chromium, webkit} = require('playwright');
const {PNG} = require('pngjs');

const sha = bytes => createHash('sha256').update(bytes).digest('hex');
const engines = ['ReaderCore', 'Chromium', 'WebKit'];
const family = 'Source Serif 4', font = 'EPUB/fonts/SourceSerif4-Regular.otf';
const origin = 'https://journal.invalid/';
const views = [
  {key:'cover', width:480, height:640, slots:[[1,0]], label:'封面', note:'书名居中，副标题链接到西岸。'},
  {key:'river', width:960, height:640, slots:[[2,0],[3,480]], label:'两岸', note:'鹤翼、太阳和金色水线横跨两页。'},
  {key:'chart', width:960, height:640, slots:[[4,0],[5,480]], label:'航迹', note:'左页的 SVG 原点为 (40, 20)，右页保留可选正文。'},
  {key:'night', width:800, height:480, slots:[[6,80]], label:'夜色', note:'作者页宽 640 像素。月亮在右侧裁切，白边不接收书页点击。'}
];
const quotes = [null, 'The Long Way Home', 'Each leaves a little ladder',
                'A wing beats twice', null, 'I count seven birds', 'The last light goes'];
const near = (a,b) => Math.abs(a-b) < .05;
const rect = (x,y,width,height) => ({x,y,width,height});
const center = b => ({x:Math.floor(b.x+b.width/2), y:Math.floor(b.y+b.height/2)});
const contains = (b,p) => p.x>=b.x && p.x<b.x+b.width && p.y>=b.y && p.y<b.y+b.height;
const sameBox = (a,b) => ['x','y','width','height'].every(k => near(a[k],b[k]));

// Decode only the locally built fixture. Parse the packaged OPF and use the
// exact ZIP entries as response bodies, including the CSS and font.
function publication(file) {
  const source = execFileSync('python3',['-B','-c',`
import base64, json, pathlib, sys, zipfile
from xml.etree import ElementTree as ET
import publication as book
file = pathlib.Path(sys.argv[1])
file.write_bytes(book.build())
with zipfile.ZipFile(file) as archive:
    root = ET.fromstring(archive.read("EPUB/package.opf"))
    items = {i.get("id"): ("EPUB/" + i.get("href"), i.get("media-type"))
             for i in root.find("{*}manifest")}
    data = {key: [mime, base64.b64encode(archive.read(key)).decode()] for key,mime in items.values()}
    pages = [None]
    for item in root.find("{*}spine"):
        key, mime = items[item.get("idref")]
        dom = ET.fromstring(archive.read(key))
        body = dom.find("{*}body")
        if body is None:
            pages.append(dict(key=key, width=480, height=640, art=key))
            continue
        viewport = dom.find(".//{*}meta[@name='viewport']").get("content")
        dims = dict(k.strip().split("=") for k in viewport.split(","))
        link = body.find(".//{*}a")
        anchor = body.find(".//*[@id]")
        pages.append(dict(key=key, width=int(dims["width"]), height=int(dims["height"]),
                          art="EPUB/" + body.find("{*}img").get("src"),
                          href=link.get("href"), id=anchor.get("id"), text=anchor.text,
                          blocks=[b.text for b in body.iter() if (b.text or "").strip()]))
    print(json.dumps(dict(pages=pages, data=data)))
`,file], {cwd:__dirname, maxBuffer:4<<20});
  const {pages,data} = JSON.parse(source);
  assert.equal(pages.length,7);
  const records = new Map();
  for (const [key,[mime,b64]] of Object.entries(data)) {
    const bytes = Buffer.from(b64,'base64');
    records.set(key,{mime,bytes,sha256:sha(bytes)});
  }
  return {pages,records};
}

function readerPage(sheet, item) {
  const {spine,links,images,text,anchors,destination} = sheet;
  assert.equal(sheet.chapter,item.key);
  assert.equal(sheet.scale,1);
  assert.deepEqual(images.map(x => x.src),[item.id ? item.art : 'epub:svg']);
  assert.deepEqual(images[0].display,destination);
  const part = {spine,destination,art:images[0].author};
  if (!item.id) {
    assert.deepEqual([...text,...anchors,...links],[]);
    return {...part, point:{x:111,y:112}};
  }
  assert.deepEqual(anchors.map(a=>a.id),[item.id]);
  assert(links.length && links.every(l=>l.href===item.href));
  const blocks = new Map();
  for (const t of text) {
    assert(t.node && t.faces.length && t.faces.every(f=>f==='book:'+font));
    if (!blocks.has(t.node)) blocks.set(t.node,[]);
    blocks.get(t.node).push(t);
  }
  assert.equal(blocks.size,item.blocks.length);
  // Spaces may collapse or disappear at a line break, but no other source
  // bytes may be omitted, replaced or reordered.
  let selection;
  Array.from(blocks.entries()).forEach(([node,runs],i) => {
    const original = item.blocks[i], bytes = Buffer.from(original);
    let end = 0;
    for (const t of runs) {
      assert(end<=t.begin && t.begin<t.end && t.end<=bytes.length);
      assert.equal(bytes.subarray(end,t.begin).toString().trim(),'');
      assert.equal(bytes.subarray(t.begin,t.end).toString(),t.text);
      end = t.end;
    }
    assert.equal(bytes.subarray(end).toString().trim(),'');
    if (original===item.text) {
      const offset = bytes.indexOf(quotes[spine]);
      assert(offset>=0);
      selection = {spine,text:quotes[spine],start:[node,offset],end:[node,offset+Buffer.byteLength(quotes[spine])]};
    }
  });
  const link = links.reduce((a,b)=>a.author.width>b.author.width?a:b);
  return {...part,anchor:anchors[0].author,href:item.href,link:links.map(l=>l.author),
          point:center(link.author),selection,face:text[0].faces[0]};
}

async function reader(exe,book,tmp,out,pages) {
  const results = [];
  for (const v of views) {
    const image = 'ReaderCore-'+v.key+'.png', file = path.join(tmp,'sheet.json');
    async function run(spine,...args) {
      execFileSync(exe,[book,'--width',String(v.width),'--height',String(v.height),'--spine',String(spine),
        '--output',path.join(tmp,'paint.png'),'--json',file,...args],{timeout:30000,cwd:tmp});
      const report = JSON.parse(await fs.readFile(file));
      assert.equal(report.layoutEngine,'fixed');
      assert.equal(report.missingGlyphs,0);
      assert.deepEqual(report.warnings,[]);
      assert.deepEqual(report.pages.map(p=>p.spine),v.slots.map(([s])=>s));
      return report;
    }
    const r = await run(v.slots[0][0],'--cache-replay','--resume');
    assert(r.cacheBytes>0 && r.resumes===v.slots.length);
    await fs.copyFile(path.join(tmp,'paint.png'),path.join(out,image));
    const parts = [];
    for (const [index,[s,x]] of v.slots.entries()) {
      const p = readerPage(r.pages[index],pages[s]);
      const flags = p.selection ? ['--highlight',quotes[s]] : [];
      const hit = await run(s,'--hit',String(x+p.point.x),String(p.point.y),...flags);
      assert.equal(hit.hit.spine,s);
      assert.equal(hit.hit.href,p.href??null);
      assert(near(hit.hit.x,p.point.x) && near(hit.hit.y,p.point.y));
      // A half-open range through the end of a text node can point to
      // offset zero of the following node.
      if (p.selection && p.selection.end[1]===Buffer.byteLength(pages[s].text)
          && hit.selection.end[1]===0) p.selection.end=[p.selection.end[0]+1,0];
      assert.deepEqual(hit.selection,p.selection??null);
      if (p.href) {
        assert(hit.highlights.length && hit.hit.cluster);
        p.quoteBoxes = hit.highlights.map(b=>({...b,x:b.x-x}));
      } else assert.equal(hit.hit.cluster,null);
      parts.push(p);
    }
    if (v.key==='night') assert.equal((await run(6,'--hit','735','94')).hit,null);
    results.push({key:v.key,image,pages:parts});
  }
  return results;
}

// The outer document is a sheet holder only. Its own CSS cannot cascade
// into the original, independent XHTML and SVG documents.
function holder(view,pages) {
  return '<!doctype html><meta charset="utf-8"><style>body{margin:0;background:white}'+
    'iframe{position:absolute;border:0;top:0}</style>'+view.slots.map(([s,x])=>
      `<iframe name="p${s}" scrolling="no" src="/${pages[s].key}" style="left:${x}px" width="${pages[s].width}" height="${pages[s].height}"></iframe>`
    ).join('');
}

async function inspectFrame({item,quote,point,family}) {
  const box = r => ({x:r.x,y:r.y,width:r.width,height:r.height});
  const bounds = e => box(e.getBoundingClientRect());
  const element = document.elementFromPoint(point.x,point.y);
  if (innerWidth!==item.width || innerHeight!==item.height) throw Error('Wrong author viewport');
  if (!item.id) {
    const root = document.documentElement, v = root.viewBox.baseVal;
    const center = new DOMPoint(151,132).matrixTransform(root.getScreenCTM());
    if (element?.localName!=='circle' || !element.isPointInFill(new DOMPoint(0,0)))
      throw Error('Missed compass');
    return {art:bounds(root),viewBox:box(v), compass:{x:center.x,y:center.y}};
  }
  const face = await document.fonts.load('20px "'+family+'"',document.body.textContent);
  await document.fonts.ready;
  const img = document.querySelector('img');
  await img.decode();
  if (face.length!==1 || face[0].status!=='loaded') throw Error('Missing embedded face');
  const blocks = [...document.querySelectorAll('p,h1')];
  if (blocks.some(e=>!getComputedStyle(e).fontFamily.includes(family))) throw Error('Wrong family');
  const anchor = document.getElementById(item.id), node = anchor.firstChild;
  const start = node.data.indexOf(quote);
  if (start<0) throw Error('Missing source quote');
  const range = document.createRange(), selection = getSelection();
  range.setStart(node,start);
  range.setEnd(node,start+quote.length);
  selection.removeAllRanges();
  selection.addRange(range);
  const text = selection.toString(), quoteBoxes = [...range.getClientRects()].map(box);
  selection.removeAllRanges();
  const a = document.querySelector('a');
  if (document.elementFromPoint(point.x,point.y)?.closest('a')!==a) throw Error('Missed link in '+item.key);
  const moon = document.querySelector('.moon');
  return {face:face[0].family,art:bounds(img),anchor:bounds(anchor),href:a.getAttribute('href'),
          link:[...a.getClientRects()].map(box),quote:text,quoteBoxes,blocks:blocks.map(b=>b.textContent),
          ...(moon?{moon:bounds(moon)}:{})};
}

async function browser(name,type,pub,reference,out) {
  const engine = await type.launch({headless:true});
  const {pages,records} = pub;
  const results = [];
  try {
    for (const [i,v] of views.entries()) {
      const context = await engine.newContext({viewport:{width:v.width,height:v.height},deviceScaleFactor:1,
                                               serviceWorkers:'block'});
      const rejected = [], responses = [];
      await context.route('**/*', route => {
        const url = route.request().url();
        if (url===origin) return route.fulfill({contentType:'text/html',body:holder(v,pages)});
        const record = url.startsWith(origin) && records.get(url.slice(origin.length));
        if (record) return route.fulfill({contentType:record.mime,body:record.bytes});
        rejected.push(url);
        return route.abort();
      });
      const page = await context.newPage();
      page.setDefaultTimeout(12000);
      page.on('response', res => { if (res.url()!==origin) responses.push(res); });
      await page.goto(origin);
      const parts = [];
      for (const [index,[s]] of v.slots.entries()) {
        const item = pages[s], point = reference[i].pages[index].point;
        const frame = page.frame({name:'p'+s});
        assert.equal(frame.url(),origin+item.key);
        const measured = await frame.evaluate(inspectFrame,{item,quote:quotes[s],point,family});
        const destination = await (await frame.frameElement()).boundingBox();
        if (item.id) {
          assert.equal(measured.quote,quotes[s]);
          assert.deepEqual(measured.blocks,item.blocks);
          assert.equal(measured.href,item.href);
        } else {
          assert.deepEqual(measured.viewBox,rect(40,20,480,640));
          assert.deepEqual(measured.compass,point);
        }
        parts.push({spine:s,point,destination,...measured});
      }
      const responseSHA256 = {};
      for (const response of responses) {
        const key = response.url().slice(origin.length);
        const hash = sha(await response.body());
        assert.equal(hash,records.get(key).sha256,key+' bytes differ');
        responseSHA256[key] = hash;
      }
      for (const [s] of v.slots) {
        const item = pages[s];
        const needed = item.id?[item.key,item.art,'EPUB/journal.css',font]:[item.key];
        for (const key of needed) assert(responseSHA256[key],name+' did not load '+key);
      }
      const image = name+'-'+v.key+'.png';
      await page.screenshot({path:path.join(out,image)});
      if (v.key==='night') {
        assert.deepEqual(parts[0].moon,rect(586,30,128,128));
        assert(await page.evaluate(()=>document.elementFromPoint(735,94)?.localName!=='iframe'));
      }
      for (const p of parts) {
        if (!p.href) continue;
        const frame = page.frame({name:'p'+p.spine});
        const url = new URL(p.href,frame.url());
        await Promise.all([frame.waitForURL(url.href),
          page.mouse.click(p.destination.x+p.point.x,p.destination.y+p.point.y)]);
        assert(await frame.evaluate(()=>!!document.querySelector(':target')));
        p.target = url.pathname+url.hash;
      }
      assert.deepEqual(rejected,[]);
      results.push({key:v.key,image,pages:parts,responseSHA256});
      await context.close();
    }
    return {version:engine.version(),views:results};
  } finally {await engine.close();}
}

function colors(png,key) {
  const probes = [];
  const color = (x,y) => [...png.data.subarray(4*(y*png.width+x),4*(y*png.width+x+1))];
  function spot(label,x,y,rgb) {
    const actual = color(x,y), target = [...Buffer.from(rgb+'ff','hex')];
    assert(actual.every((c,i)=>Math.abs(c-target[i])<=2),[key,label,x,y,actual,rgb].join(' '));
    probes.push({label,x,y,rgba:actual});
  }
  if (key==='river') {
    for (const x of [479,480]) {
      spot('wing',x,151,'133541');
      spot('sun',x,237,'ffefba');
      spot('bank',x,480,'103542');
      for (let y=0;y<640;++y) assert(Math.min(...color(x,y))<245,'White gutter in panorama');
    }
    for (let x=456;x<504;++x) spot('water',x,360,'ffcc89');
  } else if (key==='night') {
    spot('moon',719,94,'ff7756');
    for (let y=0;y<480;++y) for (let x=0;x<80;++x)
      assert([...color(x,y),...color(x+720,y)].every(c=>c===255),'Ink in outside margin');
  } else if (key==='chart') {
    spot('hub',111,112,'183848');
    spot('needle',113,102,'f47d58');
  } else {
    spot('cover',40,40,'103542');
  }
  return probes;
}

// Each quote sits on a solid field in this edition. Look for actual glyph
// ink within that engine's own range rectangles, including wrapped quotes.
function quoteInk(png,page) {
  let pixels=0;
  for (const box of page.quoteBoxes) {
    const x = page.destination.x+box.x;
    for (let y=Math.ceil(box.y);y<Math.floor(box.y+box.height);++y) {
      for (let col=Math.ceil(x);col<Math.floor(x+box.width);++col) {
        const offset = 4*(png.width*y+col);
        const [r,g,b] = png.data.subarray(offset,offset+3);
        if (page.spine===5 ? r<100 && g<130 && b<150 : r>175 && g>160 && b>135) ++pixels;
      }
    }
  }
  return pixels;
}

async function check(name,results,reference,out) {
  for (const [i,v] of views.entries()) {
    const r = results[i], bytes = await fs.readFile(path.join(out,r.image));
    const png = PNG.sync.read(bytes);
    assert.equal(png.width,v.width);
    assert.equal(png.height,v.height);
    r.sha256 = sha(bytes);
    r.probes = colors(png,v.key);
    for (const [index,[s,x]] of v.slots.entries()) {
      const page=r.pages[index], ref=reference[i].pages[index];
      const viewport = rect(x,0,s===6?640:480,v.height);
      assert(sameBox(page.destination,viewport));
      const art = [2,3].includes(s)?rect(s===2?0:-480,0,960,640):rect(0,0,viewport.width,v.height);
      assert(sameBox(page.art,art),'Art position on page '+s);
      if (s===4) continue;
      assert(['x','y','width'].every(k=>near(page.anchor[k],ref.anchor[k])),'Anchor on page '+s);
      assert(page.link.some(b=>contains(b,page.point)),'Missed link on page '+s);
      assert(page.quoteBoxes.length && page.quoteBoxes.every(b=>contains(page.anchor,center(b))),
             'Quote outside its paragraph on page '+s);
      page.quoteInk = quoteInk(png,page);
      assert(page.quoteInk>0,'Missing text on page '+s);
    }
    console.log(name,v.key,'OK');
  }
}

async function main() {
  const {values} = parseArgs({options:{exe:{type:'string'},out:{type:'string'}}});
  if (!values.exe||!values.out) throw Error('Usage: node compare.cjs --exe PATH --out DIRECTORY');
  const exe = path.resolve(values.exe), out = path.resolve(values.out,'browser');
  await fs.mkdir(out,{recursive:true});
  const tmp = await fs.mkdtemp(path.join(os.tmpdir(),'reader-fixed-'));
  try {
    const file = 'the-long-way-home.epub', book=path.join(out,file), pub=publication(book);
    const report = {playwrightVersion:require('playwright/package.json').version,book:file,
      bookSHA256:sha(await fs.readFile(book)),rendererSHA256:sha(await fs.readFile(exe)),
      manifestSHA256:Object.fromEntries([...pub.records].map(([k,r])=>[k,r.sha256])),results:{}};
    const ref = await reader(exe,book,tmp,out,pub.pages);
    report.results.ReaderCore={version:report.rendererSHA256.slice(0,12),views:ref};
    await check('ReaderCore',ref,ref,out);
    for (const [name,type] of [['Chromium',chromium],['WebKit',webkit]]) {
      report.results[name] = await browser(name,type,pub,ref,out);
      await check(name,report.results[name].views,ref,out);
    }
    assert.equal(report.rendererSHA256,sha(await fs.readFile(exe)),'Renderer changed during run');
    assert.equal(report.bookSHA256,sha(await fs.readFile(book)),'EPUB changed during run');
    report.pass=true;
    await fs.writeFile(path.join(out,'report.json'),JSON.stringify(report,null,2)+'\n');
    await fs.writeFile(path.join(out,'index.html'),gallery(report));
  } finally {await fs.rm(tmp,{recursive:true,force:true});}
}

function gallery(report) {
  const tabs = views.map(v=>`<input class="tab" type="radio" name="view" id="${v.key}"${v.key==='river'?' checked':''}>`).join('');
  const menu = views.map((v,i)=>`<label for="${v.key}">0${i+1} · ${v.label}</label>`).join('');
  const styles = views.map(v=>`
    #${v.key}:checked ~ .${v.key}{display:block}
    #${v.key}:checked ~ nav [for=${v.key}]{color:#103542;background:#ffd997}
    #${v.key}:focus-visible ~ nav [for=${v.key}]{outline:3px solid #f2764a}`).join('');
  const panels = views.map((v,i)=>{
    function marker(kind,x,y,width=0,height=0) {
      const size = width?`width:${100*width/v.width}%;height:${100*height/v.height}%`:'';
      return `<i class="${kind}" style="left:${100*x/v.width}%;top:${100*y/v.height}%;${size}"></i>`;
    }
    const cards = engines.map(name=>{
      const result = report.results[name], shot = result.views[i];
      const guides = shot.pages.map(p=>{
        const dx = p.destination.x;
        return (p.quoteBoxes||[]).map(b=>marker('quote',dx+b.x,b.y,b.width,b.height)).join('')+
          marker('dot',dx+p.point.x,p.point.y);
      }).join('');
      const values = shot.pages.map(p=>{
        const box = p.anchor||p.art;
        return `<li>第 ${p.spine} 页 · ${p.anchor?'锚点':'画布'} (${box.x}, ${box.y}) · 宽 ${box.width}</li>`;
      }).join('');
      return `<figure><figcaption>${name}<small>${result.version}</small></figcaption>
      <a class="sheet" href="${shot.image}"><img src="${shot.image}" alt="${name} · ${v.label}" width="${v.width}" height="${v.height}">${guides}</a>
      <ul>${values}</ul></figure>`;
    }).join('');
    return `<section class="${v.key}"><div class="caption"><p>${v.note}</p><small>${v.width} × ${v.height} · 1×</small></div>
      <div class="row">${cards}</div></section>`;
  }).join('');
  return `<!doctype html>
<html lang="zh-Hans"><meta charset="utf-8"><meta name="viewport" content="width=device-width, initial-scale=1">
<title>ReaderCore · The Long Way Home</title>
<style>
*{box-sizing:border-box}body{background:#f6f3eb;color:#103542;font:15px/1.6 system-ui,sans-serif;
font-variant-numeric:tabular-nums;max-width:1660px;margin:0 auto;padding:clamp(14px,3vw,44px)}
header,nav,footer,.caption,figcaption{display:flex;align-items:center;justify-content:space-between;flex-wrap:wrap;gap:8px}
header{border-bottom:1px solid #b2bdb7;padding-bottom:14px}header b{letter-spacing:.12em}
h1{font:normal clamp(36px,5vw,64px)/1.08 Georgia,serif;margin:28px 0 12px;letter-spacing:-.03em}
a{color:#184d55;text-underline-offset:4px}a+a{margin-left:16px}p{margin:8px 0}
.tab{position:absolute;clip-path:inset(50%);width:1px;height:1px}label{cursor:pointer}
nav{margin:22px 0 14px;justify-content:flex-start;gap:4px}nav label{padding:7px 16px;background:#123947;color:#fff7dd}
input[type=checkbox]{accent-color:#103542;margin-right:7px}input+label{margin-right:14px}
section,i{display:none}.caption{margin:10px 0 16px;padding:8px 0;border-top:1px solid #ccd4d0}
.row{display:grid;grid-template-columns:repeat(3,minmax(0,1fr));gap:clamp(10px,1.5vw,24px)}
figure{margin:0;width:100%}figcaption{font-weight:650;font-size:17px;margin-bottom:10px}
small,ul,footer{font-weight:400;color:#466268;font-size:13px}ul{list-style:none;padding:0;margin-top:12px}
.sheet{position:relative;display:block;background:white;box-shadow:0 2px 10px #153b4719}
img{display:block;width:100%;height:auto}i{position:absolute;pointer-events:none}
.quote{background:#ffbd482e;outline:1px solid #f9ac4f}
.dot{width:12px;height:12px;transform:translate(-50%,-50%);background:#d83b28;
border:2px solid white;border-radius:50%;box-shadow:0 0 0 1px #103542}
#show:checked ~ section i{display:block}#large:checked ~ section .row{grid-template-columns:1fr;max-width:960px;margin:auto}
#large:checked ~ .cover .row{max-width:480px}#large:checked ~ .night .row{max-width:800px}
footer{margin-top:24px;border-top:1px solid #b2bdb7;padding:14px 0}
@media(max-width:790px){.row{grid-template-columns:1fr}nav label{padding:5px 8px}body{font-size:14px}}
${styles}
</style>
<header><b>READERCORE &nbsp; / &nbsp; 固定版式</b><span><a href="${report.book}">下载样书</a><a href="report.json">测量数据</a></span></header>
<h1>The Long Way Home</h1>
<p>同一份 EPUB 的六页手记。三个引擎均保留作者视口，五处链接使用相同的点击坐标。点击图片查看原图。</p>
${tabs}<nav>${menu}</nav>
<input id="show" type="checkbox"><label for="show">标出选区与命中点</label>
<input id="large" type="checkbox"><label for="large">逐张放大</label>
${panels}
<footer><span>坐标以各页左上角为原点，单位为 CSS 像素。浏览器按给定的跨页组合展示原文。</span>
<span>EPUB · ${report.bookSHA256.slice(0,12)} &nbsp; / &nbsp; Playwright ${report.playwrightVersion}</span></footer></html>\n`;
}

main().catch(e=>{console.error(e);process.exitCode=1;});
