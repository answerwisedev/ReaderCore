# 第四阶段排版验收

2026 年 12 月 17 日。在 macOS arm64 参考宿主复核[路线图的五个专项](ROADMAP_zh.md)。基线为 `20d6261`，候选包含浮动图组、长侧栏、断点修订 19 和两项新增 CTest。未切换客户端默认引擎，未更改公开 SDK 接口。

| 本机构建 | 验收结果 |
|---|---|
| Release，MOBI 开启 | 80/80 |
| Release，MOBI 关闭 | 79/79 |
| Debug，ASan 与 UBSan | 80/80。清理重复条件后 Flow 专项复测 19/19。 |
| 上轮 72 组交接样书 | 无新增失败、页数或覆盖摘要变化 |

## 排版与原文

| 专项 | 如何复核 | 观察结果 |
|---|---|---|
| 多语言 | [断词单测](../book-core/tests/hyphenation_test.cpp)、[字形与原文](../conformance/multilingual/check.py)、[双向文字](../conformance/typography/check_bidi.py)、[跨方向对照](../conformance/experiments/rich_vs_flow.py) | 核对语言继承、地区标签回退、例外词、组合音标、显式软连字符、字体命中，核对阿拉伯文连写、数字顺序和原文字节。26 份样本在作者方向、优化断行、强制左右竖排下均没有缺字或警告。旧 Rich 路径对日文样本的竖排声明仍有明确降级提示。 |
| 段落 | [候选与断行](../book-core/tests/html_paragraph_test.cpp)、[文字质量](../conformance/typography/README.md)、[断词分布](../conformance/typography/streaks.py) | 完整单词保留塑形，选中断词点时重新塑形片段。4096 个断点、65536 次候选转移有明确上限，超限退至逐行算法并记录原因。孤行控制、禁则、标点挤压和段末行在测试中分别检查。 |
| 分页 | [浮动与图注](PHASE4_VERTICAL_zh.md)、[表格](../conformance/tables/reflow.py)、[脚注](../conformance/footnotes/sweep.py)、[分栏](../conformance/columns/reflow.py)、[左右页](../conformance/sides/check.py) | 图表和脚注按来源续排。断点重建、取消重试、错误片号、正文避让及跨栏选区均有回归。平衡分栏以原文进度和确认页为约束。 |
| 竖排与数学 | [竖排](../conformance/vertical/check.py)、[竖排换版](../conformance/vertical/reflow.py)、[公式](../conformance/math/check.py)、[语义导航](../book-core/tests/html_flow_math_test.cpp) | 三个方向的 MathML 朗读替代文本、原文范围及顺序一致。每个公式只在所在页提供高亮，矩形落在该公式范围内。字体 MATH 度量、上下标、分式、根式和矩阵另有独立断言。 |
| 出版物 | [固定版式](../conformance/fixed/check.py)、[导航](../conformance/navigation/check.py)、[朗读](../conformance/reading/check.py)、[音文同步](../conformance/overlays/check.py) | 逐项验证固定页几何与点击、语义树和跨页寻址、朗读与原文选区、SMIL 时间定位。浏览器用模拟语音检查朗读状态，用真实音轨静音播放检查音文同步。 |

跨方向对照在 macOS 上用固定字体执行。检查正文时按节点与 UTF-8 起点重建顺序，排除生成文字并剔除可折叠空白，比较 SHA-256 和图片数。空白、选区、重复表头及图文几何另有专项测试。不同设备无需对齐像素。

## 样书结果

证据包内有 23 份生成的 EPUB，按文件 SHA-256 去重为 20 份。部分样书因改写样式或章节而保留同名变体。下表按专项记录，同一内容可多次出现。文件路径与校验和见证据包中的 `books.json`。

| 书或样本 | 本机观察 |
|---|---|
| `zh-plain.epub`、`zh-styled.epub` | 每本各跑三个方向，保留 17 个文本节点。带样式版本每个竖排方向有 6 个纵中横单元，检查左引号、书名引号及句号的上下文位置。 |
| `ja-plain.epub`、`ja-styled.epub` | 各 32 个文本节点，带样式版本每个竖排方向有 7 个纵中横单元。注音靠近对应正文，组合数字保持正立。 |
| `seaside-station-combined.epub` | 60 组、340 页，检查 240 个组合单元、120 次实际着墨和各 14 次跨列、跨页选区。 |
| `two-lights.epub` | 横排 16 组、74 页、128 次公式呈现及 96 次选区。另在 460 × 680 下，横排 2 页，右起和左起竖排各 4 页，三个方向均依次读出 star、point、gap、scale、separation、matrix、error、rms。放大字号和极限尺寸另测 14 组、121 页。 |
| `lantern-walk.epub`、`illustrated-tides.epub` | 插图换版 144 组、559 页，附加 48 组避让检查。图组需要移至次页时不重复正文。 |
| `north-bank-ledger.epub` | 144 组、990 页、666 次重复表头，冷恢复 846 次。重复表头不占用新的原文位置。 |
| `field-cards.epub`、`tide-notebook.epub` | 144 组脚注检查共 450 页、390 个注释片段。长注可跨页，切换方向及滚动后保留原文与回链。 |
| `illustrated-tides.epub`、`north-bank-ledger.epub`、`seaside-station.epub` | 三种分栏填充方式共 90 组、306 页。另测 120 组换版、450 页、68 次跨栏及 30 次跨页。 |
| `tide-notebook.epub`、`seaside-station.epub` | 左右页与书脊方向各 24 组，共检查 192 个开页位置及 124 个物理空白页。 |
| `south-left.epub`、`north-right.epub` 和标题变体（含 `seaside-station.epub`） | 112 组、764 页，350 个标题未出现与后文脱离的情况。 |
| `the-long-way-home.epub` | 6 种视口、28 个视图、36 张页面、8 组跨页。验证 30 个链接命中、30 次选区和 19 个空白区域命中。 |
| `the-long-way-home-notes.epub` | 8 种配置，验证嵌套目录、地标、印刷页、双页和无效目标。两个浏览器各完成 36 项比较。 |
| `the-bell-at-low-tide.epub` | 两种引擎、两个宽度、两个字号。检查原文、语言、注音与脚注选项、逐页高亮及缓存恢复。 |
| `the-night-post.epub` | 13 个定时片段、8 种布局、22 页。Chromium 和 WebKit 各进行 4 次播放中换版、26 次跳转和 312 次可视选区检查。 |

