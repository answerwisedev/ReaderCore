#!/usr/bin/env node
// Independent, continuous table checks. Page fragmentation belongs to check.py.
'use strict'
const fs = require('node:fs')
const path = require('node:path')
const { execFileSync } = require('node:child_process')
const { createHash } = require('node:crypto')
const { pathToFileURL } = require('node:url')
const { parseArgs, isDeepStrictEqual } = require('node:util')
const { values } = parseArgs({options:{
  exe:{type:'string',default:'build-reference/examples/reader-render'},
  out:{type:'string',default:'build-reference/table-browsers'},
  help:{type:'boolean'},
}})
if (values.help) {
  console.log('node conformance/tables/compare.cjs [--exe path] [--out directory]')
  process.exit(0)
}
const { chromium, webkit } = require('playwright')
const { PNG } = require('pngjs')
const out = path.resolve(values.out)
const fontPath = path.resolve(__dirname,'../fonts/SourceSerif4-Regular.otf')
const font = fs.readFileSync(fontPath)
const engines = {chromium, webkit}
const modes = ['greedy','optimized']
const sources = {watch:path.join(__dirname,'watch.xhtml'), table:path.resolve(__dirname,'../publication/table.xhtml')}
const profiles = [[360,420],[480,560],[720,640]]
const right = b => b.x + b.width
const bottom = b => b.y + b.height
const save = (name,data) => fs.writeFileSync(name,JSON.stringify(data,null,2)+'\n')
const digest = bytes => createHash('sha256').update(bytes).digest('hex')

// Daily log has no id on its cells. Add observation points to the copy only.
// Use the same input for all three engines and check the native result against
// the unmodified source, including glyphs, page geometry and the entire raster.
function fixtures() {
  const dir = path.join(out,'inputs')
  fs.mkdirSync(path.join(dir,'assets'),{recursive:true})
  fs.copyFileSync(path.join(__dirname,'assets/buoy.svg'),path.join(dir,'assets/buoy.svg'))
  const inputs = {}
  for (const [name,file] of Object.entries(sources)) {
    let source = fs.readFileSync(file,'utf8')
    let next = 0
    if (name === 'table')
      source = source.replace(/<(tr|td|th)>/g,(_,tag)=>'<'+tag+' id="probe-'+(++next)+'">')
    inputs[name] = path.join(dir,name+'.xhtml')
    fs.writeFileSync(inputs[name],source)
  }
  return inputs
}

function native(input,stem,mode,width,height,controls) {
  const draw = h => {
    execFileSync(values.exe,[input,'--font',fontPath,'--width',String(width),'--height',String(h),
      '--continuous','--paragraph',mode,'--output',stem+'.png','--json',stem+'.json'],
      {timeout:30000})
    return JSON.parse(fs.readFileSync(stem+'.json'))
  }
  // --continuous rasterizes one viewport. Expand it to the measured chapter
  // so comparisons and the gallery include the end of the long observation.
  const probe = draw(height)
  if (probe.sceneHeight <= height) return probe
  const full = draw(Math.ceil(probe.sceneHeight))
  controls.push({capture:path.relative(out,stem),probeHeight:height,fullHeight:full.height,
    changedFields:['text','anchors','images'].filter(k=>!isDeepStrictEqual(probe[k],full[k]))})
  return full
}

