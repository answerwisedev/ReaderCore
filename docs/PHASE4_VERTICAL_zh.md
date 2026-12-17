# 自动回退修复与第四阶段竖排复测

2026 年 12 月 17 日，接续[独立验收](REVIEW_20261217_zh.md)。本次覆盖内核和参考宿主，未更改客户端。

## 第三轮进展

基于 `dcdae1c`，本轮检查自动尺寸的混排区块。原始样例在横排正文中嵌入一个未指定高度和内边距的竖排 div，内部有两段文字，第二段指定 `break-before:page`。旧版只绘制了外层的前后两段。

- [分页器](../book-core/src/html_flow_keep.cpp)现在检查子段落，避免把有内容的容器并入空白锚点。分页时四段文字完整，第二个子段落从下一页开始。连续滚动时四段文字在同一连续场景中显示。
- [混排模型](../book-core/src/html_flow_dom.cpp)将子段落的强制分页、左右页和分栏请求交给外层分页器。容器标识和起始边框只在首片出现，结束边框留在末片。布局修订升至 15，旧断点需要从原文重新排版。
- 连续滚动时，如果作者未指定正交文字的行长，使用初始视口的块方向尺寸。[排版和绘制](../book-core/src/html_flow_orthogonal.cpp)按最终行长调整居中、末端对齐和链接区域。不同设备仍可产生不同的自然换行。
- [内核回归](../book-core/tests/html_flow_test.cpp)覆盖横排、左右竖排、双栏、连续滚动、页侧冲突、选区恢复与冷重启。Release 全量 78/78，ASan + UBSan 专项 4/4。72 组交接样例相对第二轮未见新增差异，26 份样例的三种 Flow 方向基础检查均通过。另对 2 种宽度、2 种竖排方向使用 Chromium 和 WebKit 进行 8 组连续布局对照，列方向和子块包含关系一致。浏览器对照没有验证纸书分页语义。

## 第二轮进展

基于 `008c0c7` 继续优化。该提交已包含大型混排区块跨页、竖排数学和双向文字的实现。下文第一轮的限制和数字保留供对照。

- [混排续排](../book-core/src/html_flow.cpp)现在只保留当前区块的一份排版结果。分页确认后释放已用片段的绘制数据。恢复检查点时重建的结果可直接用于续排。首个片段仍需要排完整个区块。
- [断行与分片](../book-core/src/html_flow_orthogonal.cpp)在可用空间内优先遵守 `widows`、`orphans` 和 `break-inside:avoid`。全新片段仍放不下时允许放宽约束，确保排版向前推进。断点布局修订升至 14，旧版断点需重新排版。
- [回归测试](../book-core/tests/html_flow_test.cpp)覆盖中途取消、重试、逐页恢复及断点一致性。14 个子段落加前后两段正文的样例中，段落排版回调次数从 58 次降至 16 次。
- 本机 Release 参考宿主在 180×180 视口中排版 100 段日文，使用 FieldJP 字体，设置 `orphans:1;widows:1` 隔离断页策略变化。交替启动新旧版本各 6 次，布局阶段耗时中位数从 24.40 ms 降至 3.50 ms。两版均为 29 页，逐项比较 pages、text、anchors、links 相同。这组数据只反映单个混排样例，不代表整书打开速度或移动设备表现。
- Release 全量 78/78，ASan + UBSan 专项 4/4，交接样书 72 组未发现新增差异。26 份样例在作者方向、强制右起和左起竖排的基础检查均通过。基础检查不保证所有公式、复杂双向文字或交互语义正确。

## 第一轮记录

### 两项 P0

- **保留书写方向。** [自动入口](../book-core/src/html_layout.cpp)仅在构建 Flow 模型时遇到明确的能力缺口且可尝试横排时回退。检查宿主指定方向与级联后的元素样式，包括首次拒绝节点之后的竖排内容。原先竖排遇到绝对定位会返回横排成功，现在 C++ 抛出 `FlowUnsupported`，C 返回 `RC_ERR_UNSUPPORTED` 并清空会话。横排绝对定位与嵌套表格保留 Rich 回退。显式 RichOnly 仍由宿主选择。
- **错误分流。** 无效参数、上限、宿主错误及取消不再由通用异常捕获后重试。HTML 源码 16 MiB、阅读器样式 256 KiB 的上限保持不变，超限改为 `std::length_error`。C 接口在复制源码前检查长度。详见 [C++ 回归](../book-core/tests/html_layout_auto_test.cpp)、[C 回归](../book-core/tests/reader_core_c_test.c)和[接入说明](USAGE_zh.md)。

### 第四阶段

支持在右起竖排中放入左起竖排文本块，以及反向组合。内外层共享行内方向，子块按自身方向排布各列。新增分页与连续滚动测试，验证锚点、链接、注音、选区与冷恢复。修复独立排版容器后分页时，重启校验忽略子段落的问题。Flow 断点布局修订从 11 升至 12，旧断点应丢弃并从原文重新排版。

当前子块需要整体放入可用区域，无法容纳时明确报告限制。竖排 RTL、竖排数学仍未支持。绝对定位的竖排样例现在能明确拒绝，尚不能按原版式绘制。

### 本机复测

| 检查 | 结果 |
|---|---|
| Release 全量，MOBI 开启 / 关闭 | 78/78、77/77 |
| Debug ASan + UBSan，Flow、自动入口、C ABI、扩展块专项 | 4/4 |
| 交接样书对照上一轮验收版 | 72 组无新增失败、页数或覆盖摘要变化 |
| 26 份样例，按作者方向的 Flow | 基础检查 26/26 |
| 强制右起 / 左起竖排 | 22/26、22/26。左起新增日文注音样例通过。两个方向仍拒绝一份 RTL 和三份数学输入 |
| Chromium、WebKit 连续布局 | 每个浏览器两种宽度、两个方向，共 8 组。区块内外相对顺序和包含关系一致 |

[混排回归](../book-core/tests/html_flow_test.cpp)与[日文注音选区检查](../conformance/experiments/check_flow_blocks.py)已纳入 CTest。按[验收说明](ACCEPTANCE_zh.md)完成构建后可执行以下命令。强制竖排失败项单独查看 JSON，未纳入基础检查的退出码。

```sh
ctest --test-dir build-review -R '^book_core_(c_abi|html_layout_auto|flow)_test$|^reader_render_flow_blocks$' --output-on-failure
python3 conformance/experiments/rich_vs_flow.py build-review/examples/reader-render --check --out build-review/phase4.json
```