## 段落对照

[七段语料](../conformance/typography/languages.xhtml)在 320、360、480、640 四个宽度下的结果如下。P95 和最大词距以 em 为单位。

| 策略 | 行数 | P95 | 最大词距 | 连字符数 | 最长连续断词 | 连续至少三行的次数 | 溢出行 |
|---|---:|---:|---:|---:|---:|---:|---:|
| 逐行 | 175 | 0.692 | 1.926 | 79 | 5 | 12 | 0 |
| 段落优化 | 173 | 0.616 | 1.153 | 64 | 3 | 4 | 0 |

同一台机器上每组预热一次，交替运行 20 次独立进程。使用 [The Night Edition](../conformance/typography/press.xhtml) 和 Source Serif 4。首屏耗时取预览绘制完成时刻，进程峰值含重复绘制和导出。未发生意外回退，预览和完整排版的首页在相同输入下保持一致。

| 宽度 | 逐行首屏 P50 / P95，毫秒 | 优化首屏 P50 / P95，毫秒 | 逐行 / 优化峰值 RSS 中位数，MiB |
|---|---:|---:|---:|
| 320 | 3.11 / 3.51 | 3.13 / 3.38 | 12.7 / 12.4 |
| 360 | 3.33 / 3.61 | 3.44 / 3.66 | 13.1 / 13.1 |
| 480 | 3.87 / 3.99 | 3.91 / 4.27 | 13.8 / 13.9 |
| 640 | 4.79 / 5.24 | 4.88 / 5.22 | 15.1 / 14.8 |

人工盲评使用相同字体、原文和 360 × 720 视口。先随机分配 A、B，再揭示算法。项目负责人偏好 A（逐行），B 为段落优化。一次偏好不能代表读者群体。保留两种策略，维持原默认选择。

## 样页复核

项目负责人已确认竖排与数学样页人工验收通过。第四阶段五个专项验收完成。

检查 `ja-styled` 右起竖排样页时，可见「海辺」与「防波堤」的注音靠近对应正文，年份和时间的数字在列内正立。`zh-styled` 左起样页的标题位于左侧，后文自左向右推进，数字组和相邻汉字没有相互遮挡。公式样书在 320 × 480、字号 19 下的逐页核图结果如下。证据包内的 `review-pages.html` 可离线查看六张原图。

| 页码 | 助手核图记录 |
|---|---|
| 1 | 两个 x 的下标与数字分别可辨，根号横线覆盖两个平方项，等号在根号外。 |
| 2 | 分子 25、分母 10 与分数线分开，正文位于公式上下方。 |
| 3 | 旋转矩阵的两行两列与负号可辨，后文中 e 的上标与下标没有重叠。 |
| 4 | 根式包含分数的分子和分母，不等号在根号外，与下方正文分开。 |

## 边界与复测

Chromium 和 WebKit 均通过公式的上下标、分式、根式、矩阵对照，固定版式四页和表格 24 组对照通过。两个浏览器都不支持本次测试的 `digits 4`，WebKit 对年份末位返回空字符范围。检查样图后可见年份顺序正常。ReaderCore 的四位数字组合占一个单元。没有为对齐浏览器截图调整字形。

按[验收说明](ACCEPTANCE_zh.md)构建。新增 `reader_render_flow_matrix` 和 `reader_render_math` 两项默认测试。可使用以下命令保留对照数据，其他样书可按上表的脚本及[浏览器工作流](../.github/workflows/layout-comparison.yml)重建。

```sh
exe=build-review/examples/reader-render
out=build-review/phase4
mkdir -p "$out"
python3 conformance/experiments/rich_vs_flow.py "$exe" --check --out "$out/matrix.json"
python3 conformance/typography/streaks.py "$exe" > "$out/streaks.json"
python3 conformance/typography/benchmark.py "$exe" --samples 20 --out "$out/timing"
python3 conformance/vertical/check.py "$exe" --out "$out/vertical"
python3 conformance/vertical/reflow.py "$exe" --out "$out/reflow"
python3 conformance/math/check.py "$exe" --out "$out/math"
python3 conformance/math/limits.py "$exe" --out "$out/math-limits"
```

保留 Rich 回退。Flow 的支持边界见[排版说明](../conformance/experiments/flow.md)。多块侧栏不能再嵌套浮动、表格或正交书写。真机语音、各端资源预算、外部阅读器大样本对照、远程 CI、SDK 定版和商店发布均未在这次本机验收中验证。