// The two fixtures have exactly one plain text node per cell or prose block.
// Record membership in logical DOM order independently of paint or x/y order.
function measure() {
  const box = ({x,y,width,height}) => ({x,y,width,height})
  const table = document.querySelector('table')
  const grid = [...table.rows].map(row=>({id:row.id,cells:[...row.cells].map(c=>({
    id:c.id,cols:c.colSpan,rows:c.rowSpan,
  }))}))
  const anchors = [...document.querySelectorAll('[id]')].map(el=>{
    const r = box(el.getBoundingClientRect())
    if (el === document.body) {
      // Flow records the body's content box, and table/cell border boxes.
      const css = getComputedStyle(el)
      r.x += parseFloat(css.paddingLeft)
      r.y += parseFloat(css.paddingTop)
      r.width -= parseFloat(css.paddingLeft)+parseFloat(css.paddingRight)
      r.height -= parseFloat(css.paddingTop)+parseFloat(css.paddingBottom)
    }
    return {id:el.id,...r}
  })
  const images = [...document.images].map(img=>({src:img.getAttribute('src'),...box(img.getBoundingClientRect())}))
  const walker = document.createTreeWalker(document.body,NodeFilter.SHOW_TEXT)
  const blocks = []
  while (walker.nextNode()) {
    const node = walker.currentNode
    if (!/\S/.test(node.data)) continue
    const parent = node.parentElement
    const css = getComputedStyle(parent)
    if (!parent.id || !css.fontFamily.includes('LedgerSerif') || css.fontWeight!=='400')
      throw Error('Uninstrumented source or unexpected font in '+parent.outerHTML.slice(0,80))
    const parts = []
    for (const match of node.data.matchAll(/\S+/g)) {
      const range = document.createRange()
      range.setStart(node,match.index)
      range.setEnd(node,match.index + match[0].length)
      const rects = [...range.getClientRects()].map(box)
      if (!rects.length) throw Error('Missing word in '+parent.id)
      parts.push(...rects)
    }
    blocks.push({id:parent.id,text:node.data,parts})
  }
  return {width:innerWidth,sceneWidth:document.scrollingElement.scrollWidth,
    sceneHeight:document.scrollingElement.scrollHeight,grid,table:table.id,anchors,images,blocks}
}

async function browserPage(engine,input,stem,width,height) {
  const page = await engine.newPage({viewport:{width,height},deviceScaleFactor:1})
  try {
    await page.goto(pathToFileURL(input).href)
    await page.addStyleTag({content:'@font-face{font-family:LedgerSerif;font-weight:400;src:url(data:font/otf;base64,'+
      font.toString('base64')+')}body,body *{font-family:LedgerSerif!important}'})
    await page.evaluate(async()=>{
      const faces = await document.fonts.load('16px LedgerSerif')
      if (!faces.length || faces.some(face=>face.status!=='loaded')) throw Error('Ledger font did not load')
      await document.fonts.ready
      await Promise.all([...document.images].map(img=>img.decode()))
    })
    const result = await page.evaluate(measure)
    save(stem+'.json',result)
    await page.screenshot({path:stem+'.png',fullPage:true})
    return result
  } finally { await page.close() }
}

function nativeBlocks(core,ref,check) {
  const nodes = new Map()
  for (const t of core.text) {
    check(Number.isInteger(t.node) && t.node>0,'unexpected generated text '+t.text)
    if (!nodes.has(t.node)) nodes.set(t.node,[])
    nodes.get(t.node).push(t)
  }
  const groups = [...nodes].sort(([a],[b])=>a-b)
  check(groups.length===ref.blocks.length,'DOM text node count')
  return ref.blocks.map(({id,text},i)=>{
    const parts = []
    const bytes = Buffer.from(text)
    let offset = 0
    for (const t of groups[i]?.[1] || []) {
      const {begin,end} = t
      check(Number.isInteger(begin) && Number.isInteger(end) && begin>=offset && end>begin &&
        end<=bytes.length && !/\S/.test(bytes.toString('utf8',offset,begin)) &&
        bytes.toString('utf8',begin,end)===t.text,'DOM source or order #'+id+' byte '+begin)
      offset = end
      if (/\S/.test(t.text)) parts.push(t)
    }
    check(!/\S/.test(bytes.toString('utf8',offset)),'incomplete DOM source #'+id)
    return {id,text,parts}
  })
}

