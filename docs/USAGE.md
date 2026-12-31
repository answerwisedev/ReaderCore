# ReaderCore Developer Usage Guide

English | [简体中文](./USAGE_zh.md)

This guide explains how to integrate `ReaderCore` (`book-core`, `dictionary-core`, and `reader-domain`) into a C++20 application or cross-platform mobile/desktop/WebAssembly host—from CMake setup to rendering pages on your native canvas.

> **Runnable End-to-End Demo**: See [`examples/quickstart_demo.cpp`](../examples/quickstart_demo.cpp) for a self-contained program that parses an EPUB 3 package, runs HTML/CSS layout and pagination, inspects emitted draw commands, round-trips a portable text-quote annotation anchor, and runs a 3-way sync record merge.

---

## 1. CMake Integration

### Option A: `add_subdirectory` (Git Submodule / Vendored)

```cmake
# Add only the modules you need:
set(READER_CORE_BUILD_BOOK ON CACHE BOOL "" FORCE)
set(READER_CORE_BUILD_DICTIONARY ON CACHE BOOL "" FORCE)
set(READER_CORE_BUILD_DOMAIN ON CACHE BOOL "" FORCE)

add_subdirectory(third_party/ReaderCore)

add_executable(my_reader main.cpp)
target_compile_features(my_reader PRIVATE cxx_std_20)
target_link_libraries(my_reader PRIVATE book_core dictionary_core reader_domain)
```

### Option B: `FetchContent`

```cmake
include(FetchContent)
FetchContent_Declare(
    reader_core
    GIT_REPOSITORY https://github.com/answerwisedev/ReaderCore.git
    GIT_TAG v1.2.1
)
FetchContent_MakeAvailable(reader_core)
target_link_libraries(my_reader PRIVATE book_core dictionary_core reader_domain)
```

### Build & Run the Included Quickstart Demo

```bash
cmake -S . -B build \
  -DCMAKE_BUILD_TYPE=Release \
  -DREADER_CORE_BUILD_TESTS=ON \
  -DREADER_CORE_BUILD_EXAMPLES=ON
cmake --build build -j
./build/examples/reader_core_quickstart_demo
```

---

## 2. BookCore Rendering Pipeline (EPUB / MOBI → Scene → Pages → Canvas)

`BookCore` never touches your filesystem, ZIP library, or GPU directly. Instead, your host app plugs into **two narrow interfaces**:

1. **`bookcore::ResourceProvider`** — streams book files (from a ZIP archive, extracted directory, or memory).
2. **`bookcore::html::Platform`** — supplies font metrics/shaping, CSS reads, and image dimensions.

### Step 2.1: Open an EPUB 2 / EPUB 3 Publication

Header: `book/core/epub_publication.h`

Implement `bookcore::ResourceProvider` over your ZIP archive or unpacked folder, then call `open_publication()`:

```cpp
#include "book/core/epub_publication.h"

class ZipResourceProvider final : public bookcore::ResourceProvider {
public:
    std::optional<bookcore::ResourceInfo> describe(std::string_view href) const override {
        // Return byte_size if the entry exists in your ZIP/directory.
    }
    bool read(std::string_view href, const bookcore::ResourceReadCallback& cb) override {
        // Stream bytes to cb(ResourceChunk{ptr, len}); stop if cb returns false.
    }
};

ZipResourceProvider provider(/*...*/);
bookcore::epub::Publication pub = bookcore::epub::open_publication(provider);
// Access:
//   pub.metadata.title / author / language / identifier
//   pub.cover_href
//   pub.spine              (ordered reading chapters)
//   pub.table_of_contents  (nested NavigationNode tree)
//   pub.landmarks          (publisher entry points)
//   pub.page_list          (static page labels, including Roman numerals)
//   pub.page_progression   (LeftToRight or RightToLeft)
```

Create one `bookcore::epub::NavigationIndex index(pub)` for the book.
For a node with a target, `index.spine_indices(*node.target)` returns
all occurrences of the resource. In the chosen document, look up the
decoded fragment in `SceneInteractionIndex`. An empty fragment means
the start of the document. Report a missing ID to the host. Repeat
the lookup after reflow. See the [mixed EPUB and C++ example](../conformance/navigation/README.md).

To enable speech navigation, return `true` from `Platform::wants_reading_order()`
before layout. Include `book/core/html_reading.h` and keep the scene alive
while using `ReadingIndex`. The [speech callback example](../conformance/reading/README.md)
maps UTF-16 positions from a host to original UTF-8 text and selection boxes.

