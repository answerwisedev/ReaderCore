// Compare the offline viewer with reader-render reports, without a system voice.
const assert = require('node:assert/strict');
const {readFileSync} = require('node:fs');
const {join} = require('node:path');
const {pathToFileURL} = require('node:url');
const {chromium, webkit} = require('playwright');

const dir = process.argv[2];
assert(dir, 'Usage: node check_gallery.cjs GALLERY_DIRECTORY');
const url = pathToFileURL(join(dir, 'index.html')).href;
const json = file => JSON.parse(readFileSync(join(dir, file), 'utf8'));
const summary = json('report.json');

// Derive page locations and hit areas from the original CLI data, independently
// of the subset that the gallery has embedded in its HTML.
function profile(p) {
  const reports = p.pages.map(item => json(item.report.path));
  const {nodes, speech} = reports[0].readingOrder;
  function ancestor(id, role) {
    for (let n = nodes[id - 1]; n; n = nodes[n.parent - 1]) if (n.role === role) return true;
    return false;
  }
  const steps = speech.map(({node, text, ranges}) => ({
    node, text, ranges, lang: nodes[node - 1].language,
    picture: ancestor(node, 'image'), ruby: ancestor(node, 'ruby-text'), note: ancestor(node, 'note')
  }));
  assert.equal(steps.length, 20);
  const ordinary = json(p.defaultReport.path).readingOrder.speech.map(s => s.node);
  assert.deepEqual(steps.filter(s => !s.note && !s.ruby).map(s => s.node), ordinary);
  const pages = reports.map((scene, i) => {
    assert.equal(scene.page, i + 1);
    assert.deepEqual(scene.readingOrder.speech.map(s => s.node), steps.map(s => s.node));
    return {src: p.pages[i].image.path, boxes: scene.readingOrder.speech.map(s => s.highlights)};
  });
  return {strategy: p.strategy, width: p.width, height: p.height, font: p.fontSize, steps, pages};
}

const profiles = summary.profiles.map(profile);
for (const strategy of ['greedy', 'optimized']) for (const width of [360, 640]) for (const font of [18, 26])
  assert(profiles.some(p => p.strategy === strategy && p.width === width && p.font === font));
const initial = profiles.find(p => p.strategy === 'greedy' && p.width === 360 && p.font === 18);

function mockSpeech(available) {
  const synth = new EventTarget();
  const voice = (name, lang, localService) => ({name, lang, localService});
  synth.voices = [voice('Remote US', 'en-US', false), voice('Local UK', 'en-GB', true),
                  voice('Local US', 'en-US', true), voice('Local French', 'fr-CA', true),
                  voice('Remote Spanish', 'es-ES', false)];
  synth.getVoices = () => synth.voices;
  synth.log = [];
  synth.speak = function (utterance) {
    this.last = utterance;
    this.log.push([utterance.voice.name, utterance.lang, utterance.text]);
  };
  synth.cancel = () => synth.log.push('stop');
  class Utterance { constructor(text) { this.text = text; } }
  Object.defineProperty(window, 'speechSynthesis', {value: available ? synth : undefined});
  Object.defineProperty(window, 'SpeechSynthesisUtterance', {value: available ? Utterance : undefined});
}

async function load(browser, errors, available) {
  const page = await browser.newPage({viewport: {width: 1220, height: 860}});
  page.setDefaultTimeout(5000);
  page.on('pageerror', e => errors.push(e.message));
  page.on('console', m => { if (m.type() === 'error') errors.push(m.text()); });
  page.on('request', r => { if (!r.url().startsWith('file:')) errors.push(r.url()); });
  await page.route(/^(?!file:)/, r => r.abort());
  await page.routeWebSocket(/.*/, ws => { errors.push(ws.url()); ws.close(); });
  await page.addInitScript(mockSpeech, available);
  await page.goto(url);
  assert.equal(await page.getAttribute('#download', 'href'), summary.book);
  return page;
}

async function controls(page) {
  const steps = initial.steps;
  const current = async () => Number(await page.getAttribute('#lines [aria-current="step"]', 'data-node'));
  const ids = () => page.locator('#lines button').evaluateAll(lines => lines.map(b => +b.dataset.node));
  for (const [notes, ruby] of [[false, false], [true, false], [false, true], [true, true]]) {
    await page.setChecked('#note', notes);
    await page.setChecked('#ruby', ruby);
    assert.deepEqual(await ids(), steps.filter(s => (notes || !s.note) && (ruby || !s.ruby)).map(s => s.node));
  }
  // Real pointer and keyboard events exercise scaled hit areas and focus.
  const picture = steps.findIndex(s => s.picture);
  await page.locator('#boxes .rect').first().click();
  assert.equal(await current(), steps[0].node);
  await page.locator('#boxes .picture').click();
  assert.equal(await current(), steps[picture].node);
  await page.keyboard.press('ArrowDown');
  assert.equal(await current(), steps[picture + 1].node);
  await page.keyboard.press('ArrowUp');
  assert.equal(await current(), steps[picture].node);
  await page.keyboard.press('ArrowRight');
  assert.equal(await page.getAttribute('#image', 'src'), initial.pages[1].src);
  await page.keyboard.press('ArrowLeft');
  assert.equal(await page.getAttribute('#image', 'src'), initial.pages[0].src);
}

