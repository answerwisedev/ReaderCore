# ReaderCore 2.0 开发交接

接手 2.1.0 之后的排版工作，请先读[统一排版内核技术方案与迁移计划](统一排版内核技术方案与迁移计划.md)，从 M0 基线和 M1 四端调用清单开始。

2.0 交付结果见[第五阶段交付记录](PHASE5_SDK_zh.md)。下文保留 2026 年 12 月 17 日早期快照的交接背景，相关资料包括[技术规划](ROADMAP_zh.md)、[验收清单](ACCEPTANCE_zh.md)和 [Flow 能力边界](../conformance/experiments/pages.md#scope-and-known-limits)。

## 先确认手中是哪份代码

工作目录为 Reader 仓群中的独立仓库 `ReaderCore/`。以下命令都在该目录执行。本次交接的 Git 基线为 `main` 上的 `b0b44b97890ef9460055a75ec33325347ee86ba9`。根目录 VERSION 是 1.2.1，2.0 是设计目标。当前结果包含大量本地未提交修改和未跟踪文件。**单独 checkout 该提交、只看 git diff 或只复制已跟踪文件，都会缺失新内核。**

- 同机接手时直接使用现有工作区。先看 `git status --short -uall` 和 `git diff --stat`，保护其他人的修改。勿执行清理、重置或覆盖式同步。保持单主分支。
- 换环境时使用本次交接的完整源码快照。在解压根目录运行 `shasum -a 256 -c SHA256SUMS` 或 `sha256sum -c SHA256SUMS`，然后进入 `ReaderCore/`。快照不含 Git 数据库。保留一份未改副本用于比较，回交完整改动和新增文件。
- 检查 [FlowCursor](../book-core/include/book/core/html_pages.h)、[脚注测试](../conformance/vertical/notes.py) 和 [CLI](../examples/render/main.cpp) 都存在。交接时布局断点修订号为 9，见 [html_flow.cpp](../book-core/src/html_pages.cpp) 的 `layout_revision`。它和场景序列化版本、SDK 版本分开管理。
- 本次范围为内核及其验证工具。没有提交、推送、发包、上架或变更四端依赖。后续客户端只通过正式发布的 SDK 接入，避免直接引用本地源码。发布与客户端迁移另行安排。

## 产品与工程判断

允许替换算法、内部架构、API、ABI 和缓存格式。优先保住正文、读序、原文位置、批注、无障碍和已经确认的页面，再衡量排版质量、首屏时间与内存。期望 Android、Apple、鸿蒙、Web 都能通过同一套核心能力做出更好的阅读器。图文、表格、注释的常用出版样式以浏览器行为为参考，同时考虑真实有限页高。

**不为像素一致硬凑数值。** 屏幕尺寸、密度、字体、字号和系统栅格化可以自然改变断行、页数与坐标。禁止为特定设备、浏览器或样书添加偏移量。相同输入下可比较冷排、恢复、缓存回放的确定性。跨设备比较原文位置、遮挡、变形、读序和可操作性。[验收原则](../conformance/README.md#what-must-be-consistent)

## 当前两条布局路径

| 路径 | 入口与责任 | 当前用途 |
|---|---|---|
| Rich | [html_document.cpp](../book-core/src/html_document.cpp) 将整章排成连续场景，[html_pagination.cpp](../book-core/src/html_pagination.cpp) 分页与组合 | 既有通用路径，保留对照和暂未覆盖的内容 |
| Flow | [DOM 转换](../book-core/src/html_page_dom.cpp) → [逻辑轴与模型](../book-core/src/html_page_model.h) → [逐页布局](../book-core/src/html_pages.cpp) | 实验路径，显式启用。分页时直接考虑页高、列宽、图注和注释。解析、样式和模型构建仍涉及整章，不能宣称已完全流式化 |

参考宿主默认走 Rich。加 `--writing-mode auto` 进入 Flow，`--paragraph optimized` 也会选择 Flow。比较同书时检查 JSON 中的 `layoutEngine`、`writingMode` 和 `paragraphStrategy`。不要把 Rich 的成功当作 Flow 的覆盖证明。litehtml 是带本地补丁的固定源码，保留[版本与归属记录](../book-core/third_party/README.md)。尚未决定最终替代范围。

## 已有能力与证据入口

下表表示有实现和样例。不能据此推断任意 EPUB 或所有平台已通过。

| 领域 | 当前能力 | 从哪里接手 |
|---|---|---|
| 原文与选区 | UTF-8 范围、重复句定位、缓存和跨版歧义处理。相同位置、原文与上下文完全相同的替换仍可能无法辨识 | [交互实现](../book-core/src/html_interaction.cpp)、[批注回归](../book-core/tests/text_quote_test.cpp)、[批量基准](../book-core/tests/text_quote_benchmark.cpp) |
| 排版与字体 | HarfBuzz、FreeType、字素安全、横排双向文字、逐行与受限段落优化、英德法西意葡断词数据 | [段落算法](../book-core/src/html_paragraph.cpp)、[排版测试](../conformance/typography/README.md)、[语种与许可](../book-core/data/hyphenation/README.md) |
| 图文与嵌套 | 单图与图注、浮动避让和跨页延后、嵌套章节、引文、断点恢复和跨页边框 | [图文](../conformance/illustrated/README.md)、[嵌套](../conformance/nested/README.md)、[段落几何](../conformance/benchmarks/README.md) |
| 分页与表格 | 横排合并单元格、重复表头、长行切分、孤行约束、分栏和双页 | [表格](../conformance/tables/README.md)、[分栏](../conformance/columns/README.md)、[左右页](../conformance/sides/README.md) |
| 竖排 | 两种列推进方向、成对注音、纵中横、标点、正立图片、浮图和图注 | [竖排](../conformance/vertical/README.md)、[图片测试](../conformance/vertical/images.py) |
| 脚注 | 本轮加入竖排、侧边注释续排、回链和连续模式位置修复。分页模式在每栏块末端为注释留空间，连续模式保留文档顺序 | [脚注分页](../book-core/src/html_page_notes.cpp)、[竖排长注](../conformance/vertical/notes.py)、[横排脚注](../conformance/footnotes/README.md) |
| 其他专项 | 横排 MathML 子集、固定版式、书内导航、读序和 SMIL 音文同步 | [数学](../conformance/math/README.md)、[固定版式](../conformance/fixed/README.md)、[导航](../conformance/navigation/README.md)、[朗读](../conformance/reading/README.md)、[音文同步](../conformance/overlays/README.md) |
| 性能和交付 | 参考出图、页面恢复、首屏与长章测量、可选 MOBI、SDK 打包工具 | [基准](../conformance/benchmarks/README.md)、[参考渲染器](../examples/render/README.md)、[包验证](../packaging/README.md) |

## 建议下一轮先做什么

**优先完成阶段 3 的技术取舍报告，同时用竖排表格检验逻辑轴抽象。** 这是建议顺序，接手者可用实测证据调整。阶段 2、3、4 有交叉进展，尚未整体验收。请先复现再改代码。

1. 用同一批图文、表格、脚注和多语种样书建立 Rich 与 Flow 能力对照。逐项标明可用、部分、明确拒绝、静默丢内容、未测。记录首个稳定页、总耗时、峰值内存、错误原因和对应样本。区分阶段输出、逐页确认和缓存恢复。提交文字结论，明确哪些能力共用、哪些替换、何时可让 Flow 承担更多默认场景。
2. 在 [表格样例](../conformance/tables/README.md) 里先做最小竖排复现。当前 `StoryBuilder::append` 只对横排调用 `table_blocks`。[表格分页](../book-core/src/html_page_table.cpp) 和 `FlowCursor::Impl::table_for`、`append_column` 的单元格局部坐标、行高、边框、锚点、表头与续排状态都要核对。单独取消入口限制会让宽高和命中错位。
3. 从普通表格扩展至不对称边距、表题、跨行跨列、重复表头、长单元格、多栏、双向竖排及滚动。覆盖正文前后段落、链接、选区、复制去重和冷恢复。用 Chromium 或 WebKit 对照连续几何，用内核独立判定跨页行为。混合书写方向需独立定义嵌入子布局的约束及命中变换。
4. 按实际缺陷继续处理正交书写、竖排双向文字与数学、多级注音、完整外边距折叠、嵌套浮动、多图图组、复杂背景、嵌套脚注或表格内引用。为无法支持的结构明确诊断，避免静默漏排。
5. 并行补足阶段 2 的真实样书和外部阅读器对照、长章首屏与内存预算。阶段 5 再收敛 Platform、Container、显示命令、字体后端与缓存边界。四端独立链接和真机体验、实际归档与标签关联、历史包许可核对、公开文档和版本发布仍待独立验证。详见[技术规划](ROADMAP_zh.md)。

## 接力完成后如何交回

在本目录按[验收清单的回交模板](ACCEPTANCE_zh.md#回交模板)写一份带日期的记录。附代码差异、新增文件、实际命令、原始报告、失败样例和剩余风险。接手 AI 负责实现和自测，下一位验收者依据原始目标独立复跑、检查差异、评估退化并继续改进。保留这份起点和未通过样例，避免回交时失去对照。
