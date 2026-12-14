# Third-Party Notices

`ReaderCore` bundles the following third-party open-source libraries and linguistic data files. Each component remains governed by its respective upstream license. Full license texts are preserved under each component's directory.

## Summary Table

| Component | Path | Version / Commit | License | Upstream |
|---|---|---|---|---|
| **litehtml** | `book-core/third_party/litehtml` | `v0.10` (`9bc84b8`) | BSD-3-Clause | https://github.com/litehtml/litehtml |
| **gumbo-parser** (in litehtml) | `book-core/third_party/litehtml/src/gumbo` | Bundled with litehtml | Apache-2.0 | https://github.com/google/gumbo-parser |
| **FreeType** | `book-core/third_party/freetype` | `2.14.3` (`VER-2-14-3`) | FTL (FreeType License) / GPL-2.0-or-later (FTL selected) | https://freetype.org |
| **HarfBuzz** | `book-core/third_party/harfbuzz` | `14.5.0` | Old MIT | https://github.com/harfbuzz/harfbuzz |
| **SheenBidi** | `book-core/third_party/sheenbidi` | `3.0.0` (`v3.0.0`) | Apache-2.0 | https://github.com/Tehreer/SheenBidi |
| **libunibreak** | `book-core/third_party/libunibreak` | `8.0` (`libunibreak_8_0`) | Zlib License (+ Unicode License for UCD tables) | https://github.com/adah1972/libunibreak |
| **LunaSVG** | `book-core/third_party/lunasvg` | `3.5.0` (`83c58df`) | MIT | https://github.com/sammycage/lunasvg |
| **PlutoVG** (in LunaSVG) | `book-core/third_party/lunasvg/plutovg` | `1.3.1` | MIT (+ FTL-derived raster/stroker & MIT/PD stb headers) | https://github.com/sammycage/plutovg |
| **WOFF2** | `book-core/third_party/woff2` | `fb9c337` | MIT | https://github.com/google/woff2 |
| **Brotli** | `book-core/third_party/brotli` | `1.2.0` (`028fb5a`) | MIT | https://github.com/google/brotli |
| **zlib** | `book-core/third_party/zlib` | `1.3.2` (`v1.3.2`) | Zlib License | https://github.com/madler/zlib |
| **libmobi** | `book-core/third_party/libmobi` | Upstream snapshot (with bundled `miniz`) | **LGPL-3.0-or-later** (`COPYING.LESSER`) | https://github.com/bfabiszewski/libmobi |
| **lzokay** | `dictionary-core/third_party/lzokay` | Upstream snapshot | MIT | https://github.com/AxioDL/lzokay |
| **hyph-utf8 (`en-us`)** | `book-core/data/hyphenation/en-us` | CTAN `2026-02-21` | Permissive Notice (Gerard D. C. Kuiken) | https://ctan.org/pkg/hyph-utf8 |

---

## Important Attribution & Compliance Notes

### FreeType (FTL)
Portions of this software are copyright (c) 2026 The FreeType Project (www.freetype.org). All rights reserved.
`ReaderCore` uses FreeType under the **FreeType License (FTL)** (`book-core/third_party/freetype/docs/FTL.TXT`), which is compatible with both AGPL-3.0 and commercial distribution provided FreeType is credited in product documentation.

### libmobi (LGPL-3.0-or-later)
`book-core/third_party/libmobi` is copyright (c) 2014-2022 Bartek Fabiszewski and is licensed under the **GNU Lesser General Public License, version 3 or later** (see `book-core/third_party/libmobi/COPYING.LESSER`).
- Under `ReaderCore`'s open-source **AGPL-3.0** license, `libmobi` is fully compatible.
- Under a **Commercial License**, `libmobi` remains governed by LGPL-3.0-or-later; see [`COMMERCIAL_LICENSE.md`](./COMMERCIAL_LICENSE.md) for compliance details.

### Local Integration Patches
Detailed SHA-256 checksums and descriptions of all local integration patches applied to `litehtml`, `libunibreak`, `woff2`, and `lunasvg`/`plutovg` are maintained in [`book-core/third_party/README.md`](./book-core/third_party/README.md).
