# ReaderCore

最新版本：[v3.0.1](https://github.com/answerwisedev/ReaderCore/releases/tag/v3.0.1) 全端同步发布（覆盖 Apple iOS/macOS/Mac Catalyst、Android、HarmonyOS 与 WebAssembly）。单一排版引擎（C ABI 2，场景缓存版本 38），新增 `calc()`、`object-fit` 及表格图片、浮动块、行内盒与小屏边距修复。

[3.0 SDK 下载与示例](examples/sdk/README.md) · **[在线 WASM 试玩](https://answerwisedev.github.io/ReaderCore/)**

**可移植、无 WebView 的 C++20 电子书排版、分页、文字塑形、词典与同步域引擎。**

[English](./README.md) | 简体中文 · **[开发者接入指南](./docs/USAGE_zh.md)** · **[可运行示例](./examples/quickstart_demo.cpp)** · **[参考渲染器](./examples/render/README.md)** · [2.0 技术规划](docs/ROADMAP_zh.md) · [开发交接](docs/HANDOFF_zh.md)

[实验性分页排版](./conformance/experiments/pages.md)和[两本可复现的 EPUB 样书](./conformance/experiments/README.md)覆盖日文竖排、跨列选择、分页恢复、长脚注和整页插图。新路径由参考渲染器显式启用。[图文样书和离线预览](./conformance/illustrated/README.md)展示了文字绕图、图注随图移页和逐页续排。[表格样书](./conformance/tables/README.md)展示了重复表头、合并单元格和跨页选取长行文字。[脚注样书](./conformance/footnotes/README.md)可以对照页底脚注与连续滚动，验证回链、跨页选区和字号变化后的批注定位。

[标题测试](./conformance/headings/README.md)和[对页样书](./conformance/sides/README.md)可用于检查标题与正文的连排、章节起始页和 EPUB 翻页方向。
[分栏对照](./conformance/columns/README.md)可离线比较顺序填充和逐页均衡，查看中文图文绕排与脚注、英文长表格续排和日文竖排。
[中日文竖排样页](./conformance/vertical/README.md)展示日期和编号的纵中横、分组注音和连续标点间距，并提供与 Chromium、WebKit 的离线对照。
[数学样书](./conformance/math/README.md)展示横排如何处理 MathML，可切换字号和分栏，追踪同一条公式在重排后的位置。
[固定版式样书](./conformance/fixed/README.md)展示跨越左右两页的全景插图。切换到单页后，可按原文位置找回同一句话。
[导航样书](./conformance/navigation/README.md)可在不同字号和视口下检查目录、正文入口和原书页码的跳转位置。
[朗读样书](./conformance/reading/README.md)展示文字、图片说明与书页高亮的对应关系，可独立开关脚注和注音。
[音文同步样书](./conformance/overlays/README.md)内置 47.5 秒英文旁白，可在播放中跳段、换字号，观察原文高亮和自动翻页。

[![CI](https://github.com/answerwisedev/ReaderCore/actions/workflows/ci.yml/badge.svg)](https://github.com/answerwisedev/ReaderCore/actions/workflows/ci.yml)
[![C++20](https://img.shields.io/badge/C%2B%2B-20-blue.svg)](https://en.cppreference.com/w/cpp/20)
[![CMake](https://img.shields.io/badge/CMake-3.22%2B-064F8C.svg)](https://cmake.org/)
[![License: AGPL v3](https://img.shields.io/badge/License-AGPL%20v3-blue.svg)](./LICENSE)
[![Commercial License](https://img.shields.io/badge/License-Commercial-brightgreen.svg)](./COMMERCIAL_LICENSE.md)

<p align="center">
  <a href="https://reader.answer.ac.cn">
    <img src="./docs/assets/showcase-hero.png" alt="ReaderCore 与 LeafRead 能力展示：复杂排版（表格/Ruby/SVG/脚注）、快捷划词标注工具栏与翻译/MDX词典、EPUB 3 内嵌音视频与朗读、共读小组与三方同步" width="100%" />
  </a>
</p>

| 复杂排版引擎 | 精细标注、工具栏与 MDX | EPUB 3 音视频媒体 | 好友共读与三方同步 |
|---|---|---|---|
| CSS 折叠边框表格（重复 `thead`/`tfoot`）、水平 **Ruby 注音**、**内联矢量 SVG**（`LunaSVG`）、**页底自动脚注**、渐变阴影与 CJK 标点挤压 | 跨版式可移植 `TextQuoteSelector` 锚点、4 种标注样式（**高亮/下划线/波浪线/删除线**）、全文搜索、**MDX/MDD 离线词典**与划词翻译 | 原位解析内嵌 **`<audio>` / `<video>`** `MediaRegion` 及多 `<source>` 回退，无缝衔接后台朗读与听书 | 纯 C++20 `reader-domain` 三方 JSON 合并与 C ABI，支撑 **[LeafRead](https://reader.answer.ac.cn)** 五端共读小组与实时进度同步 |

<p align="center">
  <img src="./docs/assets/foldable-spread.png" alt="折叠屏双页阅读界面示意图" width="100%" />
</p>

> **双页阅读**　BookCore 在重排时处理左右页起始规则。固定版式 EPUB 可按阅读顺序组合双页，点击时定位到原书页，跨页选择时分别返回两页原文。客户端负责划定避开折痕的显示区域和绘制翻页动画。

`ReaderCore` 是跨平台阅读器 **[LeafRead（答案阅读）](https://reader.answer.ac.cn)** 在 **Android、iOS、macOS、HarmonyOS 与 Web（WebAssembly）** 五端共享的单一原生内核源码。它负责电子书与离线词典解析、确定性 HTML/CSS 排版与分页、多语言文字塑形，并输出平台无关的显示列表——**不依赖 WebView、不执行 JavaScript、不包含任何界面/网络/存储/账号逻辑**。

---

## 旗舰应用展示

想直接体验 `ReaderCore` 在真实生产环境中的排版与渲染效果？欢迎体验基于 `BookCore`、`DictionaryCore` 与 `ReaderDomain` 构建的跨端阅读器 **LeafRead（答案阅读）**：

- **官网**：[reader.answer.ac.cn](https://reader.answer.ac.cn)
- **Android**：[在 Google Play 下载 LeafRead](https://play.google.com/store/apps/details?id=ac.answer.reader)（`ac.answer.reader`）
- **iOS / iPadOS**：[在 App Store 下载答案阅读](https://apps.apple.com/cn/app/id6827559995)
- **覆盖平台**：Android · iOS · HarmonyOS · Web（WASM）

> **Open-Core 策略说明**：`ReaderCore` 核心引擎以 **AGPL-3.0 + 商业双许可** 开源；LeafRead 各端客户端应用与云同步后端保持闭源商业发行。

---

## 架构与模块划分

`ReaderCore` 坚持极致的内核边界：界面、平台 API、网络、本地存储与账号体系均不进入内核。

| 模块 | 职责 | 依赖 |
|---|---|---|
| [`book-core`](./book-core/README.md) | 书籍解析（EPUB 2/3、Kindle MOBI/AZW/AZW3、TXT）、HTML/CSS 排版、确定性分页、文本锚点、命中测试、内联 SVG 光栅化与平台无关显示列表。 | 自包含第三方 C/C++ 库（`litehtml`、`HarfBuzz`、`FreeType`、`SheenBidi`、`libunibreak`、`LunaSVG`、`WOFF2`/`Brotli`、`zlib`、`libmobi`）。 |
| [`dictionary-core`](./dictionary-core/README.md) | 独立的 **MDX / MDD** 离线词典解析与查词引擎（加密索引解码、Zlib/LZO1X 解压、二分查找与资源提取）。 | 内置 `lzokay` + 系统 `zlib`，不依赖 `book-core`。 |
| [`reader-domain`](./reader-domain/README.md) | 无 UI 的共享阅读业务逻辑（当前提供阅读同步记录三方合并参考实现，同时暴露 C++20 与 `extern "C"` ABI）。 | **仅依赖 C++20 标准库**。 |
| [`conformance`](./conformance/README.md) | 各端共用的 JSON 一致性测试数据集与校验脚本，保障 Android、iOS、鸿蒙与 Web 行为逐字节一致。 | JSON 用例 + Python/Node 校验器。 |

---

## 核心技术特性

- **多格式书籍解析与规范化**：
  - **EPUB 2 / 3**（`book/core/epub_publication.h`）：带严格内存/节点上限的 XML/OPF/目录解析、规范化相对路径、manifest fallback 链解析、封面发现与无损元数据编辑。
  - **Kindle MOBI / AZW / AZW3**（`book/core/mobi_publication.h`）：直接重建为 `BookCore` 持久化出版物目录，无需生成中间 `.epub` 压缩包，保持确定性 spine/资源 ID 以复用进度与笔记锚点。
  - **字体规范化管线**（`font_obfuscation.h`、`font_woff.h`）：支持 IDPF 与 Adobe EPUB 字体去混淆，以及 WOFF 1.0 / WOFF 2.0 到标准 SFNT 缓冲区的安全解码。
- **无 WebView 的书籍级排版与分页**：
  - 连续场景到物理页的零重塑切片组合（`html_pagination.h`），支持跨页表格 `thead`/`tfoot` 重复与合并边框修复、EPUB 脚注自动提升至引用页底部、多栏与 Flex 合法分页边界，以及 `O(log n)` 实时翻页步进。
  - 可排版行内公式和独立成行的公式，支持 MathML 上下标、分式、根式和矩阵。[公式导航接口](./book-core/include/book/core/html_math.h)可定位分子、分母等组成部分及其原文。
- **跨平台一致的排版与多语种塑形**：
  - 集成 `HarfBuzz` + `FreeType` + `SheenBidi`（UAX #9 双向文本）+ `libunibreak`（Unicode 17.0 断行与字素簇）+ 英文 Liang 连字符断词（`hyph-utf8`），支持水平 Ruby 注音、独立 `text-decoration` 源盒及字素级字体回退。
  - 启用 `hyphens: auto` 后，引擎读取最近一层 `lang` 或 `xml:lang` 声明，按主语言标签选择[内置 Liang 断词表](./book-core/data/hyphenation/README.md)，支持段内切换语言。英语统一采用美式拼写，德语采用 1996 年拼写规则，法语、西班牙语、意大利语各用一张表，巴西与葡萄牙的葡语共用一张表。文档未标明语言时回退到出版物语言，语言未知或缺少对应断词表时不自动断词。默认的 `hyphens: manual` 保留作者指定的软连字符（U+00AD）断点。
- **离线词典与同步域**：
  - `dictionary-core` 支持 MDX 词条与 MDD 二进制多媒体资源提取，将字符集转码留在宿主边界以保证 UTF-8/UTF-16/GB 词典排序正确。
  - `reader-domain` 提供经过 5,000+ 随机差分测试验证的三方合并引擎。

---

## 本机构建与测试

需要 **CMake 3.22.1+**、支持 **C++20** 的编译器以及系统 `zlib`（非 Android 平台供 `dictionary-core` 使用）。

```bash
# 从 GitHub 克隆（国内也可从 CNB 镜像克隆：https://cnb.cool/answer/ReaderCore.git）
git clone https://github.com/answerwisedev/ReaderCore.git
cd ReaderCore

cmake -S . -B build \
  -DREADER_CORE_BUILD_TESTS=ON \
  -DREADER_CORE_BUILD_EXAMPLES=ON \
  -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure

# 运行端到端示例（EPUB 解析 + HTML 排版 + 分页 + 锚点 + 三方同步合并）：
./build/examples/reader_core_quickstart_demo

# 直接渲染含浮图与图注的样章，同时导出原文锚点和选区
./build/examples/reader-render conformance/layout/tidepool.xhtml \
  --highlight "A borrowed house" --output build/page.png --json build/layout.json

# 生成数学 EPUB 样书和离线预览，打开 build/math/index.html 查看
python3 conformance/math/check.py ./build/examples/reader-render --out build/math
```

示例测试使用 Python 3.9+ 标准库。[排版验收规范](conformance/README.md)关注原文、图文关系和交互，不同设备可根据屏幕与字体自然换行、分页。[构建说明](packaging/README.md)包含关闭 MOBI 提取的选项 `-DBOOKCORE_ENABLE_MOBI=OFF`。

> **完整接入与绘制文档**：请阅读 **[`docs/USAGE_zh.md`](./docs/USAGE_zh.md)**，涵盖 CMake 集成、EPUB/MOBI 加载、实现 `bookcore::html::Platform`、遍历显示列表自绘到画布、划词与可移植锚点、MDX 词典、C ABI 同步合并，以及 Android / iOS / 鸿蒙 / WebAssembly 交叉编译指引。

原生 CTest 测试可在 Linux 和 macOS 离线运行，无需移动 SDK 或模拟器。可选的浏览器对照测试单独安装依赖。

---

## 多端集成与二进制打包

客户端工程既可通过 CMake `add_subdirectory()` 直接源码集成，也可在发布 tag 上用各平台 SDK 交叉编译静态库后，使用 `packaging/stage-native.py` 与 `packaging/ReaderCoreBinary.cmake` 打包成带头文件与许可清单的版本化归档：

```bash
python3 packaging/stage-native.py <android|apple|harmony> <构建切片目录> <输出目录> \
    --strip /path/to/llvm-strip
```

原生支持切片：
- **Android**：`android-arm64-v8a`、`android-x86_64`
- **Apple**：`ios-device`、`ios-simulator`、`macos`
- **HarmonyOS**：`harmony-arm64-v8a`、`harmony-x86_64`
- **Web**：通过 Emscripten 编译为 WebAssembly 包

---

## 版本规范

`VERSION` 文件为版本号唯一来源，发布时打同名 tag（如 `v2.0.0`）：

- **补丁版本（Patch）**：修复缺陷，排版结果与公共接口保持不变。
- **次版本（Minor）**：新增能力，保持公共接口向后兼容。
- **主版本（Major）**：公共接口、显示列表线格式（scene wire）或锚点格式发生不兼容变更。

---

## 开源协议与商业双许可

`ReaderCore` 采用 **AGPL-3.0 与商业双许可模式**：

1. **开源许可（AGPL-3.0）**：在遵守 [GNU Affero General Public License v3.0](./LICENSE) 的前提下免费使用、修改与分发。
2. **商业许可（Commercial License）**：如果您希望将 `ReaderCore` 集成到闭源商业 App（App Store / Google Play / 鸿蒙等）、桌面软件、墨水屏硬件固件、商业 SDK 或闭源 SaaS 服务中，请获取商业授权。详见 **[COMMERCIAL_LICENSE.md](./COMMERCIAL_LICENSE.md)** 或联系 **[feedback@answer.ac.cn](mailto:feedback@answer.ac.cn)**。

内置第三方依赖清单及其各自许可（包括 LGPL-3.0-or-later 的 `libmobi` 与 FTL 许可的 `FreeType`）详见 **[THIRD_PARTY_NOTICES.md](./THIRD_PARTY_NOTICES.md)**。

---

## 参与贡献与安全披露

- 提交 PR 前请阅读 **[CONTRIBUTING.md](./CONTRIBUTING.md)**（包含维持双许可模式所需的贡献者授权声明）。
- 若发现解析畸形 EPUB / MOBI / 字体 / SVG / MDX 文件引发的安全漏洞，请按 **[SECURITY.md](./SECURITY.md)** 指引私下反馈。
