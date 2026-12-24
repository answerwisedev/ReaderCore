# M0 第 5 项：模块依赖与关键路径

本文按[统一排版内核方案](统一排版内核技术方案与迁移计划.md) 3.4 节的模块表，列出各模块对应的现有代码、相互依赖，以及串行与并行两条关键路径。按方案第 4 节的执行方式，这里不估算人力和工期，只给出顺序。并行的前提是改动文件不重叠，因此每个模块都标出主要改动的文件，供多个 AI 会话分工时检查冲突。

## 模块与依赖

| 编号 | 模块 | 现有代码（主要改动文件） | 依赖 | 所属阶段 |
| --- | --- | --- | --- | --- |
| K0 | HTML 解析、DOM、选择器与级联 | litehtml `css_*`、`el_*`、`document.cpp`；`html_document.cpp` 的样式准备 | 无 | M1 统一默认样式与有效请求 |
| K1 | 约束空间、布局片段与续排标记 | 新增；参考 `html_flow.cpp` 的 `FlowCursor` 与 `html_pagination.cpp` 的边界 | K0 | M2a |
| K2 | 块级流、盒尺寸、外边距折叠 | litehtml `render_block*.cpp`、`render_item.cpp`（提取规则，按新契约重写） | K1 | M2a 子集，M3 A 补齐 |
| K3 | 行内布局与断行 | `html_flow.cpp`、`html_paragraph.cpp`、`html_text.cpp`、`html_native_text.cpp`（复用） | K1 | M2a |
| K4 | 浮动、清除与绕排 | `html_flow_float_box.cpp`，litehtml 浮动部分 | K2、K3 | M2a 子集，M3 B 补齐 |
| K5 | 表格与单元格嵌套 | `html_flow_table.cpp`、`html_flow_table_dom.cpp`，litehtml `el_table`、`render_table` | K2、K3 | M2a 子集，M3 B 补齐 |
| K6 | 分片、强制与避免分页、续排 | `html_pagination.cpp`，K1 的续排标记 | K1，嵌入 K2–K5 | M2a 最小集，M3 B 跨页长表 |
| K7 | 背景、边框、渐变的片段绘制 | `html_renderer.cpp` | K1 | M3 A |
| K8 | 定位、层叠、变换与裁剪 | 新增；litehtml 定位部分作对照 | K2、K7 | M3 D |
| K9 | 固定 XHTML 画布迁入 | `html_document.cpp` 固定页分支，`epub_fixed.*`，`html_plate.*` | K8 | M3 D |
| K10 | 竖排、双向、注音、分栏、MathML 组合 | `html_flow_dom.cpp`、`html_flow_math.cpp`、分栏与竖排相关测试 | K2–K6 的逻辑坐标 | M3 C |
| K11 | 首屏、续排、取消、缓存与恢复 | `html_scene_cache.cpp`、`FlowCursor`、`layout_staged` | K1、K6 | M3 E，基础设施可在 M2a 后开始 |
| K12 | 命中、选区、锚点与链接 | `html_interaction.cpp`、`html_reading*.cpp` | K1、K7 | M2a 验证三处一致，随各批次补齐 |
| K13 | 四端桥接与验收 | Android JNI、iOS 桥接、鸿蒙 NAPI、Web wasm；C 接口 `reader_core_c.h` | M1 的 C 接口与诊断 | M1、M3 各批次冒烟、M4 全量 |

## 串行关键路径

M0 → M1（K0 统一默认样式与有效请求、回退资格、C 接口诊断、K13 四端验收）→ M2a（K1 → K2、K3 → K4、K5 子集 → K6 最小集，K12 三处一致）→ M3 A（K2 补齐、K7）→ B（K4、K5、K6 跨页长表、脚注）→ C（K10）→ D（K8 → K9）→ E（K11）→ M4（无旧布局器构建与 K13 四端全量验收）→ M5。

每个 M3 批次签收时都要跑四端冒烟。四端联调集中在 M1 和 M4 两处，其余阶段以主机测试和参考渲染器为主。

## 并行关键路径

- M0 与 M1 部分并行。M0 改动 `conformance/migration/`、`examples/render/`、`book-core/fuzz/`；M1 改动 `html_document.cpp` 的调度与 `reader_core_c.*`、四端桥接。两组不重叠。
- M2a 不可并行：K1 契约是后续所有模块的前提，契约未定时并行只会返工。
- M2a 签收后分为三条线：
  - 甲线：A → B → E 的签收。A 改动 `render_block*` 相关新文件和 `html_renderer.cpp`，B 改动浮动与表格文件。
  - 乙线：D（K8 → K9）。须等 A 完成 K7 片段绘制的拆分再开始，因为 K8 的层叠和裁剪也改 `html_renderer.cpp`，两线不能同时写这个文件。
  - 丙线：C（K10），依赖 A、B 的基础契约，可与 D 并行。C 主要改 `html_flow_dom.cpp`、`html_flow_math.cpp`，与 D 不重叠。
  - E 的缓存和恢复基础设施（`html_scene_cache.cpp`）可在 M2a 后提前开始，签收放在 B、C、D 之后，因为它要覆盖所有片段类型。
- 因此并行关键路径为：M0 ∥ M1 → M2a → A → max(B → C，D) → E 签收 → M4 → M5。

## 已知阻碍

- 四端真机验收：本环境中由 Claude 应用启动的进程无法完成 adb 与 hdc 握手，Android 和鸿蒙真机测试须在 macOS 终端或 CI 设备上执行。iOS 模拟器与 Web 可在本机完成。M1 和 M4 的四端验收依赖这一点。
- 设备性能预算（M0 第 4 项）同样需要真机，本机只能给出主机基线。
