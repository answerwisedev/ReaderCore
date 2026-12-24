# M0 首轮基线报告

> 本文是当时的过程记录。文中的“真机”“发布 SDK”“未签收”不再是条件，最终结果见[单一排版引擎验收记录](M4_M5_SINGLE_ENGINE_zh.md)。

**状态为进行中，已完成第二轮。** 本轮锁定分栏修复后的内核行为，给[统一排版内核方案](统一排版内核技术方案与迁移计划.md)提供可重跑的对照。以下为本机实测。公开样书只用于发现问题，四端交互、真实书库和设备性能预算仍待验收。

## 构建与输入

| 项目 | 本轮记录 |
| --- | --- |
| 原始 SDK | ReaderCore 2.2.0，`578b257`。已发布包未改，旧分栏统计作废 |
| 本地对照 | `e841659` 修复分栏识别，`b91ea5f` 加入迁移方案，在此基础上重建 Release 和测试工具 |
| 四端 | Android `9170634f`、iOS `04ad23a`、鸿蒙 `3ac2158`、Web `010a4c8` 为首次接入版本。复核时工作区 HEAD 分别为 `13512532`、`167d82f`、`7db4cfb`、`bd6299c`，包仍锁定 2.2.0。鸿蒙后续改过首屏桥接，须另测 |
| 主机 | macOS 27.0 arm64，CMake Release，Python 3.9.6，仓内 Source Serif 4。报告记录渲染器、探针、字体、SVG 和用例的 SHA-256 |
| 最小用例 | 36 例，360 × 260 与 720 × 960，正文外层 `margin:0`，无用户样式覆盖。01–21 按历史描述重建，22–36 新增 |
| 样书 | 390 × 640，按内核读取的书脊顺序从 1 编号。保留作者样式，包括书名页、目录等非正文项 |

## 复测

在 ReaderCore 根目录执行。常规测试不下载任何样书或 WPT 文件。

```sh
cmake -S . -B build-reference -DCMAKE_BUILD_TYPE=Release -DREADER_CORE_BUILD_EXAMPLES=ON -DREADER_CORE_BUILD_TESTS=ON
cmake --build build-reference --parallel
ctest --test-dir build-reference -R '^(reader_render_m0.*|book_core_html_layout_auto_test)$' --output-on-failure
```

[固定语料脚本](../conformance/migration/baseline.py)写入 `build-reference/m0/baseline.json`。CI 配置只保留这份合成样例报告。另行传入的 EPUB 只在本机执行，导出书籍摘要、序号、统计与差异摘要，不导出书名、章节路径、正文、链接或任意诊断原文。不得将用户书库或其可识别记录上传到公开 CI。

## 分栏与排版路径

- [分栏回归](../book-core/tests/html_layout_auto_test.cpp)覆盖 10 组输入，另验竖排。只扫描未被 `display:none` 排除的元素计算样式。分栏标志表示请求，实际分栏效果单验。
- 72 组章节与视口经[统一入口](../examples/render/m0_probe.cpp)选择 Rich 66 次、Flow 6 次，未发生回退。每个视口仅 11、24 报分栏，仅 33–35 选择 Flow。此处为主机调用内核入口，四端用户操作未签收。
- 144 次强制主渲染、16 次样式对照，另有 4 次锚点对照。两个视口分布一致。Rich 36 项均可出图，5 项有诊断。Flow 每个视口有 16 项拒绝，4 项静默降级，2 项明确提示不支持，14 项通过指定断言。测试通过表示准确复现当前能力边界。
- [断言](../conformance/migration/expectations.py)检查正文、图片、链接、锚点和已列出的几何关系。分栏裁剪可能重复绘制同一原文范围，内容对比按节点和范围去重，绘制命令摘要保留重复项。16–19 在同一路径、同一视口下移除目标样式，Rich 输出改变，Flow 输出不变。不同设备间不比较绝对像素。

