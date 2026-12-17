# 自动回退修复与第四阶段竖排复测

2026 年 12 月 17 日，接续[独立验收](REVIEW_20261217_zh.md)。本次覆盖内核和参考宿主，未更改客户端。

## 两项 P0

- **保留书写方向。** [自动入口](../book-core/src/html_layout.cpp)仅在构建 Flow 模型时遇到明确的能力缺口且可尝试横排时回退。检查宿主指定方向与级联后的元素样式，包括首次拒绝节点之后的竖排内容。原先竖排遇到绝对定位会返回横排成功，现在 C++ 抛出 `FlowUnsupported`，C 返回 `RC_ERR_UNSUPPORTED` 并清空会话。横排绝对定位与嵌套表格保留 Rich 回退。显式 RichOnly 仍由宿主选择。
- **错误分流。** 无效参数、上限、宿主错误及取消不再由通用异常捕获后重试。HTML 源码 16 MiB、阅读器样式 256 KiB 的上限保持不变，超限改为 `std::length_error`。C 接口在复制源码前检查长度。详见 [C++ 回归](../book-core/tests/html_layout_auto_test.cpp)、[C 回归](../book-core/tests/reader_core_c_test.c)和[接入说明](USAGE_zh.md)。

## 第四阶段

支持在右起竖排中放入左起竖排文本块，以及反向组合。内外层共享行内方向，子块按自身方向排布各列。新增分页与连续滚动测试，验证锚点、链接、注音、选区与冷恢复。修复独立排版容器后分页时，重启校验忽略子段落的问题。Flow 断点布局修订从 11 升至 12，旧断点应丢弃并从原文重新排版。

当前子块需要整体放入可用区域，无法容纳时明确报告限制。竖排 RTL、竖排数学仍未支持。绝对定位的竖排样例现在能明确拒绝，尚不能按原版式绘制。

## 本机复测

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