async function voices(page) {
  const language = lang => initial.steps.find(s => s.lang.toLowerCase().startsWith(lang));
  const english = language('en'), french = language('fr'), spanish = language('es');
  const choose = step => page.click('#lines [data-node="' + step.node + '"]');
  await choose(english);
  await page.click('#voice');
  await page.click('#next');
  assert.deepEqual(await page.evaluate(() => speechSynthesis.log),
                   [['Local US', english.lang, english.text], 'stop'], 'changing step must stop speech');
  await choose(french);
  await page.click('#voice');
  await page.click('#voice');
  await choose(spanish);
  assert(await page.isDisabled('#voice'), 'a remote voice must never be used');
  assert.deepEqual(await page.evaluate(() => speechSynthesis.log), [
    ['Local US', english.lang, english.text], 'stop', ['Local French', french.lang, french.text], 'stop'
  ]);
  await page.evaluate(() => {
    speechSynthesis.voices.push({name: 'Local Spanish', lang: 'es-ES', localService: true});
    speechSynthesis.dispatchEvent(new Event('voiceschanged'));
  });
  await page.click('#voice');
  assert.deepEqual(await page.evaluate(() => speechSynthesis.log.at(-1)), ['Local Spanish', spanish.lang, spanish.text]);
  await page.evaluate(() => speechSynthesis.last.onend());
  assert.equal(await page.textContent('#voice'), '朗读本段');
  await page.click('#voice');
  await page.evaluate(() => {
    speechSynthesis.voices = speechSynthesis.voices.filter(v => v.lang !== 'es-ES' || !v.localService);
    speechSynthesis.dispatchEvent(new Event('voiceschanged'));
  });
  assert(await page.isEnabled('#voice'), 'the stop control must remain available during playback');
  await page.click('#voice');
  assert.equal(await page.evaluate(() => speechSynthesis.log.at(-1)), 'stop');
  assert(await page.isDisabled('#voice'));
}

// Run the exhaustive pass in the browser so hundreds of selections can be
// checked without relying on timers or scrolling every button into view.
async function compare(p) {
  const get = id => document.getElementById(id);
  const buttons = [...get('lines').children];
  function check(value, reason) {
    if (!value) throw Error([innerWidth, p.strategy, p.width, p.font, reason].join(' / '));
  }
  async function selection(i, page) {
    const step = p.steps[i], sheet = p.pages[page];
    const verify = (value, reason) => check(value, 'step ' + (i + 1) + ', page ' + (page + 1) + ', ' + reason);
    const image = get('image');
    await image.decode();
    verify(image.getAttribute('src') === sheet.src && image.naturalWidth === p.width &&
           image.naturalHeight === p.height, 'image');
    verify(get('count').textContent === '第 ' + (page + 1) + ' / ' + p.pages.length + ' 页', 'page number');
    verify(get('back').disabled === (page === 0) && get('forward').disabled === (page === p.pages.length - 1),
           'page controls');
    verify(get('prev').disabled === !i && get('next').disabled === (i === buttons.length - 1), 'step controls');
    verify(buttons[i].matches('[aria-current="step"]') && get('quote').textContent === step.text &&
           get('quote').lang === step.lang, 'selection');
    for (const range of step.ranges) {
      const label = get('source').textContent;
      verify(label.includes('节点 ' + range.start[0]) && label.includes(range.start[1] + '–' + range.end[1]),
             'UTF-8 source');
    }
    const rects = [...document.querySelectorAll('#boxes .active')], boxes = sheet.boxes[i];
    verify(boxes.length && rects.length === boxes.length, 'highlight count');
    const view = image.getBoundingClientRect();
    for (const [j, b] of boxes.entries()) {
      const rect = rects[j], r = rect.getBoundingClientRect();
      verify(+rect.dataset.node === step.node && rect.classList.contains('picture') === step.picture, 'highlight role');
      verify(Math.abs((r.x - view.x) - b.x * view.width / p.width) < .6 &&
             Math.abs((r.y - view.y) - b.y * view.height / p.height) < .6 &&
             Math.abs(r.width - b.width * view.width / p.width) < .6 &&
             Math.abs(r.height - b.height * view.height / p.height) < .6, 'highlight position');
    }
    verify(document.documentElement.scrollWidth <= innerWidth && get('lines').scrollWidth <= get('lines').clientWidth,
           'horizontal overflow');
  }
  check(buttons.length === p.steps.length, 'reading list length');
  for (const [i, button] of buttons.entries()) {
    check(+button.dataset.node === p.steps[i].node, 'reading list order');
    button.click();
    await selection(i, p.pages.findIndex(s => s.boxes[i].length));
  }
  buttons[0].click();
  for (let page = 1; page < p.pages.length; page++) {
    get('forward').click();
    await selection(p.pages[page].boxes.findIndex(boxes => boxes.length), page);
  }
  for (let page = p.pages.length - 2; page >= 0; page--) {
    get('back').click();
    await selection(p.pages[page].boxes.findIndex(boxes => boxes.length), page);
  }
}

async function inspect(engine) {
  const browser = await engine.launch();
  const errors = [];
  try {
    const silent = await load(browser, errors, false);
    assert(await silent.isDisabled('#voice'));
    await silent.click('#next');
    assert(await silent.isDisabled('#voice') && await silent.textContent('#hint'));
    await silent.close();
    const page = await load(browser, errors, true);
    for (const width of [1220, 390, 320]) {
      await page.setViewportSize({width, height: 860});
      const select = async p => {
        await page.selectOption('#strategy', p.strategy);
        await page.selectOption('#size', String(p.width));
        await page.selectOption('#font', String(p.font));
      };
      await select(initial);
      await controls(page);
      if (width === 1220) await voices(page);
      for (const p of profiles) {
        await select(p);
        await page.evaluate(compare, p);
      }
    }
    await page.close();
    assert.deepEqual(errors, []);
    console.log(engine.name(), 'verified reading order, highlights, controls and simulated local voices');
  } finally { await browser.close(); }
}

(async () => { await inspect(chromium); await inspect(webkit); })().catch(error => {
  console.error(error);
  process.exitCode = 1;
});