For recorded narration, call `read_media_overlay(provider, pub, spine_index)`
when entering a chapter. Use `OverlayTimeline` for the media clock and
`OverlayTextIndex` for the current scene. See the [native example and audio
fixture](../conformance/overlays/README.md).

Read the obfuscated font list from `META-INF/encryption.xml` if present.

```cpp
auto encrypted = bookcore::epub::read_encrypted_font_resources(provider);
```

### Step 2.2: Open Kindle MOBI / AZW / AZW3 Books

Header: `book/core/mobi_publication.h`

```cpp
#include "book/core/mobi_publication.h"

auto result = bookcore::mobi::extract_publication_directory(
    "/path/to/book.azw3", "/path/to/cache/book-dir");
if (result.ok()) {
    // `/path/to/cache/book-dir` is now a standard BookCore HTML package directory
    // readable with the exact same `open_publication()` pipeline as EPUB!
}
```

### Step 2.3: Embedded Font Normalization (De-obfuscation + WOFF / WOFF2)

Headers: `book/core/font_obfuscation.h`, `book/core/font_woff.h`

Before passing embedded EPUB fonts to `TextEngine` or your platform canvas:

```cpp
#include "book/core/font_obfuscation.h"
#include "book/core/font_woff.h"

// 1. De-obfuscate in place if listed in META-INF/encryption.xml
bookcore::fonts::transform_obfuscated_font(font_bytes, algorithm, identifier);

// 2. Decode WOFF 1.0 -> SFNT (TTF/OTF)
std::size_t sfnt_size = bookcore::fonts::woff_decoded_size(font_bytes);
std::vector<std::uint8_t> sfnt(sfnt_size);
bookcore::fonts::decode_woff(font_bytes, sfnt);

// Or decode WOFF 2.0 -> SFNT/TTC
std::vector<std::uint8_t> sfnt2 = bookcore::fonts::decode_woff2(font_bytes);
```

### Step 2.4: Lay Out a Chapter into a Continuous `Scene`

Header: `book/core/html_document.h`

Subclass `bookcore::html::Platform` (implementing `font_face`, `font`, `measure`, `resolve`, `read_css`, and `image_size`; production hosts also override `shape` using `book/core/text_engine.h` for HarfBuzz/FreeType exact glyph runs):

```cpp
#include "book/core/html_document.h"

const bookcore::html::Scene scene = bookcore::html::layout(
    chapter_xhtml,
    chapter_href,
    viewport_width_css_px,
    viewport_height_css_px,
    my_platform,
    /*reader_styles=*/"body { line-height: 1.7; }",
    pub.metadata.language);
```

For fast first-page display on very long chapters, use `bookcore::html::layout_staged(...)`, which fires a `preview_ready(const Scene&)` callback as soon as the visible viewport prefix is painted while the authoritative full chapter finishes.

### Step 2.5: Paginate & Compose Physical Pages

Header: `book/core/html_pagination.h`

`BookCore` slices the immutable continuous `Scene` into physical pages **without reshaping text or cloning draw commands**:

```cpp
#include "book/core/html_pagination.h"

bookcore::html::PaginationConfig cfg;
cfg.viewport_height = viewport_height_css_px;
cfg.inset_top = 16.0f;
cfg.inset_bottom = 16.0f;

// 1. Compute all page slices for the chapter
std::vector<bookcore::html::PageSlice> pages =
    bookcore::html::paginate_continuous_scene(scene, cfg);

// 2. Compose page `i` into ordered clip/translate fragments (body + repeated table headers + footnotes)
bookcore::html::PageComposition page =
    bookcore::html::compose_page(scene, pages[i], cfg);
```

For continuous-scroll readers that also support tap-to-page stepping, construct `bookcore::html::ContinuousPageStepIndex(scene)` once and call `.step(current_top, PageStepDirection::Forward, cfg)` in `O(log n)`.

### Step 2.6: Paint the Display List on Your Native Canvas

Your platform renderer (Android Canvas, Skia, CoreGraphics, Direct2D, or HTML5 Canvas) replays `scene.commands` through each fragment in `page.fragments`:

