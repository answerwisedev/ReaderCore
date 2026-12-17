#!/usr/bin/env node
// Re-run the same self-contained XHTML and font against a native build and two browsers.
'use strict'
const fs = require('node:fs')
const path = require('node:path')
const { createHash } = require('node:crypto')
const { execFileSync } = require('node:child_process')
const { parseArgs } = require('node:util')
const { values, positionals } = parseArgs({
  allowPositionals: true, options: {
    exe: { type: 'string', default: 'build-reference/examples/reader-render' },
    font: { type: 'string', default: 'conformance/fonts/SourceSerif4-Regular.otf' },
    out: { type: 'string', default: 'build-reference/layout' },
    profile: { type: 'string', default: 'wide' },
    paragraph: { type: 'string' },
    selftest: { type: 'boolean' },
    help: { type: 'boolean' },
  },
})
if (values.help) {
  console.log('node conformance/layout/compare.cjs [--profile wide|narrow|large] [--paragraph greedy|optimized] [--exe path] [--font path] [--out dir] [case ...]')
  console.log('node conformance/layout/compare.cjs --selftest [--paragraph greedy|optimized] wide-results narrow-results')
  process.exit(0)
}
const { paragraph } = values
if (paragraph !== undefined && !['greedy','optimized'].includes(paragraph)) {
  console.error('Expected --paragraph greedy or --paragraph optimized')
  process.exit(2)
}
const { chromium, webkit } = require('playwright')
const { PNG } = require('pngjs')
const cases = ['float-left', 'float-right', 'float-both', 'float-clear', 'inline', 'caption', 'tidepool']
const selected = positionals.length ? positionals : cases
if (!values.selftest) {
  for (const name of selected) if (!cases.includes(name)) throw Error('Unknown case ' + name)
}
const out = path.resolve(values.out)
const font = fs.readFileSync(values.font)
const profile = values.profile
if (!['wide','narrow','large'].includes(profile)) throw Error('Unknown profile ' + profile)
const viewport = profile === 'narrow' ? {width:390, height:844} : {width:720, height:960}
const css = profile === 'wide' ? null : path.join(__dirname,profile+'.css')
const tolerance = {box: 1, baseline: 2, lineEdge: 2, wordEdge: 2, channel: 32}
const engines = { chromium, webkit }
const save = (file, data) => fs.writeFileSync(file, JSON.stringify(data, null, 2) + '\n')

function renderCore(input, stem) {
  const json = stem + '.core.json'
  execFileSync(values.exe, [input, ...(css ? ['--styles', css] : []), '--font', path.resolve(values.font), '--width', String(viewport.width),
    '--height', String(viewport.height), '--continuous', ...(paragraph ? ['--paragraph', paragraph] : []),
    '--output', stem + '.core.png', '--json', json],
    {stdio: 'inherit'})
  return JSON.parse(fs.readFileSync(json))
}

// Measure a word's baseline relative to its Range top using a separate, invisible
// sample at the same font size. Nothing is inserted into the lines under test.
function measureBrowser() {
  const doc = document
  const box = ({x, y, width, height}) => ({x, y, width, height})
  const anchors = [...doc.querySelectorAll('[id]')].map(el => {
    const r = el.getBoundingClientRect(), css = getComputedStyle(el)
    // Scene.anchors reports block content boxes, DOMRect includes padding and borders.
    const inset = side => parseFloat(css['padding' + side]) + parseFloat(css['border' + side + 'Width'])
    return {id: el.id, x:r.x + inset('Left'), y:r.y + inset('Top'),
      width:r.width - inset('Left') - inset('Right'), height:r.height - inset('Top') - inset('Bottom')}
  })
  const images = [...doc.images].map(img => ({src: img.getAttribute('src'), side:getComputedStyle(img).cssFloat, ...box(img.getBoundingClientRect())}))
  const offsets = new Map()
  function aboveBaseline(el) {
    const css = getComputedStyle(el)
    const key = [css.fontFamily, css.fontSize, css.lineHeight, css.fontWeight].join('|')
    if (!offsets.has(key)) {
      const span = () => doc.createElementNS(doc.documentElement.namespaceURI, 'span')
      const sample = span(), marker = span()
      sample.style.cssText = 'position:fixed;left:0;top:0;visibility:hidden;white-space:nowrap'
      for (const prop of ['fontFamily','fontSize','lineHeight','fontWeight']) sample.style[prop] = css[prop]
      marker.style.cssText = 'display:inline-block;width:0;height:0;vertical-align:baseline'
      sample.append('Hg', marker)
      doc.body.append(sample)
      const r = doc.createRange()
      r.selectNodeContents(sample.firstChild)
      offsets.set(key, marker.getBoundingClientRect().top - r.getBoundingClientRect().top)
      sample.remove()
    }
    return offsets.get(key)
  }
  const walker = doc.createTreeWalker(doc.body, NodeFilter.SHOW_TEXT)
  const text = [], containers = new Map()
  while (walker.nextNode()) {
    const node = walker.currentNode
    const parent = node.parentElement
    if (!containers.has(parent)) containers.set(parent,containers.size)
    const container = containers.get(parent), block = parent.closest('[id]')?.id
    for (const match of node.data.matchAll(/\S+/g)) {
      const range = doc.createRange()
      range.setStart(node,match.index)
      range.setEnd(node,match.index + match[0].length)
      const r = range.getBoundingClientRect()
      text.push({text:match[0], container, block, ...box(r), baseline:r.top + aboveBaseline(node.parentElement)})
    }
  }
  return {width:innerWidth, height:innerHeight, sceneWidth:doc.scrollingElement.scrollWidth,
    sceneHeight:doc.scrollingElement.scrollHeight, anchors, images, text}
}

