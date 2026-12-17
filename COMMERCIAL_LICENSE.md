# Commercial Licensing for ReaderCore (BookCore / DictionaryCore / ReaderDomain)

Copyright (c) 2024-2026 Hefei Answer Zhiqi Network Technology Co., Ltd. (AnswerWise). All rights reserved.

`ReaderCore` is dual-licensed under the following two options:

1. **Open-Source License — GNU Affero General Public License v3.0 (AGPL-3.0)**
   Available free of charge under the terms of [`LICENSE`](./LICENSE).
2. **Commercial License**
   Available for organizations and developers who wish to embed `ReaderCore` inside proprietary, closed-source applications, hardware devices, SDKs, or commercial services without being subject to the copyleft and source-disclosure obligations of AGPL-3.0.

---

## When Do You Need a Commercial License?

Under **AGPL-3.0**, you may freely use, study, modify, and distribute `ReaderCore` provided that:

- Any distributed application or library combining with or derived from `ReaderCore` is also released under AGPL-3.0 with complete corresponding source code; and
- Any network service or web application (including WebAssembly / server-side rendering deployments) using a modified version of `ReaderCore` makes its corresponding source code available to remote users as required by AGPL-3.0 Section 13.

You should obtain a **Commercial License** if you want to:

- Embed `ReaderCore` (`book-core`, `dictionary-core`, or `reader-domain`) into a **closed-source mobile, desktop, web (WASM), or e-ink reading application** (App Store, Google Play, HarmonyOS AppGallery, Windows/macOS/Linux, or OEM e-reader firmware);
- Distribute commercial SDKs or white-label reading solutions incorporating `ReaderCore`;
- Operate a proprietary SaaS, cloud reader, or digital publishing platform without disclosing your proprietary application source code; or
- Receive commercial support, priority bug fixes, custom format/typography engineering, or contractual indemnification.

---

## Commercial Licensing Scope & Third-Party Components

A Commercial License granted by **Hefei Answer Zhiqi Network Technology Co., Ltd.** covers all original code authored by AnswerWise in `ReaderCore` (`book-core`, `dictionary-core`, `reader-domain`, `conformance`, and `packaging`).

Bundled third-party components retain their own upstream licenses (see [`THIRD_PARTY_NOTICES.md`](./THIRD_PARTY_NOTICES.md)):

- **Permissive third-party dependencies** (`litehtml`, `gumbo`, `libunibreak`, `FreeType` under FTL, `HarfBuzz`, `SheenBidi`, `LunaSVG`, `PlutoVG`, `WOFF2`, `Brotli`, `zlib`, and `lzokay`) allow proprietary commercial distribution subject to preserving their copyright and attribution notices.
- **Hyphenation data** from `hyph-utf8` carries separate notices for US English, German (1996), French, Spanish, Italian and Portuguese. The [data inventory](./book-core/data/hyphenation/README.md) links each language's terms and notice. Native packages include these notices in `licenses/book-core/data/hyphenation/<tag>/LICENSE.txt`.
- **LGPL-3.0-or-later component (`libmobi`)**: The Kindle MOBI/AZW/AZW3 parser in `book-core/third_party/libmobi` (`bookcore_mobi`) is licensed under the **GNU Lesser General Public License v3.0 or later** and is **not** re-licensed under AnswerWise's Commercial License. Commercial licensees distributing applications that include `libmobi` must comply with the LGPL-3.0 terms for `libmobi` (such as dynamic linking or providing relinkable object files where applicable), or request a `libmobi`-free build configuration if Kindle legacy format support is not required.

---

## How to Obtain a Commercial License

Please contact our licensing team with a brief description of your product, target platforms (Android, iOS, HarmonyOS, Web/WASM, Desktop, or Embedded/E-Ink), and expected distribution scale:

- **Email**: [feedback@answer.ac.cn](mailto:feedback@answer.ac.cn)
- **Subject**: `[ReaderCore Commercial License] <Company / Product Name>`
- **Website**: https://reader.answer.ac.cn

We offer flexible commercial tiers tailored for indie developers, startups, enterprise publishing platforms, and e-ink hardware OEMs.