```cpp
// Pseudocode for your host canvas presenter
canvas.save();
canvas.clipRect(page.content_clip);

for (const auto& frag : page.fragments) {
    canvas.save();
    canvas.clipRect(frag.destination);
    canvas.translate(frag.destination.x - frag.source.x,
                     frag.destination.y - frag.source.y);

    for (const auto& cmd : scene.commands) {
        // Optional cull: skip commands whose cmd.box does not intersect frag.source
        switch (cmd.kind) {
            case bookcore::html::CommandKind::Text:
                // Prefer cmd.shaped_text (exact HarfBuzz glyph IDs & positions) if present,
                // drawn at (cmd.text_x + cmd.text_offset_x, cmd.text_baseline).
                // Fall back to cmd.text with cmd.font otherwise.
                break;
            case bookcore::html::CommandKind::Fill:
                // Fill rectangle cmd.box with ARGB cmd.color.
                break;
            case bookcore::html::CommandKind::Image:
                // Draw decoded image referenced by cmd.text into cmd.box.
                // When cmd.text is a key in scene.svgs, the picture is written into the book's text:
                // a source starting with "data:" yields its file through data_url_bytes
                // (book/core/embedded_image.h); any other source is an SVG document.
                // The same applies to ImageSlice.
                break;
            case bookcore::html::CommandKind::Svg:
                // Rasterize SVG from scene.svgs using book/core/svg.h into cmd.box.
                break;
            case bookcore::html::CommandKind::FillPath:
            case bookcore::html::CommandKind::StrokePath:
            case bookcore::html::CommandKind::ClipPath:
                // Walk cmd.path stream: 0=move(x,y), 1=line(x,y), 2=cubic(cx1,cy1,cx2,cy2,x,y), 3=close.
                break;
            case bookcore::html::CommandKind::Clip:
                // Push clip rectangle cmd.box.
                break;
            case bookcore::html::CommandKind::Restore:
                // Pop clip state.
                break;
            default:
                // Gradients, shadows, opacity groups, text decorations.
                break;
        }
    }
    canvas.restore();
}
canvas.restore();
```

---

## 3. Text Selection, Search & Portable Annotations

Header: `book/core/html_interaction.h`

Build an immutable `SceneTextIndex` and `SceneInteractionIndex` once per laid-out `Scene`:

```cpp
#include "book/core/html_interaction.h"

bookcore::html::SceneTextIndex text_idx(scene);
bookcore::html::SceneInteractionIndex ui_idx(scene);

// 1. Hit-test a tap/long-press in continuous scene coordinates
if (auto hit = text_idx.hit_test(tap_x, tap_y, /*max_distance=*/24.0f)) {
    auto word = text_idx.word_range(hit->cluster_begin, hit->cluster_end);
    if (word) {
        std::string phrase = text_idx.selected_text(word->start, word->end);
        auto boxes = text_idx.selection_geometry(word->start, word->end);

        // 2. Capture a durable selector that survives font/viewport reflow & DOM changes
        if (auto sel = text_idx.capture_selector(*word)) {
            std::vector<std::uint8_t> bytes =
                bookcore::html::serialize_text_quote_selector(*sel);
            // Store `bytes` in SQLite or sync to cloud...

            // 3. Later, restore on any device / screen size:
            auto restored = bookcore::html::deserialize_text_quote_selector(bytes);
            if (restored) {
                const auto result = text_idx.resolve_selector_detailed(*restored);
                if (result.resolution) {
                    const auto& range = result.resolution->range;
                    auto highlights = text_idx.selection_geometry(range.start, range.end);
                } else if (result.status == bookcore::html::TextQuoteStatus::Ambiguous) {
                    // Keep the original selector and ask the reader to confirm the passage.
                } else {
                    // Target missing. Keep the note available without painting a highlight.
                }
            }
        }
    }
}

// 4. Full-text search in the chapter
auto results = text_idx.find_text("universal truth");

// 5. Link & fragment anchor lookup
if (auto link = ui_idx.hit_test_link(tap_x, tap_y)) { /* navigate to link->href */ }
if (auto target = ui_idx.element_anchor("chapter-2")) { /* scroll to target->bounds.y */ }
```

