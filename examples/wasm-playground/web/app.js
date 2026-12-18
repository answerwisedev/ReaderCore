import createReaderCorePlayground from "./wasm/reader_playground.mjs";

const els = {
  versionBadge: document.getElementById("version-badge"),
  sampleList: document.getElementById("sample-list"),
  bookMeta: document.getElementById("book-meta"),
  sampleHint: document.getElementById("sample-hint"),
  relocationToast: document.getElementById("relocation-toast"),
  errorBanner: document.getElementById("error-banner"),
  canvas: document.getElementById("page-canvas"),
  loadingOverlay: document.getElementById("loading-overlay"),
  loadingText: document.getElementById("loading-text"),
  prevPage: document.getElementById("prev-page"),
  nextPage: document.getElementById("next-page"),
  chapterSelect: document.getElementById("chapter-select"),
  pageIndicator: document.getElementById("page-indicator"),
  statEngine: document.getElementById("stat-engine"),
  statMode: document.getElementById("stat-mode"),
  statLayout: document.getElementById("stat-layout"),
  statPaint: document.getElementById("stat-paint"),
  statCmds: document.getElementById("stat-cmds"),
  statSha: document.getElementById("stat-sha"),
  statShaBtn: document.getElementById("stat-sha-btn"),
  fileInput: document.getElementById("file-input"),
  fontInput: document.getElementById("font-input"),
  dropOverlay: document.getElementById("drop-overlay"),
  ctrlViewport: document.getElementById("ctrl-viewport"),
  ctrlWriting: document.getElementById("ctrl-writing"),
  ctrlColumns: document.getElementById("ctrl-columns"),
  ctrlParagraph: document.getElementById("ctrl-paragraph"),
  ctrlEngine: document.getElementById("ctrl-engine"),
  ctrlTheme: document.getElementById("ctrl-theme"),
  ctrlPublisherFont: document.getElementById("ctrl-publisher-font"),
  ctrlFontSize: document.getElementById("ctrl-fontsize"),
  ctrlFontSizeVal: document.getElementById("ctrl-fontsize-val"),
  ctrlSearch: document.getElementById("ctrl-search"),
  searchClear: document.getElementById("search-clear"),
  searchStatus: document.getElementById("search-status"),
  resetControls: document.getElementById("reset-controls"),
  inspectorEmpty: document.getElementById("inspector-empty"),
  inspectorContent: document.getElementById("inspector-content"),
  cmdBars: document.getElementById("cmd-bars"),
  pageJson: document.getElementById("page-json"),
  fontList: document.getElementById("font-list"),
};

const ctx = els.canvas.getContext("2d", { alpha: false });

const state = {
  module: null,
  engine: null,
  manifest: null,
  activeSampleId: null,
  docMeta: null,
  spineIndex: 0,
  pageIndex: 0,
  pageCount: 1,
  layoutInfo: null,
  activeQuoteHex: "",
  lastSha256: "",
  loadedFonts: [],
  dragStart: null,
};

function setLoading(visible, message = "") {
  els.loadingOverlay.hidden = !visible;
  if (message) els.loadingText.textContent = message;
}

function showError(msg) {
  if (!msg) {
    els.errorBanner.hidden = true;
    els.errorBanner.textContent = "";
    return;
  }
  els.errorBanner.hidden = false;
  els.errorBanner.textContent = msg;
}

function showRelocation(msg) {
  if (!msg) {
    els.relocationToast.hidden = true;
    els.relocationToast.textContent = "";
    return;
  }
  els.relocationToast.hidden = false;
  els.relocationToast.textContent = msg;
}