async function renderBrowser(browser, input, stem) {
  const page = await browser.newPage({viewport, deviceScaleFactor:1})
  try {
    await page.goto(require('node:url').pathToFileURL(input).href)
    if (css) await page.addStyleTag({path:css})
    await page.addStyleTag({content:'@font-face{font-family:Field;font-weight:400;src:url(data:font/otf;base64,' +
      font.toString('base64') + ')}'})
    await page.evaluate(async () => {
      const faces = await document.fonts.load('19px Field')
      if (!faces.length || !getComputedStyle(document.body).fontFamily.includes('Field')) throw Error('Fixture font missing')
      await document.fonts.ready
      await Promise.all([...document.images].map(img => img.decode()))
    })
    const geometry = await page.evaluate(measureBrowser)
    save(stem + '.json', geometry)
    await page.screenshot({path:stem + '.png', fullPage:false})
    return geometry
  } finally {
    await page.close()
  }
}

// These English fixtures produce a single non-space text run per word.
// Compare each word in visual order as well as the line breaks and edges.
function lines(scene) {
  const rows = []
  const runs = scene.text.filter(run => /\S/.test(run.text)).sort((a,b) => a.baseline-b.baseline)
  for (const run of runs) {
    let line = rows.at(-1)
    if (!line || Math.abs(line.baseline - run.baseline) > 0.5) {
      line = {baseline:run.baseline, parts:[]}
      rows.push(line)
    }
    line.parts.push(run)
  }
  return rows.map(({baseline,parts}) => {
    parts.sort((a,b) => a.x-b.x)
    return {baseline, left:parts[0].x, right:Math.max(...parts.map(r=>r.x+r.width)),
      text:parts.map(r=>r.text).join(' '), parts}
  })
}

// Floats paint before inline images, even when the DOM lists the inline
// image first. Compare each resource by placement, preserving every duplicate.
function orderedImages(scene) {
  return [...scene.images].sort((a,b)=>a.src.localeCompare(b.src) || a.y-b.y || a.x-b.x)
}

const right = r => r.x + r.width
const bottom = r => r.y + r.height
const byPosition = (a,b) => a.y-b.y || a.x-b.x

