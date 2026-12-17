# Use the native ReaderCore 2.0 SDK

For Android, use [v2.0.1](https://github.com/answerwisedev/ReaderCore/releases/tag/v2.0.1) to avoid a hang when rendering SVG text with embedded fonts on Bionic. Apple and HarmonyOS remain at 2.0.0.

Download the [v2.0.0 release](https://github.com/answerwisedev/ReaderCore/releases/tag/v2.0.0) for your target and check the archive against SHA256SUMS. The npm tarball contains the headers, CMake importer, static libraries, licenses and build manifest. Use a matching C++20 toolchain. C++ consumers must rebuild on upgrades. The C ABI is version 1.

| Package | Contents | Build configuration |
| --- | --- | --- |
| @answerkit/reader-core-apple | arm64 macOS, iOS and iOS simulator | macOS 12+, iOS 15+ |
| @answerkit/reader-core-android | arm64-v8a, x86_64 | NDK 28.2, API 24 |
| @answerkit/reader-core-harmony | arm64-v8a, x86_64 | OHOS toolchain, shared libc++ |

Run from the tagged source root on Apple Silicon. Only the two example files and font fixtures are used from the checkout. The SDK comes from the extracted package. Set PACKAGE to an absolute path.

```sh
mkdir -p build-sdk/native
tar -xzf answerkit-reader-core-apple-2.0.0.tgz -C build-sdk/native
cmake -S examples/sdk -B build-sdk/host -DPACKAGE="$PWD/build-sdk/native/package" \
  -DREADER_CORE_REQUIRED_REVISION="$(git rev-parse 'v2.0.0^{commit}')"
cmake --build build-sdk/host
build-sdk/host/reader_sdk_demo conformance/experiments/fonts/FieldJP-Regular.otf \
  conformance/fonts/SourceSerif4-Regular.otf build-sdk/page.png
```

For cross builds, use a fresh build directory and the appropriate toolchain file or Apple system and sysroot options. The importer selects a slice after compiler detection. Transfer the demo and both font files to the target. The program exits nonzero on failure.

## Contract

[main.cpp](main.cpp) lays out XHTML twice using different fonts, recovers a quote, validates selection geometry, paginates and plays two pages on both a recording canvas and the default painter. The green rectangle is a clipped image fixture. Use [reader-render](../render/README.md) for EPUB files, reference rendering and JSON diagnostics.

- Check `rc_abi_version()` and required bits in `rc_features()`. Link against a package that exports all symbols used. Structs start with their byte count where specified. Initialize layout options through `rc_layout_options_default`. Never throw through C callbacks.
- The host loads font data and resolves trusted book resources. Registration copies font bytes. Layout borrows the font bundle, markup and callbacks synchronously. A completed session owns its scene. Release sessions with `rc_layout_destroy`, quotes with `rc_quote_free` and serialized bytes with `rc_free`. Copy borrowed diagnostic strings before destroying the session. Check status before reading output.
- Use `rc_scene_cache_version()` and `rc_scene_validate` for local caches. Format 36 validates the envelope and payload. Discard errors and rebuild from the book. Keep a resource revision and text anchors separately. A layout checkpoint, a scene cache and a CLI JSON report have independent versions.
- `MemoryPaintFonts` copies static faces by the same source identifiers that appear in shaped runs. Supply a custom `PaintFonts` implementation for SVG font selection, collection indexes or variable axes. Host image callbacks return premultiplied ARGB32. Keep providers alive through painting. Create a new painter per output surface. The default white raster is limited to 32 million pixels and 16384 pixels per side. Missing images appear in `warnings()`. Discard a painter after exceptions.
- `replay_page` delivers ordered state and ink commands. A custom canvas must apply both clips before the fragment translation and implement nested state, opacity, scroll clipping and viewport-fixed offsets. It receives highlights in scene coordinates. The default reflow painter handles a single scene. Hosts compose external note scenes separately. Fixed-layout sheets use `paint_fixed`.
- Font selection, book resource access, account state, storage and presentation belong to the host. Keep dictionary and synchronization dependencies separate. Binary packages include MOBI support. For builds without it see [packaging](../../packaging/README.md).
