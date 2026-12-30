# ReaderCore

Latest release: [v3.0.1](https://github.com/answerwisedev/ReaderCore/releases/tag/v3.0.1) across Apple (iOS, macOS & Mac Catalyst), Android, HarmonyOS, and WebAssembly. Single layout engine (C ABI 2, scene cache version 38) with layout fixes for `calc()`, `object-fit`, inline boxes, table images, small-page margins, and floats.

[3.0 SDK downloads and standalone example](examples/sdk/README.md)

**Portable, WebView-free C++20 E-Book Layout, Pagination, Typography, Dictionary & Sync-Domain Engine.**

English | [简体中文](./README_zh.md) · **[Live WASM Playground](https://answerwisedev.github.io/ReaderCore/)** · **[Usage Guide](./docs/USAGE.md)** · **[Runnable Example](./examples/quickstart_demo.cpp)** · **[Render a page](./examples/render/README.md)**

[Experimental page layout](./conformance/experiments/pages.md) and [two reproducible EPUBs](./conformance/experiments/README.md) cover Japanese vertical text, cross-column selections, resumable pages, long footnotes and illustration fitting. The reference host opts in explicitly. The [illustrated EPUB and offline gallery](./conformance/illustrated/README.md) demonstrate floating pictures, wrapped captions and reflow at each page boundary. The [table sample](./conformance/tables/README.md) covers repeated headings, merged cells and selecting text across a split row. The [footnote EPUB](./conformance/footnotes/README.md) shows page-bottom notes, return links and the same text in continuous reading.

The [heading tests](./conformance/headings/README.md) and [spread examples](./conformance/sides/README.md) check section openings, left and right pages and EPUB reading direction.
The [column gallery](./conformance/columns/README.md) compares sequential and balanced columns with illustrated prose, footnotes, a continuing table and Japanese vertical text.
The [vertical samples](./conformance/vertical/README.md) show inline dates, paired ruby and contextual punctuation in Chinese and Japanese, with an offline browser comparison.
The [MathML notebook](./conformance/math/README.md) lets you follow a formula across font sizes, pages and columns.
The [fixed-layout EPUB](./conformance/fixed/README.md) pairs a panoramic illustration across two pages. Switch to a single page and locate the same passage by its source position.
The [navigation sample](./conformance/navigation/README.md) follows a print page label through changes in font size and viewport.
The [reading order sample](./conformance/reading/README.md) follows text and image descriptions across pages, with optional footnotes and ruby.
Play [The Night Post](./conformance/overlays/README.md) to follow a narrated EPUB through page turns, seeks and changes in type size.

[![CI](https://github.com/answerwisedev/ReaderCore/actions/workflows/ci.yml/badge.svg)](https://github.com/answerwisedev/ReaderCore/actions/workflows/ci.yml)
[![C++20](https://img.shields.io/badge/C%2B%2B-20-blue.svg)](https://en.cppreference.com/w/cpp/20)
[![CMake](https://img.shields.io/badge/CMake-3.22%2B-064F8C.svg)](https://cmake.org/)
[![License: AGPL v3](https://img.shields.io/badge/License-AGPL%20v3-blue.svg)](./LICENSE)
[![Commercial License](https://img.shields.io/badge/License-Commercial-brightgreen.svg)](./COMMERCIAL_LICENSE.md)

<p align="center">
  <a href="https://leafread.app">
    <img src="./docs/assets/showcase-hero.png" alt="ReaderCore & LeafRead showcase: complex layout (tables, Ruby, inline SVG, footnotes), ergonomic annotation toolbar & translation/MDX dictionary, EPUB 3 audio/video media & TTS, and co-reading with 3-way sync" width="100%" />
  </a>
</p>

| Complex Layout Engine | Annotations, Toolbar & MDX | EPUB 3 Audio / Video Media | Co-Reading & 3-Way Sync |
|---|---|---|---|
| CSS collapsed tables (`thead`/`tfoot`), horizontal **Ruby**, **inline SVG** (`LunaSVG`), **bottom-promoted footnotes**, gradients, shadows, Bidi & CJK trim | Durable `TextQuoteSelector` anchors, 4 mark styles (**highlight, underline, wavy, strike**), hit-testing, search, **offline MDX/MDD** & host translation | Laid-out `MediaRegion` extraction for embedded **`<audio>` & `<video>`** with `<source>` fallbacks and background TTS / audiobook hooks | Deterministic `reader-domain` 3-way JSON merge + C ABI powering **LeafRead Co-Reading Groups** across Android, iOS, macOS, HarmonyOS & WebAssembly |

<p align="center">
  <img src="./docs/assets/foldable-spread.png" alt="Illustration of a two-page reading interface on a foldable display" width="100%" />
</p>

> **Two-page views**　BookCore handles left and right openings in reflowable text. For fixed-layout EPUBs it pairs pages in reading order, maps taps to the original page and returns a separate selection for each page. The host chooses the safe display area around a hinge and draws page turns.

`ReaderCore` is the single-source native engine powering **[LeafRead](https://leafread.app)** across **Android, iOS, macOS, HarmonyOS, and Web (WebAssembly)**. It parses e-books and offline dictionaries, performs deterministic HTML/CSS layout and pagination, shapes multilingual text, and emits host-neutral display lists—with **zero WebView, zero JavaScript execution, and zero platform UI or networking dependencies**.

---

## Flagship App — Powered by ReaderCore

Want to see `ReaderCore` running in production? Try **LeafRead**, our cross-platform e-book reader built directly on `BookCore`, `DictionaryCore`, and `ReaderDomain`:

- **Website**: [leafread.app](https://leafread.app) (China Mainland: [reader.answer.ac.cn](https://reader.answer.ac.cn))
- **Android**: [LeafRead on Google Play](https://play.google.com/store/apps/details?id=ac.answer.reader) (`ac.answer.reader`)
- **iOS / iPadOS**: [LeafRead on the App Store](https://apps.apple.com/app/id6827559995)
- **Open-Source Ecosystem (MIT)**: [ReaderIntegrations](https://github.com/answerwisedev/ReaderIntegrations) — 37-tool Read-Write Remote MCP ([Glama](https://glama.ai/mcp/connectors/app.leafread.api/leaf-read) · [Official MCP Registry](https://registry.modelcontextprotocol.io/v0.1/servers?search=leafread)), [Obsidian Community Plugin](https://community.obsidian.md/plugins/leafread-sync), [Web Clipper (Chrome / Edge)](https://chromewebstore.google.com/detail/leafread-web-clipper/mblppkadjfiilbjjijlnnalannmcplii), & [npm Sync CLI](https://www.npmjs.com/package/leafread-notes-sync)
- **Platforms**: Android · iOS · macOS · HarmonyOS · Web (WASM)

> **Open-Core Model**: `ReaderCore` is open-sourced under **AGPL-3.0 + Commercial Dual Licensing**. The LeafRead client apps and cloud sync backend remain closed-source commercial products.

---

## Architecture

`ReaderCore` enforces strict module boundaries: **no UI widgets, no platform APIs, no networking, no storage, and no account logic** belong in the core.

```mermaid
flowchart TB
    subgraph Host["Host Applications (Android / iOS / HarmonyOS / Web / Desktop / E-Ink)"]
        UI["Native Canvas / Skia / CoreGraphics / WebGL Presenter"]
        IO["Resource & Font Callbacks / Platform Bridge (JNI, ObjC++, N-API, Embind)"]
    end

    subgraph Core["ReaderCore (Portable C++20)"]
        BC["book-core\nEPUB · MOBI/AZW3 · TXT\nHTML/CSS Layout · Pagination · Shaping · SVG"]
        DC["dictionary-core\nMDX / MDD Parser & Lookup"]
        RD["reader-domain\n3-Way Sync Record Merge (C++ & C ABI)"]
    end

    CONF["conformance/\nCross-Platform JSON Conformance Suites"]

    UI <--> IO
    IO <--> BC
    IO <--> DC
    IO <--> RD
    CONF -. verifies .-> RD
```

### Modules

| Module | Responsibility | Dependencies |
|---|---|---|
| [`book-core`](./book-core/README.md) | E-book parsing (EPUB 2/3, Kindle MOBI/AZW/AZW3, TXT), CSS/HTML layout, deterministic pagination, text anchors, hit-testing, inline SVG rasterization, and portable display lists. | Self-contained vendored C/C++ deps (`litehtml`, `HarfBuzz`, `FreeType`, `SheenBidi`, `libunibreak`, `LunaSVG`, `WOFF2`/`Brotli`, `zlib`, `libmobi`). |
| [`dictionary-core`](./dictionary-core/README.md) | Standalone offline dictionary engine for **MDX** definitions and **MDD** binary resources (encrypted key decoding, Zlib & LZO1X decompression, binary-search lookup). | Bundled `lzokay` + system `zlib`. Zero dependency on `book-core`. |
| [`reader-domain`](./reader-domain/README.md) | UI-free shared reading domain logic—currently the reference three-way reading-sync record merge with both C++20 and `extern "C"` ABIs. | **C++20 standard library only**. |
| [`conformance`](./conformance/README.md) | Platform-independent test vectors and checkers ensuring byte-identical sync behavior across Android, iOS, HarmonyOS, and Web. | JSON test data + Python/Node checkers. |

---

## Key Capabilities

<p align="center">
  <img src="./docs/assets/engine-showcase.png" alt="Native ReaderCore C++20 output: CSS floats with inline SVG and rowspan tables, Presentation MathML with OpenType MATH metrics, Japanese vertical-rl with Ruby and text-combine-upright, and page-bottom promoted footnotes" width="100%" />
</p>

### 1. Book Parsing & Container Normalization (`book-core`)
- **EPUB 2 & EPUB 3** (`book/core/epub_publication.h`): Strict bounded XML/OPF/navigation parsing, normalized book-root-relative hrefs, spine/manifest fallback chain resolution, cover discovery, and surgical metadata editing.
- **Kindle MOBI / AZW / AZW3** (`book/core/mobi_publication.h`): Reconstructs publications directly into BookCore's persistent HTML package directory with deterministic `partNNNNN` / `flowNNNNN` / `resourceNNNNN` hrefs—preserving reading positions and text anchors without materializing an intermediate `.epub` ZIP.
- **Font Pipeline** (`book/core/font_obfuscation.h`, `book/core/font_woff.h`): Bounded-prefix IDPF & Adobe EPUB font de-obfuscation plus WOFF 1.0 and WOFF 2.0 container normalization into immutable host-neutral SFNT buffers.

### 2. WebView-Free HTML/CSS Layout & Pagination (`book-core`)
- **Continuous-to-Paged Composition** (`book/core/html_document.h`, `book/core/html_pagination.h`): Produces immutable continuous display-list scenes and slices them into physical pages without reshaping glyphs or cloning paint commands.
- **Book-Grade Fragmentation**: Repeated `thead`/`tfoot` bands with collapsed-border edge repair, EPUB footnote promotion to the referencing page bottom, balanced multi-column and horizontal flex fragmentation boundaries, and `O(log n)` live page stepping.
- **Typography & Complex Scripts** (`book/core/text_engine.h`, `book/core/bidi_engine.h`, `book/core/text_itemizer.h`): `HarfBuzz` + `FreeType` shaping, `SheenBidi` (UAX #9) bidirectional analysis, `libunibreak` (UAX #14 / UAX #29, Unicode 17.0) line & grapheme breaking, horizontal Ruby annotations, CSS `text-decoration` originating boxes, and grapheme-level font fallback.
- **Automatic hyphenation** uses [embedded Liang patterns](./book-core/data/hyphenation/README.md) for English (US), German (1996 spelling), French, Spanish, Italian and Portuguese (one table for Brazil and Portugal). With `hyphens: auto`, the nearest `lang` or `xml:lang` declaration selects the table by primary language, even inside a paragraph. If no declaration applies, the engine uses the publication language. It skips automatic hyphenation for unknown or unsupported languages. The default `hyphens: manual` honors soft hyphens (U+00AD).
- **Inline & External SVG** (`book/core/svg.h`): `LunaSVG` + `PlutoVG` rasterization wired to the book's own `@font-face` and resource callbacks—no filesystem escape and no external browser engine.
- **Presentation MathML** supports inline and display equations with scripts, fractions, roots and rectangular matrices. [Formula navigation](./book-core/include/book/core/html_math.h) connects operands to their source text.

### 3. Offline Dictionary Engine (`dictionary-core`)
- Reads **MDX** (entries) and **MDD** (audio/images/CSS) containers via `dictionary::core::Mdict` (`dictionary/core/mdict.h`).
- Keeps charset transcoding at the host boundary so UTF-8, UTF-16, and GBK/GB18030 dictionaries retain accurate sort order.

### 4. Deterministic Sync Domain (`reader-domain`)
- Reference three-way merge (`reader::domain::merge_record` and C ABI `reader_domain_merge_record`) covering tombstones, restores, legacy reconciliation, unknown-field preservation, and canonical JSON output.

---

## On-Device Benchmarks

Measured with ReaderCore 2.x on physical hardware across macOS arm64, iPhone 13 mini (Apple A15 Bionic, iOS 27.2.1), and OnePlus `CPH2523` (Snapdragon 695, Android 14), using identical embedded fonts (`NotoSerif`, `NotoSerifCJK`, `NotoNaskhArabic`, `NotoSansMath`) and the same EPUB corpus (12 books, 801 chapters, >225 MB):

| Metric | macOS arm64 | iPhone 13 mini (A15) | OnePlus CPH2523 (SD 695) |
| --- | --- | --- | --- |
| Cross-platform PNG SHA-256 parity | Match (`f702e2bd...`, `2b79c24b...`) | Bit-identical | Bit-identical |
| 1,500-paragraph chapter (188 p): first stable page | 9.4 ms | 34.1 ms | 54.6 ms |
| Reflow cancellation stop (P50 / P95) | 0.14 / 0.25 ms | 0.12 / 0.72 ms | 0.21 / 0.56 ms |
| 80-cycle soak RSS / `phys_footprint` (3.4 MB book) | — | 36.08 -> 36.00 MiB | 44.20 -> 44.25 MiB |
| Multi-threaded layout + painter + SVG stress | 758.5 ops/s (8T, 0 err) | 676.8 ops/s (6T, 0 err) | 215.8 ops/s (8T, 0 err) |
| 12-EPUB real corpus (801 chapters) | 0 errors, 79.5% Flow | 0 errors | 0 errors |

Scene cache (v36) round-trip, byte-level checkpoint resume, and cross-reflow `TextQuoteSelector` relocation passed at 100% across the tested corpus.

---

## Quickstart

### Prerequisites
- **CMake** 3.22.1+
- **C++20 compiler** (Clang 15+, GCC 12+, AppleClang 15+, or MSVC 2022+)
- **zlib** development package (used by `dictionary-core` on non-Android hosts; e.g. `zlib1g-dev` on Ubuntu/Debian, built into macOS SDK)

### Build & Run Tests

```bash
# Clone from GitHub (or CNB mirror: https://cnb.cool/answer/ReaderCore.git)
git clone https://github.com/answerwisedev/ReaderCore.git
cd ReaderCore

cmake -S . -B build \
  -DREADER_CORE_BUILD_TESTS=ON \
  -DREADER_CORE_BUILD_EXAMPLES=ON \
  -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure

# Run the end-to-end EPUB + layout + pagination + anchor + sync demo:
./build/examples/reader_core_quickstart_demo

# Render the illustrated chapter, highlight text and export its geometry
./build/examples/reader-render conformance/layout/tidepool.xhtml \
  --highlight "A borrowed house" --output build/page.png --json build/layout.json

# Build the math EPUB and open build/math/index.html to inspect its pages
python3 conformance/math/check.py ./build/examples/reader-render --out build/math
```

Example tests use Python 3.9+ and its standard library. The [conformance guide](conformance/README.md) covers reflow across viewports, reading order and interaction. See [native packaging](packaging/README.md) to build without MOBI extraction using `-DBOOKCORE_ENABLE_MOBI=OFF`.

> **Full Integration & Canvas Rendering Walkthrough**: See **[`docs/USAGE.md`](./docs/USAGE.md)** for CMake `add_subdirectory`/`FetchContent`, EPUB/MOBI loading, implementing `bookcore::html::Platform`, painting the display list, text selection & portable anchors, MDX dictionaries, C ABI sync merge, and Android/iOS/HarmonyOS/WASM cross-compilation.

The native CTest suites run locally on Linux and macOS without a mobile SDK, emulator or network access. The optional browser comparison has separate setup instructions.

### CMake Options

| Option | Default | Description |
|---|---|---|
| `READER_CORE_BUILD_BOOK` | `ON` | Build `book_core` static library and its vendored targets |
| `READER_CORE_BUILD_DICTIONARY` | `ON` | Build `dictionary_core` static library |
| `READER_CORE_BUILD_DOMAIN` | `ON` | Build `reader_domain` static library |
| `READER_CORE_BUILD_TESTS` | `OFF` | Build and register all CTest suites |
| `BOOKCORE_BUILD_HTML` | `ON` | Enable the HTML/CSS layout, pagination, hyphenation, and SVG backend |
| `BOOKCORE_BUILD_TEXT` | `ON` | Enable the HarfBuzz + FreeType text shaping engine |
| `BOOKCORE_BUILD_BIDI` | `ON` | Enable the SheenBidi Unicode Bidi & script engine |

---

## Minimal C++ Usage Examples

### Extract a Kindle MOBI/AZW3 Book

```cpp
#include "book/core/mobi_publication.h"
#include <iostream>

int main() {
    auto res = bookcore::mobi::extract_publication_directory(
        "sample.azw3", "/tmp/unpacked-book");
    if (!res.ok()) {
        std::cerr << "Extraction failed: " << res.message << "\n";
        return 1;
    }
    std::cout << "Extracted " << res.parts_written
              << " parts (" << res.bytes_written << " bytes)\n";
    return 0;
}
```

### Query an MDX Offline Dictionary

```cpp
#include "dictionary/core/mdict.h"
#include <iostream>

int main() {
    std::string error;
    auto dict = dictionary::core::Mdict::open("oxford.mdx", &error);
    if (!dict) {
        std::cerr << "Open failed: " << error << "\n";
        return 1;
    }

    const std::string word = "ephemeral";
    std::span<const std::uint8_t> encoded(
        reinterpret_cast<const std::uint8_t*>(word.data()), word.size());

    if (auto pos = dict->lookup(encoded, word, /*strict=*/true, &error); pos >= 0) {
        std::vector<std::uint8_t> html;
        if (dict->record_at(static_cast<std::uint64_t>(pos), html, &error)) {
            std::cout.write(reinterpret_cast<const char*>(html.data()), html.size());
        }
    }
    return 0;
}
```

### Three-Way Reading Sync Merge

```cpp
#include "reader/domain/record_merge.h"
#include <iostream>

int main() {
    std::string merged = reader::domain::merge_record(
        R"({"progress":0.25,"chapter":3})",
        R"({"progress":0.40,"chapter":3})",
        R"({"progress":0.25,"chapter":3,"bookmark":true})");
    std::cout << merged << "\n";
    return 0;
}
```

---

## Cross-Platform Integration & Binary Packaging

Platform projects can either consume `ReaderCore` directly via `add_subdirectory()` in CMake, or stage prebuilt static archives for multi-ABI distribution using `packaging/stage-native.py` and `packaging/ReaderCoreBinary.cmake`:

```bash
# Stage prebuilt CMake slices (android | apple | harmony) into a versioned package
python3 packaging/stage-native.py android ./out-builds ./dist-android \
    --strip /path/to/llvm-strip
```

Supported target slices out of the box:
- **Android**: `android-arm64-v8a`, `android-x86_64` (16 KB ELF page-size friendly)
- **Apple**: `ios-device`, `ios-simulator`, `macos`
- **HarmonyOS (OHOS)**: `harmony-arm64-v8a`, `harmony-x86_64`
- **Web**: Emscripten / WebAssembly builds linking `book_core` and `reader_domain`

---

## Versioning

`VERSION` is the single source of truth, paired with matching Git tags (e.g. `v2.0.0`):

- **Patch (`x.y.Z`)**: Bug fixes with unchanged layout output and public APIs.
- **Minor (`x.Y.0`)**: Backward-compatible new capabilities.
- **Major (`X.0.0`)**: Breaking changes to public C/C++ APIs, scene wire format, or anchor format.

---

## Licensing (Dual License: AGPL-3.0 & Commercial)

`ReaderCore` is **dual-licensed**:

1. **Open-Source License (AGPL-3.0)** — Free for open-source projects that comply with the [GNU Affero General Public License v3.0](./LICENSE).
2. **Commercial License** — Required if you want to embed `ReaderCore` in a proprietary/closed-source app, SDK, e-ink device firmware, or commercial SaaS without AGPL-3.0 source-disclosure obligations. See **[COMMERCIAL_LICENSE.md](./COMMERCIAL_LICENSE.md)** or email **[feedback@answer.ac.cn](mailto:feedback@answer.ac.cn)**.

Bundled third-party components and their upstream licenses (including `libmobi` under LGPL-3.0-or-later and `FreeType` under FTL) are documented in **[THIRD_PARTY_NOTICES.md](./THIRD_PARTY_NOTICES.md)**.

---

## Contributing & Security

- Please read **[CONTRIBUTING.md](./CONTRIBUTING.md)** before opening a pull request (note the Contributor License Grant required to maintain our dual-licensing model).
- Because `ReaderCore` parses untrusted e-book, font, SVG, and dictionary files, please report security vulnerabilities privately following **[SECURITY.md](./SECURITY.md)**.