function geometry(scene,ref,check) {
  const map = new Map(scene.anchors.map(b=>[b.id,b]))
  const {grid} = ref
  // At DPR 1 a browser can round independent tracks to fractional layout
  // units. Check visible overflow within half a device pixel. Keep raw values
  // for diagnostics. Native coordinates need only float roundoff.
  const eps = scene.grid ? 0.5 : 0.001
  const cells = new Set(grid.flatMap(r=>r.cells.map(c=>c.id)))
  const within = (a,b) => a.x>=b.x-eps && right(a)<=right(b)+eps && a.y>=b.y-eps && bottom(a)<=bottom(b)+eps
  const frame = {x:0,y:0,width:scene.width,height:scene.sceneHeight}
  check(scene.sceneWidth<=scene.width+eps,'document horizontal overflow')
  check(map.size===ref.anchors.length && map.size===scene.anchors.length,'missing or duplicate anchor')
  for (const {id} of ref.anchors) {
    const box = map.get(id)
    check(box && box.width>0 && box.height>0 && within(box,frame),'missing or out-of-bounds #'+id)
  }
  const table = map.get(ref.table)
  const columns = grid[0].cells.map(c=>map.get(c.id))
  const rows = grid.map(row=>map.get(row.id))
  if (!table || !columns.every(Boolean) || !rows.every(Boolean)) return null
  const same = (a,b) => Math.abs(a-b)<=eps
  // Check both grids against *their own* track edges, never browser numbers.
  const edges = columns.map(c=>c.x).concat(right(table))
  const occupied = Array(columns.length).fill(0)
  for (const [i,row] of grid.entries()) {
    const r = rows[i]
    check(same(r.x,table.x) && same(right(r),right(table)) &&
      same(r.y,i ? bottom(rows[i-1]) : table.y),'row gap or overlap #'+row.id)
    let track = 0
    for (const {id,cols,rows:span} of row.cells) {
      while (occupied[track]>i) track++
      const box = map.get(id)
      const last = rows[i+span-1]
      check(box && last && same(box.x,edges[track]) && same(right(box),edges[track+cols]) &&
        same(box.y,r.y) && same(bottom(box),bottom(last)),'cell or span outside tracks #'+id)
      for (let k=0;k<cols;k++,track++) {
        check(occupied[track]<=i,'overlapping cells #'+id)
        occupied[track] = i+span
      }
    }
    check(occupied.every(n=>n>i),'incomplete row #'+row.id)
  }
  check(same(bottom(rows.at(-1)),bottom(table)),'incorrect table end')
  check(scene.images.length===ref.images.length,'image count')
  for (const [i,img] of scene.images.entries()) {
    check(img.src===ref.images[i]?.src && img.width>0 && img.height>0 &&
      within(img,frame) && bottom(img)<=table.y+eps,'missing or misplaced image')
  }
  const lines = {}
  for (const {id,parts} of scene.blocks) {
    const parent = map.get(id)
    check(parent && parts.length,'missing text #'+id)
    if (!parent) continue
    let previous
    lines[id] = 0
    for (const b of parts) {
      // A DOM Range includes the font's full metrics, which can be taller
      // than the CSS line box. In prose check line membership at its centre.
      // For table cells and native runs require the complete rectangle.
      const extent = scene.grid && !cells.has(id) ? {...b,y:b.y+b.height/2,height:0} : b
      check(b.width>0 && b.height>0 && within(extent,parent),'text outside #'+id)
      if (!previous || !same(previous.y,b.y)) {
        check(!previous || b.y>previous.y,'reversed line order #'+id)
        lines[id]++
      } else check(b.x>=previous.x,'reversed reading order #'+id)
      previous=b
      for (const img of scene.images)
        check(right(b)<=img.x+eps || b.x>=right(img)-eps || bottom(b)<=img.y+eps ||
          b.y>=bottom(img)-eps,'text overlaps image #'+id)
    }
  }
  if (map.has('opening') && map.has('close'))
    check(bottom(map.get('opening'))<=table.y+eps && bottom(table)<=map.get('close').y+eps,
      'table overlaps prose')
  return {table,columns:columns.map(b=>b.width),lines,rows:rows.length}
}

// Compare the complete union, compositing transparent pixels and unoccupied
// rows over white. The threshold is descriptive and has no pass/fail effect.
function pixels(a,b) {
  const [left,right] = [a,b].map(stem=>PNG.sync.read(fs.readFileSync(stem+'.png')))
  const width = Math.max(left.width,right.width)
  const height = Math.max(left.height,right.height)
  const channel = (im,x,y,k) => {
    if (x>=im.width || y>=im.height) return 255
    const i = (y*im.width+x)*4
    return 255-Math.round((255-im.data[i+k])*im.data[i+3]/255)
  }
  let changed=0, visible=0, total=0
  for (let y=0;y<height;y++) for (let x=0;x<width;x++) {
    let peak = 0
    for (let k=0;k<3;k++) {
      const delta = Math.abs(channel(left,x,y,k)-channel(right,x,y,k))
      peak = Math.max(peak,delta)
      total += delta
    }
    if (peak) changed++
    if (peak>32) visible++
  }
  return {width,height,changed,over32:visible,ratio:visible/(width*height),meanAbsoluteRGB:total/(width*height*3)}
}

