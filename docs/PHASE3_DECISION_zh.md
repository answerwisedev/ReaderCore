# ReaderCore 2.0 阶段 3 技术取舍报告：Rich 与 Flow 能力对照

> 独立复核见[接力验收记录](REVIEW_20261217_zh.md)。下文保留交回时的历史结论。原对照有三份缺字样本，CLI 的 auto 仅选择书写方向。回退保真度和跨端 ABI 尚未完成验收。

更新于 2026 年 12 月 17 日。本文依据[开发交接](HANDOFF_zh.md)、[技术规划](ROADMAP_zh.md)阶段 3 出口要求，使用同一批图文、表格、脚注、多语种与数学样本对既有 Rich 引擎（`litehtml` + `PaginationCursor`）与实验 Flow 引擎（`FlowCursor`）进行实测对照，并给出后续模块共用、替换与默认路径切换的工程判断。

## 一、复现环境与测量方法

- 平台：macOS 27.0 arm64（Apple C++ / CMake 4.4.4 / Python 3.9.6），Release 构建（`build-reference/examples/reader-render`）。
- 对照脚本：[`conformance/experiments/rich_vs_flow.py`](../conformance/experiments/rich_vs_flow.py)（26 份代表性 XHTML 样本，390 × 640 CSS px，覆盖图文/浮动、表格、脚注、多语种/排版、数学/内联 5 类）与 [`conformance/experiments/tail_benchmark.py`](../conformance/experiments/tail_benchmark.py)（1× / 10× 尾部扩长，10 次独立进程采样）。
- 复现命令（在 `ReaderCore/` 根目录执行）：
  ```sh
  python3 conformance/experiments/rich_vs_flow.py build-reference/examples/reader-render --out build-reference/rich-vs-flow.json
  python3 conformance/experiments/tail_benchmark.py build-reference/examples/reader-render --samples 10 --out build-reference/tail
  ```
- 区分口径：
  - **阶段输出（Rich `--preview`）**：整章连续场景构建过程中发出早期连续视口预览；页底断点、跨页脚注与浮图避让在最终分页阶段才稳定。
  - **逐页确认（Flow `--first-page` / `FlowCursor::next()`）**：直接按有限页高与列宽排出首个稳定页，后续页不再修改已确认页内容。
  - **缓存恢复（`--cache-replay` / `--resume`）**：场景序列化/反序列化（Scene Cache v36）与 Flow 断点检查点（BLF v6，当前 `layout_revision = 13`）单独计量，不与纯布局耗时混算。

## 二、Rich 与 Flow 能力矩阵对照（26 份共享样本）

状态定义：`可用`（语义、文字、图片与几何正常，无告警）、`部分`（可出图但有告警或能力降级）、`明确拒绝`（抛出明确错误退出，不静默丢字）、`静默丢内容`（成功退出但漏掉正文或媒体）、`未测`。