// These fixtures contain horizontal English prose. Compare source order, never
// paint order or page-wide geometric order (captions sit alongside the text).
function checkFlow(scene, words, engine, failures) {
  const anchors = new Map(scene.anchors.map(r=>[r.id,r]))
  const images = [...scene.images].sort(byPosition)
  const fail = (key, details={}) => failures.push({engine,key,...details})
  for (const r of [...words,...images,...scene.anchors]) {
    const label = r.id || r.src || r.text
    if (![r.x,r.y,r.width,r.height].every(Number.isFinite) || r.width<=0 || r.height<=0)
      fail('empty or invalid box',{label})
    if (r.x<0 || r.y<0 || right(r)>scene.width || bottom(r)>scene.sceneHeight)
      fail('content outside scene',{label,x:r.x,y:r.y})
  }
  for (const [index,word] of words.entries()) {
    const prev = words[index-1]
    if (!Number.isFinite(word.baseline)) fail('invalid baseline',{index})
    // A DOM text container can reflow into any number of rows. Reading past a
    // line break moves down, reading along a line moves right.
    if (prev && prev.container===word.container && (prev.baseline>word.baseline ||
        (prev.baseline===word.baseline && right(prev)>word.x))) {
      fail('reading order or overlapping words',{index,previous:prev.text,word:word.text})
    }
    const block = anchors.get(word.block)
    if (block && (word.baseline<block.y || word.baseline>=bottom(block)))
      fail('word outside its block',{index,block:word.block,word:word.text})
    for (const im of images) {
      if (im.y<=word.baseline && word.baseline<bottom(im) && word.x<right(im) && right(word)>im.x)
        fail('text enters image',{index,word:word.text,src:im.src})
    }
  }
  for (const [i,im] of images.entries()) {
    if (images.slice(0,i).some(other=>bottom(other)>im.y && im.x<right(other) && right(im)>other.x))
      fail('overlapping images',{src:im.src})
  }
  // The text opposite a float must wrap on its free side. There is no
  // required line count, margin, or coordinate in this test.
  function wrap(block, obstacle, side) {
    if (!obstacle) return
    const row = words.filter(w=>w.block===block && w.baseline>=obstacle.y && w.baseline<bottom(obstacle))
    if (!row.length || row.some(w=>side==='left' ? w.x<right(obstacle) : right(w)>obstacle.x))
      fail('float did not leave room for adjacent text',{block,side})
    // Only require reclamation in passages long enough to reach that side.
    if ((block==='flow' || side==='left') && !words.some(w=>w.block===block && w.baseline>=bottom(obstacle)
        && (side==='left' ? w.x<right(obstacle) : right(w)>obstacle.x)))
      fail('text did not use space below float',{block,side})
  }
  const [first,second,third,fourth] = images
  for (const [block,im] of [['baseline',first],['middle',second],['text-bottom',third]]) {
    if (!anchors.has(block) || !im) continue
    const row = words.filter(w=>w.block===block && w.baseline>=im.y && w.baseline<=bottom(im))
    if (!row.some(w=>right(w)<=im.x) || !row.some(w=>w.x>=right(im)))
      fail('inline image outside surrounding text',{block})
  }
  if (anchors.has('flow') && !anchors.has('specimen')) {
    // Side comes from the fixture stylesheet, not a browser's measured X.
    for (const im of images) wrap('flow',im,im.side)
  }
  for (const [block,im] of [['clear-left',first],['clear-right',second],['clear-both',third],['clear-both',fourth]]) {
    const clear = anchors.get(block)
    if (clear && im && clear.y<bottom(im)) fail('paragraph did not clear image',{block})
  }
  for (const [id,caption,block,im] of [['specimen','caption','flow',first],['pool','pool-caption','inlet',second]]) {
    const figure = anchors.get(id), cap = anchors.get(caption)
    if (!figure || !cap || !im) continue
    if (cap.y<bottom(im) || bottom(cap)>bottom(figure) || cap.x<figure.x || right(cap)>right(figure))
      fail('caption outside figure or on image',{id})
    wrap(block,figure,'left')
  }
  if (anchors.has('shelter')) wrap('shelter',third,'right')
}

