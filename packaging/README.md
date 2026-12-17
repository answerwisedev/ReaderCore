# Native packages and optional MOBI extraction

## Source builds

`BOOKCORE_ENABLE_MOBI` defaults to `ON` for the root build and standalone BookCore. Keep it enabled for clients that import MOBI, AZW or AZW3. For a build without the bundled libmobi target or the C++ extraction adapter, use a fresh directory.

```sh
cmake -S . -B build-mobi-off -DCMAKE_BUILD_TYPE=Release \
    -DBOOKCORE_ENABLE_MOBI=OFF -DREADER_CORE_BUILD_TESTS=ON
cmake --build build-mobi-off --parallel 4
ctest --test-dir build-mobi-off --output-on-failure
```

Both the source and packaged `book_core` CMake targets export a numeric `BOOKCORE_ENABLE_MOBI` definition. Guard the include and all extraction calls with `#if`. The macro is defined as zero in the disabled configuration. Format identifiers stay stable for existing metadata.

```cpp
#if BOOKCORE_ENABLE_MOBI
#include "book/core/mobi_publication.h"
#endif
```

Disabling extraction leaves the upstream libmobi sources and notices in this source tree. The disabled native package omits the MOBI archive, adapter, header and libmobi license directory. Other components and their notices are unchanged.

## Staging a tagged release

Use separate build roots for the full and disabled variants. Build every slice with the appropriate platform toolchain and the same MOBI setting. Use single-architecture static archives as produced by CMake. The staging command expects the following directories under each build root.

| Platform | Required slices |
| --- | --- |
| android | `android-arm64-v8a`, `android-x86_64` |
| apple | `ios-device`, `ios-simulator`, `macos` |
| harmony | `harmony-arm64-v8a`, `harmony-x86_64` |

From the repository root, with the tag matching `VERSION` available locally and native inputs matching that tag, select an empty destination.

```sh
python3 packaging/stage-native.py android build/full dist/android
python3 packaging/stage-native.py android build/disabled dist/android-no-mobi --without-mobi
```

These commands only stage files. The default name is `@answerkit/reader-core-<platform>`. The disabled variant uses `@answerkit/reader-core-<platform>-no-mobi`. Changing the staging flag alone cannot convert already compiled archives. The script checks the CMake cache when present, the adapter in each core archive and the presence or absence of the companion archive.

`build.json` records the version, revision, `features.mobi` and SHA-256 of each staged archive after optional stripping. Include the package's own `ReaderCoreBinary.cmake` and link `book_core`. The importer verifies the selected slice's checksums and sets `BOOKCORE_ENABLE_MOBI` from the manifest. Set this variable before the include to require a specific variant. A mismatch fails at configure time. The checksums detect accidental swaps within a package. They do not authenticate its origin or verify the target ABI.

## Local package regression check

On macOS or Linux, use the disabled build above and a separate default build. This test needs Python 3.9+, CMake 3.22.1+, a C++20 compiler and `nm`.

```sh
cmake -S . -B build-mobi-on -DCMAKE_BUILD_TYPE=Release -DREADER_CORE_BUILD_TESTS=ON
cmake --build build-mobi-on --parallel 4
ctest --test-dir build-mobi-on --output-on-failure
python3 packaging/test_native.py build-mobi-on build-mobi-off
```

The test uses native host archives under temporary slice names and calls the staging function with test metadata. It verifies symbols, headers, notices, import targets, compile definitions and consumer linking for both variants. It also exercises rejection of mixed slices, stale archives, mismatched requests and a replaced archive. It does not exercise cross-compilation, publish packages or require a release tag. The release CLI always checks the tag.