| 类别 | 样本 | Rich（默认横排） | Flow（`--writing-mode auto`） | Flow（`vertical-rl` / `vertical-lr`） | 关键差异与原因 |
|---|---|---|---|---|---|
| 图文/浮动 | `layout/shore` | 可用（1p） | 可用（1p） | 可用（1p） | 二者一致 |
| 图文/浮动 | `layout/float-both` | 可用（2p） | 可用（2p） | 可用（2p） | Flow 在分页阶段直接计算双侧排除区 |
| 图文/浮动 | `layout/float-clear` | 可用（2p） | 可用（2p） | 可用（3p） | 二者均支持 `clear` |
| 图文/浮动 | `layout/inline` | 可用（1p） | 可用（1p） | 可用（1p） | 行内图片基线对齐均可用 |
| 图文/浮动 | `layout/caption` | 可用（2p） | 可用（2p） | 可用（3p） | Flow 保证 `figure + figcaption` 不拆页 |
| 图文/浮动 | `layout/tidepool` | 可用（4p） | 可用（4p） | 可用（4p） | 复杂图文页均无丢字/丢图 |
| 图文/浮动 | `layout/vertical-floats` | 部分（1p，1 告警） | 可用（1p，竖排） | 可用（1p） | Rich 忽略 `writing-mode: vertical-rl` 退回横排 |
| 图文/浮动 | `illustrated/logbook` | 可用（4p） | 可用（4p） | 可用（4p） | Flow 支持跨页延后浮图与冷恢复 |
| 图文/浮动 | `publication/plate` | 可用（3p） | 可用（3p，**本轮补齐**） | 可用（3p，**本轮补齐**） | 本轮新增内联 `<svg>`（`<figure>`、独立块、浮动与行内），横竖排均完整绘制且支持冷恢复 |
| 表格 | `tables/watch` | 可用（4p） | 可用（5p） | 可用（6p，**本轮补齐**） | 本轮前竖排明确拒绝；本轮后横竖排均支持跨行跨列、重复表头、长单元格续排与冷恢复 |
| 表格 | `publication/table` | 可用（2p） | 可用（2p） | 可用（3p，**本轮补齐**） | 同上，重复表头 `node=0` 不污染复制 |
| 脚注 | `footnotes/index-cards` | 部分（2p，`footnotesInFlow=false`） | 可用（2p，`footnotesInFlow=true`） | 可用（3p） | Flow 页底/列尾直接占位并避免正文重叠 |
| 脚注 | `footnotes/rain-book` | 部分（3p，`footnotesInFlow=false`） | 可用（3p，`footnotesInFlow=true`） | 可用（3p） | Flow 支持长脚注跨页续排与浮图竞争 |
| 脚注 | `publication/notes` | 可用（1p） | 可用（1p） | 可用（1p） | 二者正文与注释完整 |
| 多语种 | `multilingual/zh-punctuation` | 可用（1p） | 可用（1p） | 可用（1p） | Flow 具备完整中文标点挤压与禁则 |
| 多语种 | `multilingual/de-language` | 可用（1p） | 可用（1p） | 可用（1p） | 共享六语种断词数据，无缺字 |
| 多语种 | `multilingual/ar-numbers` | 可用（1p） | 可用（1p） | 可用（1p，**阶段 4 补齐**） | 竖排模式按 CSS Writing Modes 3 §5.1 保持阿拉伯文连写与双向重排并顺时针侧排 |
| 多语种 | `multilingual/ja-vertical-ruby` | 部分（1p，2 告警） | 可用（1p，**本轮补齐**） | 可用（1p） | 样本在横排 `body` 内局部嵌套 `p{writing-mode:vertical-rl}`：Rich 告警并强行横排；本轮 Flow 实现单块正交书写子布局，`auto` 模式即可同页混排横排与竖排注音且零告警 |
| 排版 | `typography/hyphens` | 可用（2p） | 可用（2p） | 可用（2p） | 二者无丢字；Flow 额外支持受限段落优化（`--paragraph optimized`） |
| 排版 | `typography/languages` | 可用（3p） | 可用（4p） | 可用（4p） | 多语种混排均无缺字 |
| 排版 | `typography/press` | 可用（5p） | 可用（5p） | 可用（5p） | 出版级段落质量 |
| 排版 | `publication/paragraph` | 可用（1p） | 可用（1p） | 可用（1p） | 两端对齐均可用 |
| 排版 | `publication/repeated` | 可用（1p） | 可用（1p） | 可用（1p） | 重复句锚点准确 |
| 数学 | `math/field` | 部分（2p，1 告警） | 可用（3p） | 可用（4p，**阶段 4 补齐**） | Rich 仅支持简单行内 `<mfrac>`，其余降级平铺；Flow 现已在横排与 `vertical-rl`/`vertical-lr` 均支持行内/块级正立 Presentation MathML、冷恢复与缓存重放 |
| 数学 | `math/radicals` | 部分（1p，1 告警） | 可用（1p） | 可用（2p，**阶段 4 补齐**） | 同上 |
| 数学 | `publication/fraction` | 可用（1p） | 可用（1p） | 可用（1p，**阶段 4 补齐**） | 横竖排均可用 |

