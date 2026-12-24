# Native packages and optional MOBI extraction

## Source builds

`BOOKCORE_ENABLE_MOBI` defaults to `ON` for the root build and standalone BookCore. Keep it enabled for clients that import MOBI, AZW or AZW3. For a build without the bundled libmobi target or the C++ extraction adapter, use a fresh directory.

```sh
cmake -S . -B build-mobi-off -DCMAKE_BUILD_TYPE=Release -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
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

The importer compares the version and revision in both manifests. Set `READER_CORE_REQUIRED_REVISION` before including the importer to pin a commit. The `payloadSha256` field covers relative names and bytes under `include/` and `licenses/`, plus `LICENSE` and `THIRD_PARTY_NOTICES.md`.

## Trying unreleased sources in a client

Build a package from the current checkout, committed or not, and point a client at it. No tag or upload is involved.

```sh
python3 packaging/build-local.py android
python3 packaging/build-local.py apple --slice ios-simulator --slice macos
python3 packaging/build-local.py harmony --slice harmony-arm64-v8a
export READER_CORE_BINARY_ROOT="$PWD/build-local/android/package"
```

The client's `cmake/ReaderCore.cmake` accepts it only through `READER_CORE_BINARY_ROOT` and prints the local revision, a digest of the sources. `build.json` has `"local": true`. Without the variable, clients keep using their pinned release.

## Local package regression check

On macOS or Linux, use the disabled build above and a separate default build. This test needs Python 3.9+, CMake 3.22.1+, C11 and C++20 compilers, `nm` and npm (optional).

```sh
cmake -S . -B build-mobi-on -DCMAKE_BUILD_TYPE=Release -DCMAKE_EXPORT_COMPILE_COMMANDS=ON -DREADER_CORE_BUILD_TESTS=ON
cmake --build build-mobi-on --parallel 4
ctest --test-dir build-mobi-on --output-on-failure
python3 packaging/test_native.py build-mobi-on build-mobi-off --npm-pack
```

The optional `--npm-pack` flag compares both offline npm tarballs against all staged files byte for byte. The test builds and runs standalone C11 and C++20 consumers. It uses native host archives under temporary slice names and calls the staging function with test metadata. It verifies symbols, headers, notices, import targets, compile definitions and consumer linking for both variants. It also exercises rejection of mixed slices, stale archives, mismatched requests and a replaced archive. It does not exercise cross-compilation, publish packages or require a release tag. The release CLI always checks the tag.

## Verify a 2.0 release archive

Run from the matching tagged checkout. For example, after staging the Apple directory, run

```sh
(cd dist/apple && npm pack --offline --ignore-scripts)
mv dist/apple/answerkit-reader-core-apple-2.0.0.tgz dist/
python3 packaging/verify-release.py dist/answerkit-reader-core-apple-2.0.0.tgz dist/apple
```

The verifier checks the tag, revision, payload digest, archive hashes, tarball contents and object architectures. Apple objects must have the expected arm64 platform load command. Android and HarmonyOS require separate link and runtime tests because both use ELF. Compare the printed SHA-256 with each downloaded release artifact. See the [standalone consumer](../examples/sdk/README.md).