function compare(core, browser) {
  const failures = [], diagnostics = []
  const maxima = {box:0, baseline:0, lineEdge:0, wordEdge:0}
  function requireEqual(key,a,b) {
    if (a!==b) failures.push({key,core:a,browser:b})
  }
  function observe(key,a,b,metric) {
    const delta = Math.abs(a-b)
    if (metric && Number.isFinite(delta)) maxima[metric] = Math.max(maxima[metric], delta)
    if (metric ? !Number.isFinite(delta) || delta > tolerance[metric] : a !== b)
      diagnostics.push({key,core:a,browser:b,...(metric ? {delta} : {})})
  }
  for (const dim of ['width','height','sceneWidth','sceneHeight']) observe(dim,core[dim],browser[dim],'box')
  if (paragraph) {
    const requested = {layoutEngine:'flow',paragraphStrategy:paragraph,writingMode:'horizontal-tb',page:0}
    for (const [key,expected] of Object.entries(requested)) {
      if (core[key] !== expected) failures.push({engine:'core',key,expected,actual:core[key] ?? null})
    }
    for (const [i,stats] of (core.paragraphStats || []).entries()) {
      if (stats.fallback) diagnostics.push({key:'paragraph.'+i+'.fallback',core:stats.fallback})
    }
  }
  requireEqual('missingGlyphs',core.missingGlyphs,0)
  if (!(core.glyphs>0)) failures.push({key:'empty glyph stream'})
  if (core.warnings.length) failures.push({key:'native warnings',warnings:core.warnings})
  const actualImages = orderedImages(core), referenceImages = orderedImages(browser)
  for (const kind of ['anchors','images']) {
    requireEqual(kind+'.length',core[kind].length,browser[kind].length)
    const references = kind === 'anchors' ? browser.anchors : referenceImages
    for (const [i,ref] of references.entries()) {
      const anchor = kind === 'anchors'
      const value = anchor ? core.anchors.find(v=>v.id===ref.id) : actualImages[i]
      const key = anchor ? '#'+ref.id : 'image.'+i
      if (!value) { failures.push({key,missing:true}); continue }
      if (!anchor) requireEqual(key+'.src', value.src, ref.src)
      for (const dim of ['x','y','width','height']) observe(key+'.'+dim, value[dim],ref[dim],'box')
    }
  }
  const source = core.text.filter(t=>/\S/.test(t.text)).sort((a,b)=>a.node-b.node || a.begin-b.begin)
  if (source.some(t=>!Number.isInteger(t.node) || !Number.isInteger(t.begin) || !(t.end>t.begin)))
    failures.push({key:'invalid DOM source positions'})
  const expected = browser.text
  if (!source.length || !expected.length) failures.push({key:'missing text'})
  requireEqual('DOM words',source.length,expected.length)
  const mismatch = source.findIndex((word,i)=>word.text!==expected[i]?.text)
  if (mismatch>=0) failures.push({key:'DOM text or order',index:mismatch,
    core:source[mismatch].text,browser:expected[mismatch]?.text})
  // Carry only DOM membership and CSS float side over to the native scene.
  // Every position used for a flow check belongs to that scene itself.
  const images = [...core.images].sort(byPosition).map((im,i)=>{
    requireEqual('image order.'+i,im.src,browser.images[i]?.src)
    return {...im,side:browser.images[i]?.side}
  })
  const words = source.map((run,i)=>({...run,block:expected[i]?.block,container:expected[i]?.container}))
  checkFlow({...core,images},words,'core',failures)
  checkFlow(browser,expected,'browser',failures)

  const a = lines(core), b = lines(browser)
  observe('lines.length',a.length,b.length)
  for (let i=0;i<Math.min(a.length,b.length);++i) {
    for (const dim of ['text','baseline','left','right'])
      observe('line.'+(i+1)+'.'+dim, a[i][dim],b[i][dim], dim==='text'?null:dim==='baseline'?'baseline':'lineEdge')
    if (a[i].text !== b[i].text) continue
    observe('line.'+(i+1)+'.words', a[i].parts.length, b[i].parts.length)
    for (let j=0;j<Math.min(a[i].parts.length,b[i].parts.length);++j) {
      const actual = a[i].parts[j], ref = b[i].parts[j]
      const key = 'line.'+(i+1)+'.word.'+(j+1)
      observe(key+'.left',actual.x,ref.x,'wordEdge')
      observe(key+'.right',right(actual),right(ref),'wordEdge')
    }
  }
  return {maxima, failures, diagnostics, lines:b.length, coreLines:a.length, words:expected.length, coreWords:source.length}
}

function pixels(aPath, bPath, destination) {
  const a=PNG.sync.read(fs.readFileSync(aPath)), b=PNG.sync.read(fs.readFileSync(bPath))
  const width=Math.min(a.width,b.width), height=Math.min(a.height,b.height)
  const diff = new PNG({width,height})
  let changed=0
  for (let y=0;y<height;y++) for (let x=0;x<width;x++) {
    const i=(y*a.width+x)*4, j=(y*b.width+x)*4, k=(y*width+x)*4
    let delta=0
    for (let c=0;c<4;c++) delta=Math.max(delta,Math.abs(a.data[i+c]-b.data[j+c]))
    if (delta>tolerance.channel) ++changed
    diff.data[k]=delta; diff.data[k+1]=delta; diff.data[k+2]=delta; diff.data[k+3]=255
  }
  fs.writeFileSync(destination,PNG.sync.write(diff))
  return {core:[a.width,a.height], browser:[b.width,b.height], compared:width*height, changed,
    changedPercent:100*changed/(width*height)}
}