**汇总（26 份共享样本，0 项静默丢内容）：**
- **Rich**：21 可用、5 部分（2 项竖排强行退回横排、2 项 MathML 降级、脚注在分页后置拼装）、0 明确拒绝、0 静默丢内容。
- **Flow（`auto`）**：**26/26 全部可用**（含 `publication/plate` 内联 `<svg>` 图版与 `multilingual/ja-vertical-ruby` 局部正交书写）、0 部分、0 明确拒绝、0 静默丢内容。
- **Flow（`vertical-rl` / `vertical-lr`）**：**26/26 全部可用**（阶段 4 进一步补齐竖排表格、内联 `<svg>` 图版、竖排双向阿拉伯文与 3 项竖排 MathML）、0 部分、0 明确拒绝、0 静默丢内容。
- **额外实测（真实 EPUB 导航、多图图组与常见出版物块结构）**：本轮同时补齐 `<nav>`/`<ul>`/`<ol>`/`<li>`/`<dl>`/`<dt>`/`<dd>` 列表（含生成式非源文本标记、字体缺字回退与 `[hidden]` 隐藏）、`<pre>`/`<code>` 与 `white-space: pre`/`pre-wrap`/`pre-line`、多图 `<figure>`（最多 16 图整体等比缩放）及单块正交书写（横中嵌竖、竖中嵌横）；实测 `north-bank-ledger.epub`、`field-cards.epub`、`lantern-walk.epub` 全章节及 `EPUB/nav.xhtml` 在横竖排、双栏均衡与连续滚动下均零告警、零缺字且通过逐页冷恢复。
- **未测项**：任意野生 EPUB 集合（含绝对定位、正交块内嵌套多块容器、背景渐变/图片、嵌套表格、RTL 表格、表格内图片/脚注/公式、`white-space: nowrap`、外部阅读器 KOReader/Readium 同书实测、四端真机交互）。

## 三、耗时、内存与首屏稳定性实测

### 3.1 典型复杂章纯布局、首屏与缓存恢复（390 × 640，不含 `--resume` 探针开销）

| 样本 | Rich 预览 / 整章（ms） | Rich 峰值 RSS | Flow 首稳定页 / 整章（ms） | Flow 竖排整章（ms） | Flow 峰值 RSS | Scene 缓存序列化 / 恢复（字节） |
|---|---:|---:|---:|---:|---:|---|
| `illustrated/logbook` | 6.57 / 8.73 | 17.5 MiB | **3.92 / 4.19** | 4.55 | 14.5 MiB | Flow 0.32 / 0.29 ms（206 KiB） |
| `tables/watch` | 9.02 / 9.42 | 17.1 MiB | **3.86 / 4.33** | 3.92 | 15.5 MiB | Flow 0.38 / 0.33 ms（230 KiB） |
| `footnotes/rain-book` | 4.12 / 6.44 | 16.2 MiB | **4.25 / 4.33** | 3.68 | 14.1 MiB | Flow 0.35 / 0.32 ms（220 KiB） |
| `typography/press` | 4.95 / 8.73 | 18.6 MiB | **4.22 / 5.49** | 5.19 | 15.0 MiB | Flow 0.40 / 0.35 ms（259 KiB） |
| `math/field` | 4.48 / 4.68（降级） | 14.8 MiB | **2.96 / 3.16** | 明确拒绝 | 17.4 MiB | Flow 0.18 / 0.17 ms（111 KiB） |

### 3.2 十倍尾部扩长实验（`tail_benchmark.py`，10 样本，390 × 844）

| 引擎与倍率 | HTML（ms） | DOM（ms） | Styles（ms） | 首屏排版+命令 | 首屏出图 P50 / P95（ms） | 完整帧（ms） | 峰值 RSS | 首屏一致性 |
|---|---:|---:|---:|---:|---:|---:|---:|---|
| `litehtml-1x` | 0.06 | 0.24 | 0.60 | 0.76 | 3.61 / 3.72 | 6.87 | 17.3 MiB | 297 字形一致，命令数随尾部变化（267 vs 23） |
| `litehtml-10x` | 0.20 | 1.72 | 1.43 | 0.99 | 7.39 / 7.82 | 22.65 | 40.1 MiB | 同上 |
| `flow-1x` | 0.07 | 0.03 | 0.52 | 0.38 | **2.75 / 3.04** | **4.63** | **13.9 MiB** | 267 字形与命令完全一致（256 vs 256，0 像素差） |
| `flow-10x` | 0.23 | 0.08 | 0.63 | 0.41 | **3.09 / 3.35** | **7.76** | **18.7 MiB** | 同上 |

