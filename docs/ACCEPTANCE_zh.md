# ReaderCore 2.0 验收与回交

[开发交接](HANDOFF_zh.md) · [长期规划](ROADMAP_zh.md) · [测试目录](../conformance/README.md)

## 2026 年 12 月 17 日的本地起点

环境为 macOS arm64、CMake 4.4.4、Python 3.9.6、Apple C++ 编译器。Git 基线与未提交状态见交接说明。以下是本次本机的测量，不能替代接手后的复跑。

| 范围 | 结果 | 解释 |
|---|---|---|
| Release，默认开启 MOBI | 74/74 | 全模块 CTest，包含参考宿主 |
| Release，关闭 MOBI | 73/73 | 少一项 MOBI 专项。仍需检查最终发行包 |
| Debug，ASan 与 UBSan 联合检查 | 74/74 | 本地全量 CTest，未覆盖全部输入 |
| 独立目录重新配置和构建 | 74/74 | 从没有 Git 数据库和构建目录的源码副本启动，另验首张 PNG |
| 中文 EPUB 竖排脚注扩展测试 | 64 次运行，348 次断点恢复 | 两个方向、四组视口、两种断行策略、顺序填充、两种均衡配置和连续滚动。单栏下部分配置几何等价 |

[脚注测试](../conformance/vertical/notes.py)使用《潮线手记》的第一章。横排保存长注里的“橙色的大伞”，再用竖排和连续模式恢复。验证原文 UTF-8 字节范围、字形覆盖、回链点击区域、正文与注释不交叠、长注续排和场景回放。测的是链接几何，尚未代替客户端点击测试。前一轮的 [图片测试](../conformance/vertical/images.py)使用第二、三章验证 SVG、PNG 和图注选区。前轮人工样图仅作为阅读参考。

## 新环境复现

在 `ReaderCore/` 根目录运行。使用 CMake 3.22.1 以上、C++20、Python 3.9 以上和单配置生成器。示例目录名可更换，避免沿用不明构建缓存。快照解压后先核对顶层 SHA256SUMS。

```sh
cmake -S . -B build-review -DCMAKE_BUILD_TYPE=Release \
  -DREADER_CORE_BUILD_TESTS=ON -DREADER_CORE_BUILD_EXAMPLES=ON
cmake --build build-review --parallel 4
ctest --test-dir build-review -j4 --output-on-failure
exe=build-review/examples/reader-render
"$exe" conformance/layout/shore.xhtml --writing-mode auto --width 360 --height 620 \
  --resume --cache-replay --output build-review/shore.png --json build-review/shore.json
python3 conformance/vertical/notes.py "$exe" build-review/notes.json
```

检查测试总数和实际执行的名称。零项、仅构建 CLI、跳过依赖都不能算完整验证。若需聚焦问题，可先运行下列子集，再补全量。

```sh
ctest --test-dir build-review -R 'flow|vertical|footnote|table|nested|text_quote' --output-on-failure
python3 conformance/nested/sweep.py "$exe" build-review/nested.json
python3 conformance/benchmarks/render.py "$exe" --smoke
```

可选浏览器测试依赖 Playwright、Chromium、WebKit，完整环境见[布局对照工作流](../.github/workflows/layout-comparison.yml)。运行 `node conformance/vertical/images.cjs "$exe" build-review/images.json` 和 `node conformance/nested/compare.cjs "$exe" build-review/blocks.json`。报告衡量图像和容器几何。逐设备截图相等不作为要求。

### 构建变体

```sh
cmake -S . -B build-review-off -DCMAKE_BUILD_TYPE=Release \
  -DREADER_CORE_BUILD_TESTS=ON -DREADER_CORE_BUILD_EXAMPLES=ON -DBOOKCORE_ENABLE_MOBI=OFF
cmake --build build-review-off --parallel 4
ctest --test-dir build-review-off -j4 --output-on-failure

flags="-fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=undefined"
cmake -S . -B build-review-san -DCMAKE_BUILD_TYPE=Debug \
  -DREADER_CORE_BUILD_TESTS=ON -DREADER_CORE_BUILD_EXAMPLES=ON \
  -DCMAKE_C_FLAGS="$flags" -DCMAKE_CXX_FLAGS="$flags" \
  -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,undefined"
cmake --build build-review-san --parallel 4
ctest --test-dir build-review-san -j4 --output-on-failure
```

## 我回来后如何独立验收

1. **确认变更范围。** 对照交接源码清单、实现后的差异和新增文件，检查是否误删已有功能、弱化断言、仅改期望值或针对样本打补丁。复现一个修复前确定失败的输入，再在新版确认正确行为。
2. **核对读序与位置。** 对照原 XHTML、图注、重复表头、脚注和链接。验证复制无漏字或多字，重复句不误挂，跨字号、方向与分页方式能恢复位置。补一组接手方没有用过的变体。
3. **核对排版。** 测窄屏、宽屏、大字号、横竖切换、单栏与多栏。检查溢出、裁切、覆盖、基线、图文绕排、表格续页与页序。必要时同书同字体对照浏览器和外部阅读器。每个问题附最小输入和定位信息。
4. **核对稳定性。** 固定输入时比较一次排完、逐页推进、冷恢复、缓存回放和已确认首屏。测试取消后重试、字体或图片变更、损坏检查点和异常超长输入。布局语义有变化时核对断点修订、缓存失效与原文位置迁移。
5. **测资源与性能。** 在空闲同机、同编译选项、同字体的条件下交替测交接版和候选版。按[基准说明](../conformance/benchmarks/README.md)分别记录冷启动首个可读页、首个稳定页、完整排版、峰值内存、取消耗时、样本数、P50/P95 与回退次数。区分整章解析和按页排版。无设备实测时注明未测。
6. **做出判断。** 每条要求标记通过、失败、未测或不适用，链接证据。丢字、错序、批注误挂、确认页漂移、崩溃和无限重排优先修复。说明能否进入下一阶段、理由及仍缺的证据。未跑真机、远程 CI 和最终包时分别保留未测状态。

## 回交模板

建议在 `docs/` 新建带日期的回交记录，避免覆盖接手前的基线。

```md
# 本轮回交
- 基线提交或快照 SHA-256、候选提交或文件差异清单
- 目标、原始失败样例、实际改动、影响的接口与缓存版本
- 采用的方案、取舍、尚不支持的输入和明确回退路径
- 复现环境、命令、输入文件、原始日志及可重建样图
- 未完成项、需要复核的判断和下一步建议

| 要求 | 修改前 | 修改后 | 证据路径 | 判定与剩余风险 |
|---|---|---|---|---|
| 每项单列，含未通过案例 | | | | |
```