[测试计数](../book-core/tests/layout_observation.h)在当前线程逐章清零。于[真正渲染前](../book-core/src/html_document.cpp)记录旧排版次数，于允许重试的分支另计 `FlowUnsupported` 重试。固定 XHTML 另计。三个校准用例的（重试，旧排版）分别为首选 Rich（0，1）、允许重试（1，1）和禁止重试（0，0）。后两例使用 `layout_auto`，不代表 `reader::layout` 已遵守 M1 回退规则。每个视口的统一入口实测为 0/36 重试、33/36 执行旧排版。强制对照的调用不混入这两个数字。

## 三本公开 EPUB 的逐项试跑

来源为 Project Gutenberg 的下列 EPUB。下载内容可能更新，复测须核对摘要。表格中的“待复核”仅统计两条路径都出图但文本、资源或链接目标有差异的项。其余没有检测到这类差异的项仍需检查样式和交互。

| 书目与样本下载 | 书脊项 | 强制 Flow 拒绝 | 待复核的序号 | 统一入口实际执行 Rich |
| --- | ---: | ---: | --- | ---: |
| [Alice’s Adventures in Wonderland](https://www.gutenberg.org/cache/epub/11/pg11.epub) | 14 | 12 | 2 | 14 |
| [Frankenstein](https://www.gutenberg.org/cache/epub/84/pg84.epub) | 31 | 28 | 2 | 31 |
| [Pride and Prejudice](https://www.gutenberg.org/cache/epub/1342/pg1342.epub) | 17 | 14 | 6、16 | 17 |
| 合计 | 62 | 54 | 4 项 | 62 |

```text
625ab7b2388bfdc2252f4154a03469258788c77caa62aeb9727e08d4c55800fa  pg11.epub
4af39abf2fce568360b493c01d3d1a1be8cdf01ab2d819cac58c32b9320af4d6  pg84.epub
cb0d439ee71c4a14f18249759ad5bf1f753b201a298ccb0b10b53536bf5818b6  pg1342.epub
```

```sh
b=build-reference/m0/books
python3 conformance/migration/baseline.py build-reference/examples/reader-render \
  --epub "$b/pg11.epub" --epub "$b/pg84.epub" --epub "$b/pg1342.epub" \
  --out build-reference/m0/corpus.json
```

- 62 个可重排项，无固定页、执行错误或未运行项。统一入口全部首选 Rich，0 次拒绝后重试。强制 Flow 拒绝 54/62（87.1%），都报 `Unsupported flow inline element: p`，由类型化异常二次核实。此比例仅适用于这三本书的当前版本。它们来自同一来源，不能推算线上失败率。
- 在临时副本中仅展开自闭合的空锚点，54 项均能出图。缩减为 `<div><a id="mark"/><p>Text</p></div>` 后仍拒绝，改成显式结束标签可排版。后续应检查 XHTML 与 HTML 对空元素的处理。原书未改，禁止以正则替换出版物作为修复。
- 另外 8 项中，4 项的不同锚点数从 9、8、80、90 变为 8、7、4、6。最小对照 `<p><a href="#mark">Go</a> <span id="mark">Target</span></p>` 中两条路径都有链接区域，仅 Rich 保留目标锚点，Flow 无警告。未逐个确认样书中的实际导航后果。真实样本的静默丢失率暂不签收。
- 以上两组最小对照已进入固定测试。命中已知缺陷时保留现状记录，修复后须改为正常排版和能找到目标的正向断言。未改变排版算法。

## WPT 静态参考测试

[输入清单](../conformance/migration/wpt.json)锁定 [WPT 源码版本](https://github.com/web-platform-tests/wpt/tree/8d459fbd175a3fa94799beedb11fbd0be02d52e2/css)及每个文件的 SHA-256。将该版本的源码目录或按相同路径保存的清单文件作为第二个参数。测试和参考页均使用同一构建、仓内字体和 800 × 600 视口。

```sh
python3 conformance/migration/wpt.py build-reference/examples/reader-render \
  build-reference/m0/wpt >build-reference/m0/wpt-final.json
```

[运行器](../conformance/migration/wpt.py)按 [WPT 参考规则](https://web-platform-tests.org/writing-tests/reftests.html)检查多参考、参考链、默认或专属容差与 RGB 差异；拒绝和执行错误不会计作反向匹配成功。[规则单测](../conformance/migration/test_wpt.py)随 CTest 离线运行。这里只对已审核的静态文件做对照，不认定浏览器兼容性。括号内依次是相符、不同、拒绝的项数。

| 子集 | 内容 | Rich | Flow |
| --- | --- | --- | --- |
| css-break | 避免分片、强制分片 | 0 / 2 / 0 | 0 / 1 / 1 |
| css-writing-modes | 正交子树、两种竖排方向的表格单元格 | 2 / 0 / 0 | 0 / 0 / 2 |
| css-tables | 空单元格合并边框 | 1 / 0 / 0 | 1 / 0 / 0 |
| css-position | 根元素的相对定位 | 0 / 1 / 0 | 0 / 0 / 1 |
| css-multicol | 分栏容器基线 | 1 / 0 / 0 | 0 / 0 / 1 |

相符的样例均存在样式警告，仍须检查对应属性。当前不计入依赖 Ahem、脚本、打印或外部资源的样例。候选样例中含 CDATA 的 XHTML 参考页未显示预期的绿色，另有 `subpixel-table-cell-width-001-ref.html` 经 Rich 渲染报错，均单列为参考环境问题，不能据此判定被测 CSS 能力。

## 分页与性能

[可复现的输入生成测试](../conformance/migration/progress.py)覆盖嵌套块、行内元素、间距、强制分页、避免分页和小视口。每次设置超时，检查页尾前进、文本完整有序、缓存恢复和逐页续排。按种子 0–63 执行，Rich 480 页，Flow 465 页，均通过。CI 默认跑前 16 组。这只是有限的组合检查。

```sh
exe=build-reference/examples/reader-render
python3 conformance/migration/progress.py "$exe" --count 64
python3 conformance/experiments/tail_benchmark.py "$exe" --samples 10 --out build-reference/m0/tail
python3 conformance/benchmarks/render.py "$exe" --profile narrow --samples 5 --output build-reference/m0/narrow.json
```

同一开头、后续内容增至十倍，390 × 844。每组预热一次，测量 10 次，全部提前发布首屏。下表为本机首屏绘制耗时和进程峰值内存，不作为设备预算。

| 路径 | 首屏 p50 / p95，毫秒 | 峰值 RSS 中位数，MiB |
| --- | ---: | ---: |
| Rich 原长 | 4.20 / 7.72 | 17.5 |
| Rich 十倍 | 10.06 / 16.11 | 40.2 |
| Flow 原长 | 3.14 / 4.57 | 14.2 |
| Flow 十倍 | 4.19 / 5.25 | 19.1 |

窄屏长章全排、预览、缓存回放各 5 次，首屏 p50 分别为 90.69、17.34、88.98 毫秒。缓存回放含同进程先排版、序列化和还原，不能作为客户端热启动时间。

## 第二轮：真实书库、模糊测试与判定反例（2026-12-22）

本轮落实负责人对 D-06、D-08 的决定：真实书库由账号书库和网络公开语料组成，全部工作由 AI 完成。以下数字均为本机 macOS arm64 实测，渲染器 SHA-256 前缀 `cec4cd046ba8`，探针 `52179741b3b2`，字体为仓内 Source Serif 4 加系统 Hiragino Sans GB（`ca1e9bf621f1`），视口 390 × 640 与 720 × 960。

### 判定脚本的修正

首轮的书库统计有三处偏差，本轮已修正，旧的书库数字作废，以本节为准。

- **缺少中日文字体。** 只用 Source Serif 4 时中文书缺字两万余处，全部被计作“已诊断”。[基线脚本](../conformance/migration/baseline.py)新增可重复的 `--font`，[探针](../examples/render/m0_probe.cpp)接受以 `:` 分隔的多个字体，报告记录每个字体的摘要。公开 CI 在 Linux 上需安装 Noto CJK 后传入。
- **自动断字的连字符被当成正文。** Rich 在行尾绘制的连字符不在原文范围内，导致所有断字章节的正文对比不一致。现在只去掉“文本比原文范围恰好多一个 U+2010”的连字符，原文自带的连字符保留。修正后 Standard Ebooks 三本书的待复核项从 42 降到 1。
- **单章失败会中断整轮统计。** 统一入口抛错、Flow 非能力类错误和渲染器崩溃现在都记为“错误”并继续，原因只导出固定的类别字符串。书库统计按视口分别报告，每个视口以可重排章节数为分母。

### 公开语料

[清单](../conformance/migration/public_corpus.json)逐本记录来源地址、许可和 SHA-256，[获取脚本](../conformance/migration/fetch_corpus.py)下载后校验摘要，文件不入库。只收许可明确允许再分发的版本：Project Gutenberg（美国公有领域）和 Standard Ebooks（CC0）。CI 新增 `public-corpus` 任务，每次提交获取并运行。下表为 390 × 640，720 × 960 的分布基本一致。

| 书目 | 来源与许可 | 书脊项 | Flow 拒绝 | 待复核 | 错误 | 无语义差异或已诊断 |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Alice's Adventures in Wonderland | Gutenberg，美国公有领域 | 14 | 12 | 1 | 0 | 1 |
| Frankenstein | Gutenberg，美国公有领域 | 31 | 28 | 1 | 0 | 2 |
| Pride and Prejudice | Gutenberg，美国公有领域 | 17 | 14 | 2 | 0 | 1 |
| 西遊記 | Gutenberg，美国公有领域 | 34 | 0 | 1 | 0 | 33 |
| 紅樓夢 | Gutenberg，美国公有领域 | 31 | 0 | 1 | 0 | 30 |
| 羅生門 | Gutenberg，美国公有领域 | 2 | 0 | 1 | 0 | 1 |
| Flatland | Standard Ebooks，CC0 | 33 | 27 | 1 | 0 | 5 |
| The Picture of Dorian Gray | Standard Ebooks，CC0 | 26 | 1 | 0 | 0 | 25 |
| Meditations (George Long) | Standard Ebooks，CC0 | 17 | 2 | 0 | 0 | 15 |
| Ulysses | Standard Ebooks，CC0 | 25 | 18 | 0 | 1 | 6 |
| 合计 | | 230 | 102（44.3%） | 8（3.5%） | 1 | 119 |

拒绝原因只有四类：自闭合空锚点导致的 `p` 54 项、`hgroup` 25 项、`::before`（litehtml 内部名 `-tag-before`）22 项、顶层脚注 2 项。前三类都集中在单一出版来源的固定写法上，修好一处即可消除一大片，比例不能外推。

```sh
python3 conformance/migration/fetch_corpus.py build-reference/m0/books/public
# 逐本传入 --epub build-reference/m0/books/public/<id>.epub，中日文书须加 CJK 字体
python3 conformance/migration/baseline.py build-reference/examples/reader-render \
  --epub ... --font "/System/Library/Fonts/Hiragino Sans GB.ttc" --out build-reference/m0/public-corpus.json
```

### 账号书库

账号书库在本机以 `--private` 运行，原书留在原位，不复制、不入库。完整报告只在 `build-reference/m0/private/`（已被 git 忽略），可公开的只有下面这些汇总数字：不列书目、逐本数字或任何摘要。

| 项目 | 390 × 640 | 720 × 960 |
| --- | ---: | ---: |
| 书 / 可重排章节 | 5 / 565 | 5 / 565 |
| 统一入口实际执行 Rich | 565 | 565 |
| 能力拒绝后重试 | 0 | 0 |
| Flow 拒绝 | 33（5.8%） | 33（5.8%） |
| 待复核（内容差异，静默丢失的下限） | 154（27.3%） | 154（27.3%） |
| 错误 | 0 | 1（Flow：行高超过页面） |
| 无语义差异或已诊断 | 378 | 377 |

拒绝原因以 `div` 被当作行内元素为主（20 项），其余为表格内图片、根元素分栏、首字下沉、`list-style-image`、音频等各 1–3 项。

待复核项全部是 Flow 丢失 Rich 保留的内容。每个视口中，125 章丢失锚点目标，31 章丢失图片，1 章链接目标不同，有重叠，均无对应诊断。**在真实书籍上，静默丢失远比明确拒绝常见。** 这些项尚未逐项确认，按方案只作下限，但它们说明 M3 不能只盯拒绝率。统一入口目前对这 565 章全部首选 Rich，所以读者当前看不到这些问题；它们决定的是迁移后能否不丢内容。

### 发现的缺陷

已有缺陷单列，本轮不改排版算法。F1、F2 随后在 M1 首批修复，见下文。

| 编号 | 现象 | 影响 | 最小复现或位置 | 建议批次 |
| --- | --- | --- | --- | --- |
| F1 | 单个表格超过 4096 个续排边界时 Rich 抛错，Flow 又拒绝 `::before` | Ulysses 一章在 390 × 640 下两条路径都无法打开 | [限值](../book-core/src/html_document.cpp)（`table continuation boundary limit exceeded`） | **已修复**，见[下文](#m1-首批修复f1f22026-12-22)；Flow 一侧归 F5 |
| F2 | 嵌套 `display:flex` 的 Rich 排版耗时随深度约 4 倍增长：深度 10 为 1.4 秒，12 为 25 秒，14 超过 60 秒 | 1 KB 的章节即可让阅读器长时间无响应 | [深度 12 样例](../book-core/fuzz/seeds/regression-nested-flex-12.xhtml)（已移入种子），模糊测试 4 个种子全部命中 | **已修复**，见[下文](#m1-首批修复f1f22026-12-22) |
| F3 | Flow 在一章账号书中报“行高超过页面” | 该章不能由 Flow 排版，不属能力拒绝 | 账号书库，详情只在本机报告 | **已修复**（M3 A）：空页也放不下的单行（例如带内边距段落中的整页图片）像 CSS 分片中的不可分盒一样溢出该页并随页裁剪，给出近似诊断，后续内容从下一页开始；跨页恢复同样成立 |
| F4 | `hgroup` 未按块级元素处理 | Standard Ebooks 每章标题被拒绝 | 公开语料 25 项 | **已修复**（M3 A），见 [M3 A 记录](M3A_PROGRESS_zh.md) |
| F5 | Flow 不支持 `::before` / `::after` 生成内容 | 公开语料 22 项被拒绝 | 公开语料 | **已修复**文字类生成内容和块级的带装饰空生成盒（M3 A）；行内的带装饰生成盒仍明确拒绝 |
| F6 | Flow 丢失行内锚点和图片且无诊断 | 账号书库 154 项、公开语料 8 项待复核 | 首轮已收录行内锚点最小复现 | 行内锚点**已修复**（M3 A），包括自闭合锚点包住段落的情形；图片丢失见 M3 A 记录 |
| F7 | 单元格图片宽于列时整表报错 | M2a 接受单元格图片后，账号书库 13 章由拒绝变为错误 | 账号书库，详情只在本机报告 | **已修复**，见 [M2a 记录](M2A_PROTOTYPE_zh.md#语料重跑) |
| F8 | Flow 忽略 `text-transform` 且无诊断 | Standard Ebooks 的小型大写画成全大写 | 公开语料 | **已修复**（M3 A） |
| F9 | 任何 HTML 注释都让 Flow 整章拒绝；UA 样式中 `hr` 的 `inset` 边框在 Flow 中不可见且无诊断 | 含注释的章节无法用 Flow 打开；分隔线丢失 | 账号书库 1 章；公开语料 6 项 | **已修复**（M3 A），见 [M3 A 记录](M3A_PROGRESS_zh.md) |

### 模糊测试（M0 第 8 项）

[模糊测试目标](../book-core/fuzz/html_layout_fuzz.cpp)使用 libFuzzer 的入口，首字节选择视口和入口（`reader::layout`、强制 Flow、竖排样式），其余为标记。每次排版必须返回能逐页前进的分页结果，或抛出明确异常；崩溃、消毒器报告、超时和分页倒退都算发现。Apple clang 不带 libFuzzer，因此另有[自带变异器的驱动](../book-core/fuzz/fuzz_main.cpp)，按 HTML/CSS 片段插入、删除、复制和拼接变异；`--fork` 让每个输入在子进程里运行，发现后继续。种子为第 6 节 36 项和自闭合锚点样例。

```sh
cmake -S . -B build-fuzz -DCMAKE_BUILD_TYPE=RelWithDebInfo -DREADER_CORE_BUILD_FUZZERS=ON -DREADER_CORE_BUILD_TESTS=ON \
  "-DCMAKE_CXX_FLAGS=-fsanitize=address,undefined -fno-omit-frame-pointer" "-DCMAKE_C_FLAGS=-fsanitize=address,undefined"
cmake --build build-fuzz --target reader-layout-fuzz
build-fuzz/book-core/fuzz/reader-layout-fuzz book-core/fuzz/seeds --seconds 600 --fork --timeout 10 --out build-fuzz/campaign
```

本机在 ASan 与 UBSan 下运行：不分叉的 4 个种子分别在 0.5 至 7 分钟内全部因 F2 超时停止；分叉模式 3 个种子各 10 分钟，共 86,690 个输入，无新发现。没有崩溃、内存错误或分页倒退。CTest 的 `reader_layout_fuzz_smoke` 固定种子跑 400 个输入。CI 新增 `fuzz` 任务，在 Linux clang 上用 libFuzzer 跑 5 分钟。**两个新增 CI 任务未在 Linux 上实际运行过，首次推送后须确认。**

### 判定反例（M0 通过条件）

基线脚本每次运行都检查两组反例，任何一组失败即测试失败：

- 16–19 各叠加 21 号的 `transform` 样例。章节存在无关警告时，Flow 仍判为“静默丢失”；同一判定在 Rich 上判为“已应用”，证明判定不会把一切都算作丢失。
- 用 25 号的正确链接，把热区上移半个容差内、两倍容差和移出内容三种情况：分别判为正常、进入复核、热区失效。热区失效且无对应诊断才计为静默丢失。书库统计也用这一检查，新路径失效热区多于 Rich 时进入复核。

### 模块依赖

M0 第 5 项见 [模块依赖与关键路径](M0_DEPENDENCIES_zh.md)。按方案不估算人力和工期，只列依赖、串行与并行关键路径和各模块改动的文件。

## M1 首批修复：F1、F2（2026-12-22）

两项都会让读者打不开章节或长时间卡住，先于 M0 签收处理。其余 F3–F6 仍按上表批次。

### F1：长表续排边界上限

原因：每个表格最多 4096 个可续排边界，这是一个写死的数，并非资源保护。Ulysses 的 “Circe” 一章是一个 1,380 行的剧本表格，单元格多行，在手机宽度下产生的行边界超过 4096。

修正：

- 单表上限改为 65,536，单章总量 500,000 的上限不变。上限集中为 [`max_table_continuation_boundaries`](../book-core/include/book/core/html_document.h) 和 `max_table_fragment_edges`，排版、分页校验和场景缓存读写共用。
- 原来按页、按边线线性扫描全部边界的四处改为二分查找，长表不会因此变慢。
- 缓存格式不变：旧缓存都在新上限之内，仍可读取。

结果：该章在 390 × 640 下由 Rich 排出 304 页，排版加缓存回放 1.3 秒。

### F2：嵌套弹性盒的指数级重排

原因：每个弹性项目要排 4 次，依次为最小内容宽度、弹性基准、行内尺寸和拉伸后的最终布局。嵌套的弹性容器在每一次里又对自己的项目重复这 4 次，所以总量是 4 的深度次方。

修正，在 litehtml 中：

1. `render_item::measure()`（已随旧布局器删除） 只返回尺寸。
   - 弹性项目本身是独立格式化上下文，排版结果只取决于约束，所以在同一次排版内按约束缓存，最多 256 条。
   - 约束含 NaN 时也按相等处理。
   - 命中时恢复盒尺寸与边距，子树等后续真正排版时再重排。
2. 前三次只需尺寸，改用 `measure()`。会被拉伸的项目，行尺寸那一次也改用 `measure()`，只有最终布局真正执行。
3. 文档每次排版设 2,000,000 次盒排版的工作量上限，超出即抛出明确错误 `HTML layout work budget exceeded`，不再无限卡住。
   - 语料中最大的章节（Circe）约需 8,800 次。
   - 上限约在 2 秒内触发。

结果（Release，单位为秒）：

| 嵌套深度 | 修正前 | 修正后 390 宽 | 修正后 4000 宽 |
| ---: | ---: | ---: | ---: |
| 10 | 1.44 | 0.03 | — |
| 12 | 24.83 | 0.02 | 0.08 |
| 14 | 超过 60 | — | — |
| 30 | — | 0.11 | 0.13 |
| 64 | — | 0.27 | 0.68 |

`align-items:center`、纵向和 `inline-flex` 嵌套 24 层均在 0.03 秒内。

### 回归测试与等价性

- 新增 [`book_core_html_layout_limits_test`](../book-core/tests/html_layout_limits_test.cpp)，CTest 超时 120 秒。
  - 2,000 行三行单元格的长表：6,000 个边界，分页时每页重复表头，场景缓存往返一致。
  - 四种 64 层嵌套弹性盒。
- 原模糊测试发现已移入种子，冒烟运行每次重放。
- 逐像素对比：用未修改的 HEAD 构建原渲染器，在 35 个弹性盒变体和 38 个模糊种子上对比两个视口。146 组的 PNG 和页、片段、锚点、链接数据全部一致。
- 书库重跑，比较旧实现的页数、片段、锚点、链接和结果分类：
  - 公开语料 460 个章节视口中 459 个不变。唯一变化是《尤利西斯》书脊 19 在 390×640 下由错误变为出图（旧实现分类由“错误”变为“拒绝”）。
  - 账号书库 1,130 个章节视口全部不变（本机私有运行，只导出计数）。
- 测试：Release 全部 CTest 45/45 通过；ASan 与 UBSan 下新测试和模糊冒烟通过。
- 模糊测试：ASan 与 UBSan 下重跑。修正前因 F2 超时停止的不分叉种子 11、12，以及分叉模式种子 31，各跑满 10,000 个输入，共 30,000 个，无发现。

## M1 内核侧：统一调度、诊断与字体状态（2026-12-22）

本节只涉及内核。四端接入、真机验收和性能预算仍待完成，M1 未签收。

### 统一调度与回退资格

- 新增内部调度 [`html_dispatch.h`](../book-core/src/html_dispatch.h)，`reader::layout`、`layout_auto` 和 C 会话共用。
  - `layout_auto` 原为 Flow 优先，现与 `reader::layout` 一致：章节请求竖排或公式，或宿主设置了只有 Flow 实现的偏好（书写方向、分栏、段落优化）时用 Flow；其余仍以旧实现为首选。首选不算回退，`fallback` 为空。
  - 不再按缺字数量在两套结果中择优，缺字数只作诊断。
- 回退资格集中在 [`html_chapter_request`](../book-core/src/html_chapter_request.h)：
  - `scan_chapter_request` 按文档顺序遍历，跳过 `display:none` 子树，`visibility:hidden` 照常计入；
  - `legacy_retry_allowed` 为纯函数，只在自动模式、未交付已确认片段且请求为横排时允许整章重试。
  - Flow 模型构建失败后的横排复查也改用同一规则，修正了原复查遍历全部元素、把 `display:none` 下的竖排算作请求的分歧。
- 新增非显示用途的文本节点接口 `html::extract_text_nodes`：只解析和计算样式，不排版，结果与 `Scene::text_nodes` 相同。38 个模糊种子逐项一致。客户端迁移列为 M4 前置项。

### 诊断

- 新增 [`layout_diagnostics.h`](../book-core/include/book/core/layout_diagnostics.h)：稳定问题码、处理方式、对象（CSS 属性、元素或 `U+` 区间）和 UTF-8 原文范围。现有警告按文案归类为样式忽略、近似、资源不可用和超限。
- Flow 拒绝时附上被拒元素起始标签的原文范围（litehtml 元素新增起始标签范围）。
- C 接口 ABI 升为 2，新增 `rc_layout_create_v2` 和独立的诊断接收器，在返回前交付诊断，成功、重试和拒绝均可用。旧函数的签名、状态码和失败时不交付会话的语义不变。

### 字体状态

- 新增版本化的字体供应 `FontSupply`，携带可用字体、待加载区间和确认缺失区间，两类区间可并存；旧 `fonts` 回调和 `FlowFonts` 不变。
  - 待加载：`needs_fonts`，结果为临时结果，旧预览回调不接收；已有部分字体时仍由 Flow 排版，竖排不丢。
  - 确认缺失：由章节所需的实现排版，报告缺失区间，不改用横排。
  - 旧回调抛出的 `FlowUnsupported` 一律报告为字体供应失败（`font_error`），不再触发能力回退。

### 测试

- 原有断言按新语义改写：C 测试中绝对定位横排章节为首选旧实现，不是回退；字体回调异常改为供应失败；Flow 超限探针改用竖排章节。
- 新增：
  - 三个入口在七个章节上的选择、回退和诊断一致：普通、竖排、绝对定位加竖排、绝对定位在前且竖排在后、隐藏占位且有可见后代的竖排、`display:none` 下的竖排、删除该子树；
  - 公式章节被 Flow 拒绝后整章重试一次的校准例；
  - 同一竖排章节的待加载（无字体、部分字体）、补载完成和确认缺失四种结果，以及非法区间；
  - C 诊断接收器的拒绝位置、样式忽略和非法接收器。
- M1 完成时 Release 全部 CTest 46/46 通过。截至 M3 A，Release 48 项、ASan 与 UBSan 47 项、参考构建 90 项全部通过，见 [M3 A 记录](M3A_PROGRESS_zh.md#验证)。
- 未完成：iOS `AppleTextPlatform.mm` 超限改抛 `std::length_error`，须与客户端接入 M1 一起改，否则在 2.2.0 内核下会把原来的回退变成失败。

## 剩余签收条件

- 逐项确认账号书库 154 项和公开语料 8 项待复核，确定静默丢失率；本轮只有下限。账号书库和公开语料须分别完成，任一部分仅有下限时 M0 仍待验收。
- 四端真实入口复验，覆盖固定页、用户样式、字体和失败场景，单列错误及未运行项。Android 和鸿蒙真机须在 macOS 终端或 CI 设备上执行，本环境无法连接。
- 按设备档位补齐冷启动、热缓存、取消和长章续排预算，并在 M2a 开工前锁定。补充 WPT 字体、参考环境验证。
- 确认新增的 `fuzz` 和 `public-corpus` CI 任务在 Linux 上通过，Linux 公开语料运行须安装 Noto CJK。
- F1、F2 已修复，M1 的内核侧改动已完成，见上节；四端接入和真机验收未做。