Reuse the index for a chapter's annotations. BQA1 storage remains compatible.
The original `resolve_selector` returns `std::nullopt` for both ambiguous and
missing targets. Keep the book and spine identifiers with the selector.
An identical passage at the same address with identical saved context can
still satisfy the fast path. See [restoring annotations](../book-core/README.md#restoring-annotations-after-edits).

---

## 4. Offline Dictionaries (`dictionary-core`)

Header: `dictionary/core/mdict.h`

```cpp
#include "dictionary/core/mdict.h"

std::string error;
auto dict = dictionary::core::Mdict::open("/path/to/oxford.mdx", &error);
if (dict) {
    const std::string word = "serendipity";
    std::span<const std::uint8_t> encoded(
        reinterpret_cast<const std::uint8_t*>(word.data()), word.size());

    std::int64_t pos = dict->lookup(encoded, word, /*strict=*/true, &error);
    if (pos >= 0) {
        std::vector<std::uint8_t> record_bytes;
        if (dict->record_at(static_cast<std::uint64_t>(pos), record_bytes, &error)) {
            // Transcode `record_bytes` using `dict->metadata().encoding` at the host boundary.
        }
    }
}
```

> Use the same `Mdict` class to open `.mdd` companion files and fetch images, CSS, or audio blobs by resource key.

---

## 5. Cross-Platform Sync Merge (`reader-domain`)

Header: `reader/domain/record_merge.h`

### C++20 API

```cpp
#include "reader/domain/record_merge.h"

std::string merged = reader::domain::merge_record(
    base_json_or_nullopt, local_json_or_nullopt, remote_json);
```

### C ABI (for Swift, Kotlin/JNI, HarmonyOS N-API, WebAssembly)

```c
#include "reader/domain/record_merge.h"

char* merged = NULL;
char* error = NULL;
int rc = reader_domain_merge_record(base_json, local_json, remote_json, &merged, &error);
if (rc == 0) {
    // Use `merged`
    reader_domain_free(merged);
} else {
    // Handle `error`
    reader_domain_free(error);
}
```

---

## 6. Cross-Platform Compilation & Prebuilt Packaging

### Android NDK (with 16 KB ELF Page Alignment)

```bash
cmake -S . -B build-android-arm64 \
  -DCMAKE_TOOLCHAIN_FILE="$ANDROID_NDK_HOME/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI=arm64-v8a \
  -DANDROID_PLATFORM=android-26 \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_SHARED_LINKER_FLAGS="-Wl,-z,max-page-size=16384"
cmake --build build-android-arm64 -j
```

### iOS / macOS

```bash
cmake -S . -B build-ios \
  -DCMAKE_SYSTEM_NAME=iOS \
  -DCMAKE_OSX_ARCHITECTURES=arm64 \
  -DCMAKE_OSX_DEPLOYMENT_TARGET=15.0 \
  -DCMAKE_BUILD_TYPE=Release
cmake --build build-ios -j
```

### WebAssembly (Emscripten)

```bash
emcmake cmake -S . -B build-wasm \
  -DCMAKE_BUILD_TYPE=Release \
  -DREADER_CORE_BUILD_DICTIONARY=OFF
cmake --build build-wasm -j
```

### Packaging Multi-ABI Prebuilt Archives

After building each slice for a release tag, package static libraries, public headers, licenses, and `ReaderCoreBinary.cmake`:

```bash
python3 packaging/stage-native.py android ./slices ./dist-android \
  --scope @myorg \
  --strip "$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/darwin-x86_64/bin/llvm-strip"
```

Downstream CMake projects can then simply `include(path/to/dist-android/ReaderCoreBinary.cmake)` and link `book_core`, `dictionary_core`, and `reader_domain`.

---

## 7. Unified Layout Entry & Cross-Language C ABI

### 7.1 Chapter Layout (C++)

Header: `book/core/reader.h`

There is one layout engine. `bookcore::reader::layout` handles horizontal and vertical text, formulas, columns, tables, floats and fixed layout. With `Options::continuous` it returns one uninterrupted surface for scrolling, otherwise every page fills the given height.

- Content that cannot be laid out as styled keeps its text, links, images and anchors, and is reported in `Diagnostics::items`. It never makes a chapter fail to open.
- Invalid arguments, limits and cancellation propagate to the caller.

Supply fonts with `Options::font_supply`, which returns a `FontSupply`: available faces, `pending` ranges (still loading) and `missing` ranges (confirmed unavailable). While anything is pending, `Diagnostics::needs_fonts` is set and the result is provisional: do not publish it as confirmed, cache it or save continuation checkpoints, and lay out again once fonts arrive. The preview callback does not receive provisional scenes. The simpler `Options::fonts` callback returns the faces alone.

`Diagnostics::items` holds structured `html::LayoutDiagnostic` entries (`layout_diagnostics.h`): a stable code, the handling, a subject (CSS property, element or `U+` ranges) and the UTF-8 source range when known. Match codes, never message text.

```cpp
#include "book/core/reader.h"

bookcore::reader::Options options;
options.font_supply = [&](uint32_t font, const bookcore::html::Scene& text) {
    bookcore::html::FontSupply supply;
    supply.fonts = host_fonts(font, text);   // faces available now
    supply.pending = host_loading_ranges();  // e.g. {{0x4E00, 0x9FFF}}
    return supply;
};
auto page = bookcore::reader::layout(chapter_xhtml, "OEBPS/ch01.xhtml", width, height, platform, options);
if (page.diagnostics.needs_fonts) {
    // Display only; reload when page.diagnostics.pending_fonts are available.
}
```

Selection, search and annotation migration need DOM text, not layout: use `html::extract_text_nodes(source, path, platform)`, which parses and styles the chapter without box layout and returns the same `TextNode` list as `Scene::text_nodes`.

### 7.2 Minimal Versioned C ABI (Swift / Kotlin / ArkTS / Rust / WASM)

Header: `book/core/reader_core_c.h` (`RC_ABI_VERSION == 2`)

On layout failure the output session is cleared. Invalid arguments return `RC_ERR_INVALID_ARG`, exceeded budgets return `RC_ERR_LIMIT`, and failed resource lookups return `RC_ERR_NOT_FOUND`. Content that cannot be laid out as styled is shown as plain content and listed in the diagnostics.

ABI 2 (`RC_FEATURE_LAYOUT_DIAGNOSTICS`) adds `rc_layout_create_v2`, which takes an optional `rc_diagnostic_sink_t`. Its `report` callback receives every structured diagnostic synchronously before the call returns, with the UTF-8 source range of the element when known. Pointers in `rc_diagnostic_t` are valid only during the callback. Signatures, status codes and the no-session-on-failure rule of the earlier functions are unchanged.

The C ABI exposes opaque handles, an in-memory FreeType/HarfBuzz font bundle (`rc_font_bundle_t`), and exception-safe `rc_status_t` error reporting for direct FFI bindings without implementing a C++ `Platform` subclass:

```c
#include "book/core/reader_core_c.h"

rc_font_bundle_t* fonts = rc_font_bundle_create();
rc_font_bundle_add_memory(fonts, font_bytes, font_len, "MainFont", err, sizeof(err));

rc_layout_options_t opt = rc_layout_options_default(390.0f, 844.0f);
rc_layout_session_t* session = NULL;
if (rc_layout_create(xhtml, xhtml_len, "ch01.xhtml", fonts, &opt, &session, err, sizeof(err)) == RC_OK) {
    size_t pages = rc_layout_page_count(session);
    // Serialize Scene Cache, search text, capture & verify durable TextQuoteSelectors
    rc_layout_destroy(session);
}
rc_font_bundle_destroy(fonts);
```

ABI 1 adds the capability bit `rc_features() & RC_FEATURE_FONT_STYLES`. When linking against an SDK with the new symbol, register additional faces before creating the layout, for example
```c
rc_status_t status = rc_font_bundle_add_face(fonts, bold_bytes, bold_len,
    "MainFont-Bold", "MainFont", 700, 0, err, sizeof(err));
```
Check every registration result. Supply a unique source, nonempty family, weight 1–1000 and italic flag 0 or 1. Selection and glyph fallback follow CSS family order (ASCII case folding), italic match, nearest weight and finally registration order. The legacy API uses a supplied nonempty name for both source and family with weight 400 upright. Duplicate sources now fail. Each bundle accepts up to 64 faces, 32 MiB per face and 128 MiB total. Hosts must register embedded fonts themselves.

C++ hosts can derive from [NativeTextPlatform](../book-core/include/book/core/html_native_text.h), implement resource access and font selection, and pass ordered faces to `register_style` (4096 registrations per instance).

Use `rc_layout_create` for self-contained chapters. It does no file I/O and can ignore external styles. For EPUB, pass an `rc_resources_t` pointer after options to `rc_layout_create_with_resources`. Set `struct_size = sizeof(rc_resources_t)`. Resolve relative paths within the book using `resolve`, then supply CSS and intrinsic dimensions through `read_css` and `image_size`. Restrict access to trusted book resources. All callbacks are synchronous and must never throw. Keep returned strings valid until the next callback or the end of layout. Failed resource lookups return `RC_ERR_NOT_FOUND`. See the [C11 test](../book-core/tests/reader_core_c_test.c).


---

## 8. Licensing Checklist Before Shipping

- **Open-Source Apps / Services**: Comply with **GNU AGPL v3.0** ([`LICENSE`](../LICENSE)) and preserve upstream notices in [`THIRD_PARTY_NOTICES.md`](../THIRD_PARTY_NOTICES.md).
- **Proprietary / Closed-Source Apps & Hardware**: Obtain a **Commercial License** ([`COMMERCIAL_LICENSE.md`](../COMMERCIAL_LICENSE.md), email `feedback@answer.ac.cn`). Note that `libmobi` (`bookcore_mobi`) remains under LGPL-3.0-or-later—see `COMMERCIAL_LICENSE.md` for details.