// Validate the rule itself using two real layouts. Only the negative controls
// edit a copy of a result. They never affect rendering or reference data.
function selftest(wide, narrow) {
  if (!wide || !narrow) throw Error('Supply both wide and narrow result directories')
  const load = (folder, key) => JSON.parse(fs.readFileSync(path.join(folder,key+'.json'),'utf8'))
  const assert = require('node:assert/strict')
  for (const engine of Object.keys(engines)) {
    const core = load(wide,'float-left.core')
    const ref = load(narrow,'float-left.'+engine)
    const valid = compare(core,ref)
    assert.deepEqual(valid.failures,[])
    assert.notEqual(valid.coreLines,valid.lines,'the reflow control needs different line counts')
    assert(valid.diagnostics.length,'geometry changes should remain visible')
    console.log(engine, 'accepted reflow',valid.coreLines,'→',valid.lines,'lines')
    const reject = (key,change) => {
      const altered = structuredClone(core)
      change(altered)
      assert(compare(altered,ref).failures.some(f=>f.key===key), 'undetected '+key)
      console.log(engine, 'rejected', key)
    }
    if (paragraph) {
      reject('layoutEngine', scene=>{ scene.layoutEngine='litehtml' })
      reject('paragraphStrategy', scene=>{ scene.paragraphStrategy=paragraph==='greedy'?'optimized':'greedy' })
    }
    reject('missingGlyphs', scene=>{ scene.missingGlyphs++ })
    reject('image.0.src', scene=>{ scene.images[0].src='wrong.svg' })
    reject('DOM text or order', scene=>{
      const words = scene.text.filter(t=>t.text.trim())
      const [a,b] = words
      const prev = a.text
      a.text = b.text
      b.text = prev
    })
    reject('text enters image', scene=>{
      const im = scene.images[0]
      const word = scene.text.find(t=>t.text.trim() && t.baseline>im.y && t.baseline<bottom(im))
      word.x = im.x
    })
  }
}

async function main() {
  if (values.selftest) return selftest(...positionals)
  fs.mkdirSync(out, {recursive:true})
  const report = {profile, viewport, tolerance,
    gate:'DOM text and reading order, resources, native glyphs and warnings, flow within each scene',
    diagnostics:'Coordinates, line breaks, PNG dimensions and pixel changes are informational only',
    fontFile:path.basename(values.font), fontSHA256:createHash('sha256').update(font).digest('hex'),
    versions:{}, comparisons:[]}
  if (paragraph) {
    report.layoutEngine = 'flow'
    report.paragraphStrategy = paragraph
    report.versions.core = 'Flow · ' + paragraph
    console.log('ReaderCore Flow',paragraph,'continuous layout, profile',profile)
  }
  const native = new Map()
  for (const name of selected) {
    const input = path.join(__dirname,name+'.xhtml'), stem = path.join(out,name)
    native.set(name, renderCore(input,stem))
  }
  for (const [engine,driver] of Object.entries(engines)) {
    const browser = await driver.launch({headless:true})
    try {
      report.versions[engine]=browser.version()
      for (const name of selected) {
        const stem = path.join(out,name)
        const ref = await renderBrowser(browser, path.join(__dirname,name+'.xhtml'),stem+'.'+engine)
        const result = compare(native.get(name),ref)
        const diff = pixels(stem+'.core.png',stem+'.'+engine+'.png',stem+'.'+engine+'.diff.png')
        if (diff.core[0] !== diff.browser[0] || diff.core[1] !== diff.browser[1])
          result.diagnostics.push({key:'pngSize', core:diff.core, browser:diff.browser})
        report.comparisons.push({name,engine,...result,pixels:diff})
        const max = Object.entries(result.maxima).map(([k,v])=>k+'='+v.toFixed(2)).join(' ')
        console.log(engine, name, 'failures='+result.failures.length, 'diagnostics='+result.diagnostics.length, max, 'pixelChange='+diff.changedPercent.toFixed(2)+'%')
      }
    } finally {
      await browser.close()
    }
  }
  save(path.join(out,'report.json'), report)
  const viewer = fs.readFileSync(path.join(__dirname,'viewer.html'),'utf8')
  const embedded = JSON.stringify(report).replace(/</g,'\\u003c')
  fs.writeFileSync(path.join(out,'index.html'),viewer.replace('__REPORT__',()=>embedded))
  if (report.comparisons.some(row=>row.failures.length)) process.exitCode=1
}
main().catch(err=>{console.error(err);process.exitCode=2})