function compare(name,width,mode,engine,core,ref,folder) {
  const failures = new Set()
  const check = (ok,msg) => { if (!ok) failures.add(msg) }
  check(core.layoutEngine==='flow' && core.paragraphStrategy===mode &&
    core.page===0 && core.writingMode==='horizontal-tb','unexpected native mode')
  check(core.glyphs>0 && core.missingGlyphs===0 &&
    core.text.every(c=>c.runs.length && c.runs.every(r=>r.face==='font:0')),'missing glyphs or unexpected face')
  check(!core.warnings.length,'native warnings '+core.warnings.join(', '))
  check(core.width===width && ref.width===width,'viewport mismatch')
  const spans = ref.grid.flatMap(r=>r.cells).filter(c=>c.cols>1 || c.rows>1)
  check(ref.grid.length===(name==='watch'?11:19) && ref.grid[0].cells.length===3 &&
    spans.length===(name==='watch'?3:0),'wrong table fixture')
  const native = {...core,blocks:nativeBlocks(core,ref,check)}
  const stats = (s,label) => geometry(s,ref,(ok,msg)=>check(ok,label+' '+msg))
  const flow = stats(native,'Flow'), browser = stats(ref,engine)
  const boxDeltas = {}
  for (const other of [...ref.anchors,...ref.images]) {
    const own = other.id ? core.anchors.find(a=>a.id===other.id) : core.images.find(i=>i.src===other.src)
    if (!own) continue
    boxDeltas[other.id || other.src] = Object.fromEntries(
      ['x','y','width','height'].map(k=>[k,own[k]-other[k]]))
  }
  const lineDeltas = {}
  if (flow && browser)
    for (const [id,n] of Object.entries(flow.lines)) lineDeltas[id] = n-browser.lines[id]
  return {name,width,mode,engine,failures:[...failures],flow,browser,boxDeltas,lineDeltas,
    pixels:pixels(path.join(folder,mode),path.join(folder,engine))}
}

// Exercise the observation code against independent defects in temporary
// scene copies. The screenshots and source documents remain unchanged.
function verifyDetection(scene, ref) {
  const rejected = []
  function reject(reason, change) {
    const test = structuredClone(scene)
    const errors = []
    const check = (ok, msg) => { if (!ok) errors.push(msg) }
    change(test)
    geometry({...test, blocks:nativeBlocks(test,ref,check)},ref,check)
    if (!errors.some(msg=>msg.startsWith(reason))) throw Error('Missed test defect: '+reason)
    rejected.push(reason)
  }
  const box = (s,id)=>s.anchors.find(a=>a.id===id)
  reject('DOM source or order', s=>{ s.text[0].text += 'x' })
  reject('incomplete DOM source', s=>{ s.text.pop() })
  reject('missing or duplicate anchor', s=>{ s.anchors.push(s.anchors[0]) })
  reject('row gap or overlap', s=>{ box(s,'one').y += box(s,'one').height })
  reject('cell or span outside tracks #twice', s=>{ box(s,'twice').height /= 2 })
  reject('cell or span outside tracks #dawn-label', s=>{ box(s,'dawn-label').width /= 2 })
  reject('text outside', s=>{ s.text[0].x += s.width })
  reject('image count', s=>{ s.images = [] })
  reject('document horizontal overflow', s=>{ s.sceneWidth *= 2 })
  return rejected
}