function escapeHtml(str) {
  return String(str ?? "")
    .replace(/&/g, "&amp;")
    .replace(/</g, "&lt;")
    .replace(/>/g, "&gt;")
    .replace(/"/g, "&quot;");
}

function parseViewport() {
  const [w, h] = els.ctrlViewport.value.split("x").map(Number);
  return { width: w || 390, height: h || 640 };
}

async function sha256Hex(uint8Array) {
  if (!globalThis.crypto?.subtle) return "unavailable";
  const digest = await crypto.subtle.digest("SHA-256", uint8Array);
  const bytes = new Uint8Array(digest);
  let hex = "";
  for (let i = 0; i < bytes.length; i++) {
    hex += bytes[i].toString(16).padStart(2, "0");
  }
  return hex;
}

function renderFontList() {
  els.fontList.innerHTML = state.loadedFonts
    .map(
      (f) =>
        `<li><span>${escapeHtml(f.name)}</span><span class="muted-small">${escapeHtml(f.label)}</span></li>`
    )
    .join("");
}

function getLayoutRequest() {
  const { width, height } = parseViewport();
  return {
    width,
    height,
    fontSize: els.ctrlPublisherFont.checked ? 0 : Number(els.ctrlFontSize.value),
    writingMode: els.ctrlWriting.value,
    paragraph: els.ctrlParagraph.value,
    columns: Number(els.ctrlColumns.value),
    engine: els.ctrlEngine.value,
    theme: els.ctrlTheme.value,
    activeQuoteHex: state.activeQuoteHex || "",
  };
}

function updatePagerUI() {
  els.pageIndicator.textContent = `Page ${state.pageIndex + 1} / ${state.pageCount}`;
  els.prevPage.disabled = state.pageIndex <= 0;
  els.nextPage.disabled = state.pageIndex >= state.pageCount - 1;
}

function renderCommandBreakdown(breakdown, total) {
  const entries = Object.entries(breakdown || {}).sort((a, b) => b[1] - a[1]);
  if (!entries.length) {
    els.cmdBars.innerHTML = `<div class="muted-small">No display commands</div>`;
    return;
  }
  const max = entries[0][1] || 1;
  els.cmdBars.innerHTML = entries
    .map(([name, count]) => {
      const pct = Math.max(3, Math.round((count / max) * 100));
      return `
        <div class="cmd-row">
          <span>${escapeHtml(name)}</span>
          <div class="cmd-track"><div class="cmd-fill" style="width:${pct}%"></div></div>
          <span class="cmd-count">${count}</span>
        </div>`;
    })
    .join("");
}

function showInspectorResult(info) {
  if (!info || info.kind === "none") {
    els.inspectorEmpty.hidden = false;
    els.inspectorContent.hidden = true;
    els.inspectorContent.innerHTML = "";
    return;
  }
  els.inspectorEmpty.hidden = true;
  els.inspectorContent.hidden = false;

  if (info.kind === "math") {
    els.inspectorContent.innerHTML = `
      <div class="inspect-card">
        <div class="inspect-head">
          <span class="inspect-kind">MathNavigator Operand</span>
          <button class="btn-link" id="clear-sel-btn" type="button">Clear</button>
        </div>
        <div class="inspect-quote">${escapeHtml(info.sourceText || "(formula node)")}</div>
        <dl class="kv-list">
          <dt>role</dt><dd>${escapeHtml(info.role)}</dd>
          <dt>operand</dt><dd>${escapeHtml(info.operand)}</dd>
          <dt>expr / visit</dt><dd>#${info.expressionIndex} / visit ${info.visitNumber}</dd>
          ${info.row ? `<dt>matrix</dt><dd>row ${info.row}, col ${info.column}</dd>` : ""}
          <dt>dom anchor</dt><dd>node ${info.node} @ byte ${info.offset}</dd>
          <dt>bounds</dt><dd>${info.box.x}, ${info.box.y} (${info.box.w}&times;${info.box.h})</dd>
        </dl>
      </div>`;
  } else if (info.kind === "link") {
    els.inspectorContent.innerHTML = `
      <div class="inspect-card">
        <div class="inspect-head">
          <span class="inspect-kind">Link Region Hit</span>
          <button class="btn-link" id="clear-sel-btn" type="button">Clear</button>
        </div>
        <dl class="kv-list">
          <dt>href</dt><dd>${escapeHtml(info.href)}</dd>
          <dt>target page</dt><dd>${info.targetPage >= 0 ? `Page ${info.targetPage + 1}` : "External / other chapter"}</dd>
        </dl>
        ${info.targetPage >= 0 ? `<button class="btn btn-primary btn-full" id="jump-link-btn" type="button">Jump to Page ${info.targetPage + 1}</button>` : ""}
      </div>`;
    const jumpBtn = document.getElementById("jump-link-btn");
    if (jumpBtn) {
      jumpBtn.addEventListener("click", () => {
        state.pageIndex = info.targetPage;
        renderCurrentPage();
      });
    }
  } else if (info.kind === "text") {
    const byteLen = info.quoteHex ? info.quoteHex.length / 2 : 0;
    els.inspectorContent.innerHTML = `
      <div class="inspect-card">
        <div class="inspect-head">
          <span class="inspect-kind">TextQuoteSelector</span>
          <button class="btn-link" id="clear-sel-btn" type="button">Clear</button>
        </div>
        <div class="inspect-quote">${escapeHtml(info.exact)}</div>
        <dl class="kv-list">
          <dt>prefix</dt><dd>${escapeHtml(info.prefix || "(start)")}</dd>
          <dt>suffix</dt><dd>${escapeHtml(info.suffix || "(end)")}</dd>
          <dt>dom range</dt><dd>n${info.node}:${info.offset} &rarr; n${info.endNode}:${info.endOffset}</dd>
          <dt>highlight</dt><dd>${info.boxCount} box(es)</dd>
          <dt>wire bytes</dt><dd>${byteLen} B (binary selector)</dd>
        </dl>
        <button class="btn btn-subtle btn-full" id="test-reflow-btn" type="button">Reflow Font +4px &amp; Relocate Anchor</button>
      </div>`;
    const reflowBtn = document.getElementById("test-reflow-btn");
    if (reflowBtn) {
      reflowBtn.addEventListener("click", () => {
        els.ctrlPublisherFont.checked = false;
        els.ctrlFontSize.disabled = false;
        const nextSize = Math.min(30, Number(els.ctrlFontSize.value) + 4);
        els.ctrlFontSize.value = String(nextSize);
        els.ctrlFontSizeVal.textContent = `${nextSize}px`;
        relayoutCurrentChapter();
      });
    }
  }

  const clearBtn = document.getElementById("clear-sel-btn");
  if (clearBtn) {
    clearBtn.addEventListener("click", () => {
      state.activeQuoteHex = "";
      state.engine.clearSelection();
      showInspectorResult(null);
      showRelocation("");
      renderCurrentPage();
    });
  }
}

async function renderCurrentPage() {
  if (!state.engine) return;
  try {
    const result = state.engine.renderPage(state.pageIndex);
    const { width, height, paintMs, pixels } = result;
    if (els.canvas.width !== width || els.canvas.height !== height) {
      els.canvas.width = width;
      els.canvas.height = height;
    }
    const copy = new Uint8ClampedArray(pixels);
    const imgData = new ImageData(copy, width, height);
    ctx.putImageData(imgData, 0, 0);

    els.statPaint.textContent = `${paintMs.toFixed(1)} ms`;
    updatePagerUI();

    const inspectJson = JSON.parse(state.engine.inspectPage(state.pageIndex));
    els.pageJson.textContent = JSON.stringify(inspectJson, null, 2);

    const digest = await sha256Hex(new Uint8Array(copy.buffer));
    state.lastSha256 = digest;
    els.statSha.textContent = `${digest.slice(0, 10)}...`;
  } catch (err) {
    showError(`Render error: ${err?.message || err}`);
  }
}

async function relayoutCurrentChapter({ preservePage = false } = {}) {
  if (!state.engine || !state.docMeta) return;
  showError("");
  showRelocation("");
  const req = getLayoutRequest();

  try {
    const raw = state.engine.layoutChapter(state.spineIndex, req);
    const info = JSON.parse(raw);
    state.layoutInfo = info;
    state.pageCount = Math.max(1, info.pageCount || 1);

    if (info.relocatedPage >= 0 && req.activeQuoteHex) {
      state.pageIndex = Math.min(info.relocatedPage, state.pageCount - 1);
      showRelocation(
        `TextQuoteSelector survived reflow -> Page ${state.pageIndex + 1} / ${state.pageCount} (resolved via ${info.relocatedMatch})`
      );
    } else if (!preservePage) {
      state.pageIndex = 0;
    } else {
      state.pageIndex = Math.min(state.pageIndex, state.pageCount - 1);
    }

    const engineLabel =
      info.engine === "rich" && info.fallbackReason
        ? `rich (${info.fallbackReason.slice(0, 22)})`
        : info.engine;
    els.statEngine.textContent = engineLabel;
    els.statEngine.title = info.fallbackReason ? `Fallback reason: ${info.fallbackReason}` : "Direct incremental Flow";
    els.statMode.textContent = info.writingMode;
    els.statLayout.textContent = `${Number(info.layoutMs).toFixed(1)} ms`;
    els.statCmds.textContent = String(info.commandCount);

    renderCommandBreakdown(info.commandBreakdown, info.commandCount);

    // Re-apply active search query if present.
    const q = els.ctrlSearch.value.trim();
    if (q) {
      const sres = JSON.parse(state.engine.searchText(q));
      els.searchStatus.textContent = sres.count ? `${sres.count} match(es)` : "No matches";
    }

    await renderCurrentPage();
  } catch (err) {
    showError(`Layout error: ${err?.message || err}`);
  }
}

async function loadBookBytes(filename, uint8Array, sampleConfig = null) {
  showError("");
  showRelocation("");
  setLoading(true, `Opening ${filename}...`);
  state.activeQuoteHex = "";
  showInspectorResult(null);
  els.ctrlSearch.value = "";
  els.searchStatus.textContent = "";

  try {
    const raw = state.engine.loadDocument(filename, uint8Array);
    const meta = JSON.parse(raw);
    state.docMeta = meta;
    state.spineIndex = sampleConfig ? Math.min(sampleConfig.defaultSpine || 0, Math.max(0, meta.spineCount - 1)) : 0;

    els.bookMeta.textContent = `${meta.title || filename} · ${meta.format.toUpperCase()} · ${meta.spineCount} ch`;
    els.chapterSelect.innerHTML = (meta.chapters || [])
      .map((ch) => `<option value="${ch.index}">${ch.index + 1}. ${escapeHtml(ch.title)}</option>`)
      .join("");
    els.chapterSelect.value = String(state.spineIndex);

    if (sampleConfig) {
      els.ctrlViewport.value = `${sampleConfig.width}x${sampleConfig.height}`;
      els.ctrlWriting.value = sampleConfig.writingMode || "auto";
      els.ctrlColumns.value = String(sampleConfig.columns || 1);
      els.ctrlEngine.value = "auto";
      els.ctrlTheme.value = "publisher";
      els.ctrlPublisherFont.checked = true;
      els.ctrlFontSize.disabled = true;
      els.ctrlFontSize.value = "19";
      els.ctrlFontSizeVal.textContent = "Auto";
      els.sampleHint.textContent = sampleConfig.hint;
    } else {
      els.sampleHint.textContent = `Loaded local file "${filename}" entirely inside WebAssembly memory (zero server upload).`;
    }

    await relayoutCurrentChapter();
  } catch (err) {
    showError(`Failed to open "${filename}": ${err?.message || err}`);
  } finally {
    setLoading(false);
  }
}

async function selectSample(sample) {
  state.activeSampleId = sample.id;
  for (const btn of els.sampleList.querySelectorAll(".sample-btn")) {
    btn.classList.toggle("active", btn.dataset.id === sample.id);
  }
  setLoading(true, `Fetching ${sample.label}...`);
  try {
    const resp = await fetch(`./${sample.file}`);
    if (!resp.ok) throw new Error(`HTTP ${resp.status}`);
    const bytes = new Uint8Array(await resp.arrayBuffer());
    const name = sample.file.split("/").pop();
    await loadBookBytes(name, bytes, sample);
  } catch (err) {
    setLoading(false);
    showError(`Failed to load sample: ${err?.message || err}`);
  }
}

function canvasPoint(evt) {
  const rect = els.canvas.getBoundingClientRect();
  const scaleX = els.canvas.width / rect.width;
  const scaleY = els.canvas.height / rect.height;
  return {
    x: (evt.clientX - rect.left) * scaleX,
    y: (evt.clientY - rect.top) * scaleY,
  };
}

function switchTab(name) {
  for (const btn of document.querySelectorAll(".tab")) {
    const active = btn.dataset.tab === name;
    btn.classList.toggle("active", active);
    btn.setAttribute("aria-selected", active ? "true" : "false");
  }
  document.getElementById("tab-inspector").hidden = name !== "inspector";
  document.getElementById("tab-displaylist").hidden = name !== "displaylist";
  document.getElementById("tab-proof").hidden = name !== "proof";
}

function bindEvents() {
  // Tabs
  for (const btn of document.querySelectorAll(".tab")) {
    btn.addEventListener("click", () => switchTab(btn.dataset.tab));
  }

  // Paging & chapter switch
  els.prevPage.addEventListener("click", () => {
    if (state.pageIndex > 0) {
      state.pageIndex--;
      renderCurrentPage();
    }
  });
  els.nextPage.addEventListener("click", () => {
    if (state.pageIndex < state.pageCount - 1) {
      state.pageIndex++;
      renderCurrentPage();
    }
  });
  els.chapterSelect.addEventListener("change", () => {
    state.spineIndex = Number(els.chapterSelect.value) || 0;
    state.activeQuoteHex = "";
    showInspectorResult(null);
    relayoutCurrentChapter();
  });

  // Keyboard navigation
  window.addEventListener("keydown", (e) => {
    if (["INPUT", "SELECT", "TEXTAREA"].includes(document.activeElement?.tagName)) return;
    if (e.key === "ArrowLeft" && state.pageIndex > 0) {
      state.pageIndex--;
      renderCurrentPage();
    } else if (e.key === "ArrowRight" && state.pageIndex < state.pageCount - 1) {
      state.pageIndex++;
      renderCurrentPage();
    }
  });

  // Layout controls
  for (const ctrl of [
    els.ctrlViewport,
    els.ctrlWriting,
    els.ctrlColumns,
    els.ctrlParagraph,
    els.ctrlEngine,
    els.ctrlTheme,
  ]) {
    ctrl.addEventListener("change", () => relayoutCurrentChapter());
  }

  els.ctrlPublisherFont.addEventListener("change", () => {
    const pub = els.ctrlPublisherFont.checked;
    els.ctrlFontSize.disabled = pub;
    els.ctrlFontSizeVal.textContent = pub ? "Auto" : `${els.ctrlFontSize.value}px`;
    relayoutCurrentChapter();
  });

  let sliderTimer = null;
  els.ctrlFontSize.addEventListener("input", () => {
    els.ctrlFontSizeVal.textContent = `${els.ctrlFontSize.value}px`;
    clearTimeout(sliderTimer);
    sliderTimer = setTimeout(() => relayoutCurrentChapter(), 80);
  });

  els.resetControls.addEventListener("click", () => {
    const sample = state.manifest?.samples?.find((s) => s.id === state.activeSampleId);
    els.ctrlViewport.value = sample ? `${sample.width}x${sample.height}` : "390x640";
    els.ctrlWriting.value = sample?.writingMode || "auto";
    els.ctrlColumns.value = String(sample?.columns || 1);
    els.ctrlParagraph.value = "optimized";
    els.ctrlEngine.value = "auto";
    els.ctrlTheme.value = "publisher";
    els.ctrlPublisherFont.checked = true;
    els.ctrlFontSize.disabled = true;
    els.ctrlFontSize.value = "19";
    els.ctrlFontSizeVal.textContent = "Auto";
    relayoutCurrentChapter();
  });

  // Search
  let searchTimer = null;
  els.ctrlSearch.addEventListener("input", () => {
    clearTimeout(searchTimer);
    searchTimer = setTimeout(() => {
      if (!state.engine) return;
      const q = els.ctrlSearch.value.trim();
      const res = JSON.parse(state.engine.searchText(q));
      if (!q) {
        els.searchStatus.textContent = "";
      } else if (res.count > 0) {
        els.searchStatus.textContent = `${res.count} match(es)`;
        if (res.firstPage >= 0) state.pageIndex = res.firstPage;
      } else {
        els.searchStatus.textContent = "No matches";
      }
      renderCurrentPage();
    }, 120);
  });

  els.searchClear.addEventListener("click", () => {
    els.ctrlSearch.value = "";
    els.searchStatus.textContent = "";
    if (state.engine) {
      state.engine.searchText("");
      renderCurrentPage();
    }
  });

  // Canvas hit-test & drag-selection
  els.canvas.addEventListener("pointerdown", (e) => {
    if (!state.engine || e.button !== 0) return;
    state.dragStart = canvasPoint(e);
  });

  els.canvas.addEventListener("pointerup", (e) => {
    if (!state.engine || !state.dragStart) return;
    const end = canvasPoint(e);
    const start = state.dragStart;
    state.dragStart = null;

    const dist = Math.hypot(end.x - start.x, end.y - start.y);
    let raw;
    if (dist > 6) {
      raw = state.engine.selectDrag(state.pageIndex, start.x, start.y, end.x, end.y);
    } else {
      raw = state.engine.hitTest(state.pageIndex, end.x, end.y);
    }
    const info = JSON.parse(raw);
    if (info.kind === "text") {
      state.activeQuoteHex = info.quoteHex || "";
    } else if (info.kind === "math") {
      state.activeQuoteHex = "";
    }
    showInspectorResult(info);
    if (info.kind !== "none") {
      switchTab("inspector");
      renderCurrentPage();
    }
  });

  // Copy SHA-256
  els.statShaBtn.addEventListener("click", async () => {
    if (!state.lastSha256) return;
    try {
      await navigator.clipboard.writeText(state.lastSha256);
      const prev = els.statSha.textContent;
      els.statSha.textContent = "Copied!";
      setTimeout(() => {
        els.statSha.textContent = prev;
      }, 1100);
    } catch {
      // Clipboard may be blocked in non-HTTPS contexts
    }
  });

  // File picker (.epub / .mobi / .azw3 / .xhtml)
  els.fileInput.addEventListener("change", async () => {
    const file = els.fileInput.files?.[0];
    if (!file) return;
    state.activeSampleId = null;
    for (const btn of els.sampleList.querySelectorAll(".sample-btn")) btn.classList.remove("active");
    const bytes = new Uint8Array(await file.arrayBuffer());
    await loadBookBytes(file.name, bytes, null);
    els.fileInput.value = "";
  });

  // Custom font upload
  els.fontInput.addEventListener("change", async () => {
    const file = els.fontInput.files?.[0];
    if (!file || !state.engine) return;
    try {
      const bytes = new Uint8Array(await file.arrayBuffer());
      state.engine.registerFont(file.name, bytes, true);
      state.loadedFonts.unshift({ name: file.name, label: "Custom" });
      renderFontList();
      await relayoutCurrentChapter({ preservePage: true });
    } catch (err) {
      showError(`Font load failed: ${err?.message || err}`);
    }
    els.fontInput.value = "";
  });

  // Drag & Drop anywhere on window
  let dragDepth = 0;
  window.addEventListener("dragenter", (e) => {
    e.preventDefault();
    dragDepth++;
    els.dropOverlay.hidden = false;
  });
  window.addEventListener("dragover", (e) => {
    e.preventDefault();
  });
  window.addEventListener("dragleave", (e) => {
    e.preventDefault();
    dragDepth = Math.max(0, dragDepth - 1);
    if (dragDepth === 0) els.dropOverlay.hidden = true;
  });
  window.addEventListener("drop", async (e) => {
    e.preventDefault();
    dragDepth = 0;
    els.dropOverlay.hidden = true;
    const file = e.dataTransfer?.files?.[0];
    if (!file || !state.engine) return;
    state.activeSampleId = null;
    for (const btn of els.sampleList.querySelectorAll(".sample-btn")) btn.classList.remove("active");
    const bytes = new Uint8Array(await file.arrayBuffer());
    await loadBookBytes(file.name, bytes, null);
  });
}

async function boot() {
  bindEvents();
  setLoading(true, "Loading C++20 WebAssembly binary & bundled fonts...");
  try {
    const manifestResp = await fetch("./manifest.json");
    if (!manifestResp.ok) throw new Error("Failed to load manifest.json");
    const manifest = await manifestResp.json();
    state.manifest = manifest;
    els.versionBadge.textContent = `v${manifest.version}`;

    // Render sample tabs immediately.
    els.sampleList.innerHTML = manifest.samples
      .map(
        (s) => `
        <button class="sample-btn" data-id="${escapeHtml(s.id)}" type="button">
          <span class="sample-btn-title">${escapeHtml(s.label)}</span>
          <span class="sample-btn-sub">${escapeHtml(s.subtitle)}</span>
        </button>`
      )
      .join("");
    for (const sample of manifest.samples) {
      const btn = els.sampleList.querySelector(`[data-id="${sample.id}"]`);
      btn?.addEventListener("click", () => selectSample(sample));
    }

    // Boot WASM and fetch all bundled fonts in parallel.
    const [mod, fontBuffers] = await Promise.all([
      createReaderCorePlayground(),
      Promise.all(
        manifest.fonts.map(async (f) => {
          const r = await fetch(`./${f.path}`);
          if (!r.ok) throw new Error(`Failed to fetch font ${f.name}`);
          return { meta: f, bytes: new Uint8Array(await r.arrayBuffer()) };
        })
      ),
    ]);

    state.module = mod;
    state.engine = new mod.PlaygroundEngine();
    for (const { meta, bytes } of fontBuffers) {
      state.engine.registerFont(meta.name, bytes, false);
      state.loadedFonts.push({ name: meta.name, label: meta.label });
    }
    renderFontList();

    // Load the first sample (Floats & Tables) automatically.
    if (manifest.samples.length > 0) {
      await selectSample(manifest.samples[0]);
    }
  } catch (err) {
    setLoading(false);
    showError(`Boot error: ${err?.message || err}`);
  }
}

boot();