**关键观察**：
1. 尾部扩长 10 倍时，Rich 首屏耗时翻倍（3.61 → 7.39 ms）、整章耗时增至 3.3 倍（6.87 → 22.65 ms）、峰值内存升至 40.1 MiB；Flow 首稳定页仅微增 0.34 ms（2.75 → 3.09 ms），整章快 **2.9 倍**，峰值内存不到 Rich 的一半（18.7 vs 40.1 MiB）。
2. Flow 仍需整章解析、样式计算与 `Model` 构建（见上表 HTML + DOM + Styles ≈ 0.94 ms），因此尚不能宣称完全流式解析；但跳过 litehtml 分词、连字预处理与完整渲染树构建已带来显著收益。
3. 本轮所有通过的 Flow 样本在 `--resume`（逐非终页冷重启）与 `--cache-replay` 下均保持 100% 几何与字节等价。

## 四、技术取舍结论（litehtml 去留、共用边界与默认路径策略）

### 4.1 明确共用（保留并统一收口，不重复造轮子）

1. **HTML/XHTML 解析与 CSS 级联层（保留 litehtml 的 Gumbo 解析、DOM 节点源标识与 CSS 选择器/级联计算）**：
   - `html_flow_dom.cpp` 已经验证：只依赖 litehtml 的 DOM 树和计算样式即可构建独立的逻辑模型 `flow::Model`，无需持有任何 litehtml 渲染树指针。
   - 短期内重写完整 CSS 级联解析器收益低、风险高；继续维护带补丁记录的 litehtml 解析与级联子集，保持 `third_party/README.md` 归属记录。
2. **字体、文本塑形、双向文字与断词层（`TextEngine`、HarfBuzz、FreeType、SheenBidi、libunibreak、六语种断词数据）**：
   - 统一归核心所有，由 `FlowFontResolver` / 未来收敛后的统一字体接口向布局层提供一致的度量与字形。
3. **场景显示列表、序列化与交互索引（`Scene`、Scene Cache v36、`SceneTextIndex`、`TextQuoteSelector`、`PaginationCursor`、`ReadingOrder`、`MathNavigator`）**：
   - 已被 Rich 与 Flow 共同验证；批注、搜索、复制、跨版定位完全独立于布局引擎与页面缓存。

### 4.2 明确替换（由 Flow 逻辑轴内核取代 litehtml 渲染树与后置切页）

1. **布局与分页内核**：替换 litehtml 的 render tree 构建、分词断行与 `html_document.cpp` 的整章连续排布 + 事后切页。
2. **逻辑轴模型（`Axes`）**：本轮竖排表格实现直接证明，只要在 DOM 适配层将物理盒模型属性（`width`/`height`、四边 `margin`/`padding`/`border`）归一化到逻辑轴，并在发射绘制命令与锚点时统一经 `Axes::map` 与 `Axes::relative` 映射，段落、插图、浮图、脚注、分栏与表格即可共用同一套分页与续排状态机，无需按横竖排复制算法。
3. **逐页与流式内存模型**：通过 `FlowPageStream` 与 `FlowCursor::checkpoint/restore`（BLF v6）实现有界内存与可取消/可续排事务。

### 4.3 何时可让 Flow 承担更多默认场景（切换门槛）

**当前结论：尚不建议将 Flow 设为无条件全局默认，建议采用“能力探测 + 显式回退 Rich”的渐进默认策略，并在满足以下门槛后再扩大默认范围。**

1. **当前已可由 Flow 优先承接（回退安全）**：
   - 竖排章节（`vertical-rl` / `vertical-lr`）：Rich 实质不支持竖排，Flow 现已完整覆盖竖排正文、注音、纵中横、正立插图/浮图、脚注与表格。
   - 显式请求分栏（`columns`）、优化段落（`ParagraphStrategy::Optimized`）或 Presentation MathML 的横排章节。
2. **扩大为通用默认路径前仍待补齐的缺口**（本轮已消除内联 `<svg>` 图版、列表、`<pre>`、多图 `<figure>` 与单块正交书写五项高频阻塞，26 份共享样本全部可用）：
   - **正交容器内多块嵌套、复杂背景与单元格内富媒体**（嵌套表格、单元格图片/脚注、完整外边距折叠等按实际书库频率决定支持或显式回退）。
   - **真实公开 EPUB 语料与外部阅读器对照**（补足阶段 2 实测，确认无高频静默退化，且明确记录不支持项自动回退 Rich 时的诊断日志与性能开销）。
3. **长期保留的边界**：
   - 在 Flow 覆盖上述高频出版物结构并完成真实 EPUB 批量验证之前，保留 Rich 作为回退路径；一旦覆盖率与稳定性通过阶段 4 验收，再逐步退役 Rich 的重复布局路径，避免长期双轨维护。