async function run() {
  const inputs = fixtures()
  const report = {
    schema:1, font:path.basename(fontPath),fontSHA256:digest(font),
    playwright:require('playwright/package.json').version,browsers:{},controls:[],comparisons:[],
  }
  const browsers = {}
  try {
    for (const [id,engine] of Object.entries(engines)) {
      browsers[id] = await engine.launch()
      report.browsers[id] = browsers[id].version()
    }
    for (const [name,input] of Object.entries(inputs)) for (const [width,height] of profiles) {
      const folder = path.join(out,name+'-'+width)
      fs.mkdirSync(folder,{recursive:true})
      const refs = {}
      for (const [id,engine] of Object.entries(browsers))
        refs[id] = await browserPage(engine,input,path.join(folder,id),width,height)
      for (const mode of modes) {
        const stem = path.join(folder,mode)
        const scene = native(input,stem,mode,width,height,report.controls)
        if (name==='watch' && !report.rejected)
          report.rejected = verifyDetection(scene, refs.chromium)
        if (name==='table') {
          const other = native(sources.table,stem+'-original',mode,width,height,report.controls)
          report.controls.push({instrumented:path.relative(out,stem),
            changedFields:['text','pages','images'].filter(k=>!isDeepStrictEqual(scene[k],other[k])),
            pixels:pixels(stem,stem+'-original')})
        }
        for (const [id,ref] of Object.entries(refs)) {
          const pair = compare(name,width,mode,id,scene,ref,folder)
          report.comparisons.push(pair)
          console.log([name,width,mode,id,pair.failures.length?'FAIL':'PASS',...pair.failures.slice(0,3)].join(' '))
        }
      }
    }
  } finally { await Promise.all(Object.values(browsers).map(browser=>browser.close())) }
  report.total = report.comparisons.length
  report.failed = report.comparisons.filter(c=>c.failures.length).length
  save(path.join(out,'report.json'),report)
  gallery(report)
  console.log((report.total-report.failed)+'/'+report.total+' paired table checks passed. '+path.join(out,'index.html'))
  if (report.failed || report.controls.some(c=>c.changedFields.length || c.pixels?.changed))
    process.exitCode = 1
}

// Embed only the selector data and summary. No fetch, server or external fonts
// are needed to inspect a downloaded report under file://.
function gallery(report) {
  const html = `<!DOCTYPE html>
<html lang="zh"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>雾中钟声 · 连续排版对照</title>
<style>
*{box-sizing:border-box}body{margin:0;color:#193b36;background:#f4f2eb;font:15px/1.55 system-ui,sans-serif}
main{max-width:1480px;margin:auto;padding:0 4vw 48px}header,.controls,.metrics,figcaption{display:flex;align-items:center;gap:16px;flex-wrap:wrap}
header{padding:28px 0 20px;justify-content:space-between}h1{font:600 clamp(24px,3vw,38px)/1.4 Georgia,serif;margin:6px 0}
small{letter-spacing:.14em;font-size:11px;color:#984a29;font-weight:bold}a{color:#18544e;text-underline-offset:4px}
.controls{background:#164b45;padding:14px 18px;border-radius:10px;color:white}
label{display:flex;align-items:center;gap:9px}select{font:inherit;background:white;color:#163b36;padding:6px;border:0;border-radius:4px}
#result{margin-left:auto;font-weight:bold}.metrics{font-variant-numeric:tabular-nums;gap:1px;background:#cdd9d3;margin:18px 0;border:1px solid #cdd9d3}
.metrics div{min-width:180px;background:#fffefa;flex:1;padding:12px 18px}.metrics strong{display:block;font-size:18px}
p{max-width:85ch}#failures{color:#923b1c}#grid{display:grid;grid-template-columns:1fr 1fr;gap:16px}
figure{margin:0;min-width:0}figcaption{justify-content:space-between;padding:10px 0}img{max-width:100%;display:block;margin:auto;background:white;box-shadow:0 2px 8px #183c3214}
details{margin:15px 0}summary{cursor:pointer}table{width:100%;border-collapse:collapse;font-variant-numeric:tabular-nums;background:white}
th,td{text-align:right;padding:5px 10px;border-bottom:1px solid #d6e2de}th:first-child,td:first-child{text-align:left}
.scroll{overflow:auto}footer{padding-top:20px}code{overflow-wrap:anywhere}
@media(max-width:680px){.controls{gap:8px;padding:12px}label{font-size:13px}.metrics div{min-width:140px;padding:8px}.metrics strong{font-size:15px}figcaption{display:grid;font-size:12px;gap:4px}#grid{gap:8px}}
</style></head><body><main>
<header><div><small>NORTH BANK　/　FIELD RECORDS</small><h1>雾中钟声 · 表格排版对照</h1>Source Serif 4 Regular　·　连续阅读</div><a href="report.json">完整报告 ↗</a></header>
<div class="controls"><label>章节<select id="name"><option value="watch">雾中钟声</option><option value="table">每日记录</option></select></label>
<label>宽度<select id="width"><option>360</option><option selected>480</option><option>720</option></select></label>
<label>段落<select id="mode"><option value="greedy">逐行</option><option value="optimized">整段优化</option></select></label>
<label>浏览器<select id="engine"><option value="chromium">Chromium</option><option value="webkit">WebKit</option></select></label>
<strong id="result"></strong></div>
<div class="metrics"><div>检查通过<strong id="total"></strong></div><div>表格高度（px）<strong id="heights"></strong></div>
<div>行数不同的文本块<strong id="lines"></strong></div><div>像素差异占比<strong id="ratio"></strong></div></div>
<p>每项先列 Flow，再列浏览器。检查原文与阅读顺序、行列关系、跨行跨列和内容越界。尺寸与换行差异只供诊断。像素差异按完整截图合并范围计算，任一 RGB 通道相差超过 32 即计入。</p>
<div id="failures"></div>
<details><summary>展开几何与行数差异</summary><div class="scroll"><table><thead><tr><th>元素</th><th>Δ x</th><th>Δ y</th><th>Δ 宽</th><th>Δ 高</th><th>行数</th></tr></thead><tbody id="deltas"></tbody></table></div></details>
<div id="grid"><figure><figcaption><strong id="left"></strong><a id="nativeData">原始数据</a></figcaption><a id="nativeLink"><img id="native" alt="Flow 连续书页"></a></figure>
<figure><figcaption><strong id="right"></strong><a id="webData">原始数据</a></figcaption><a id="webLink"><img id="web" alt="浏览器连续书页"></a></figure></div>
<footer>点击书页查看原图　·　<a id="source">对照 XHTML</a></footer></main>
<script>
const report = ` + JSON.stringify(report).replace(/</g,'\\u003c') + `
const el = id=>document.getElementById(id)
const keys = ['name','width','mode','engine']
const fmt = n=>Number(n.toFixed(2))
el('total').textContent=(report.total-report.failed)+' / '+report.total
function show() {
  const v=report.comparisons.find(c=>keys.every(k=>String(c[k])===el(k).value))
  const prefix=v.name+'-'+v.width+'/'
  el('result').textContent=v.failures.length?'未通过':'通过'
  el('failures').textContent=v.failures.join(' · ')
  el('heights').textContent=v.flow&&v.browser?fmt(v.flow.table.height)+' / '+fmt(v.browser.table.height):'—'
  el('lines').textContent=Object.values(v.lineDeltas).filter(Boolean).length+' 项'
  el('ratio').textContent=(100*v.pixels.ratio).toFixed(2)+'％'
  el('deltas').replaceChildren()
  for(const [id,box] of Object.entries(v.boxDeltas)){
    const tr=el('deltas').insertRow()
    const counts=v.flow?.lines[id]?v.flow.lines[id]+' / '+v.browser?.lines[id]:'—'
    for(const value of [id,...Object.values(box).map(fmt),counts]) tr.insertCell().textContent=value
  }
  el('left').textContent='Flow · '+v.mode
  el('right').textContent=el('engine').selectedOptions[0].text+' '+report.browsers[v.engine]
  for(const [id,key] of [['native',v.mode],['web',v.engine]]){
    el(id).src=el(id+'Link').href=prefix+key+'.png'
    el(id+'Data').href=prefix+key+'.json'
  }
  el('source').href='inputs/'+v.name+'.xhtml'
}
keys.forEach(k=>el(k).onchange=show)
show()
</script></body></html>`
  fs.writeFileSync(path.join(out,'index.html'),html)
  fs.mkdirSync(path.join(out,'gallery'),{recursive:true})
  fs.writeFileSync(path.join(out,'gallery','index.html'),html.replace('<head>','<head><base href="../">'))
}
run().catch(error=>{console.error(error);process.exitCode=1})
