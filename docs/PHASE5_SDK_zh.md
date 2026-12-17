# 第五阶段 · ReaderCore 2.0 SDK 交付

[公开下载](https://github.com/answerwisedev/ReaderCore/releases/tag/v2.0.0) · [独立宿主与构建命令](../examples/sdk/README.md) · [CLI](../examples/render/README.md) · [打包验证](../packaging/README.md)

## 2.0 接口基线

- 保留 C++20 扩展点。C++ 宿主升级时配套更新头文件和静态库并重新编译。Swift、Kotlin、ArkTS 等绑定通过 [C ABI 1](../book-core/include/book/core/reader_core_c.h) 的不透明句柄接入。版本号独立于 SDK 版本，新增能力通过位标志探测。静态链接仍需确认所用符号存在。结构体遵循现有字段顺序与长度，扩展不得重排已发布字段。
- [C 接口使用说明](USAGE_zh.md) 包含字体注册和预算。C 适配器和 CLI 共用 NativeTextPlatform 的塑形、测量和缓存。宿主提供字体、CSS 与书内资源，回调同步执行，不能抛出异常。字体注册复制数据。排版返回后可释放字体束和资源上下文。会话存活期间可以读取回退原因。会话、引文和序列化缓冲区分别用 rc_layout_destroy、rc_quote_free、rc_free 释放。
- [默认绘制与自定义画布](../book-core/include/book/core/html_renderer.h) 共用分页回放。Painter 借用字体和图片提供者，返回预乘 ARGB32 或 PNG。每个输出面使用单独实例，失败后销毁。最大 3200 万像素，单边不超过 16384。MemoryPaintFonts 仅支持字体文件中的第一个静态字体，集合、变体轴和 SVG 字体需要自定义 PaintFonts。宿主提供图片解码、书内路径解析和资源隔离。缺图检查 warnings()。
- PageCanvas 实现需依次应用内容裁剪、目标裁剪和坐标平移，保留命令顺序及图层状态。默认分页回放处理单场景。跨资源脚注需由宿主组合外部场景，固定版面使用 paint_fixed。核心输出原文坐标，实际屏幕和字体允许产生合理的视觉差异。词典与同步仍独立，账号、界面和存储归宿主。
- 场景缓存版本 36，Flow 布局修订号 19，CLI JSON schema 1。通过 rc_scene_cache_version 和 rc_scene_validate 识别缓存，错误时记录状态码与诊断并重新排版。资源或字体变更时也须失效。缓存不参与同步，跨版恢复使用原文锚点。诊断时保存 CLI 的引擎、书写方向、缺字、警告和页码数据。

## 验收记录

- Release 82/82，关闭 MOBI 81/81，ASan 与 UBSan 82/82。第四阶段 72 个样本复测无新增回退或页数变化。旧 C 客户端使用 b4be76d 的头文件独立编译，直接链接新版静态库后通过。新测试拒绝错误版本、截断、超限和校验损坏的缓存。
- C11 和 C++20 消费者分别验证两种 MOBI 构建。包测试覆盖文件缺失、错误版本、头文件和许可错配、静态库混用。离线 npm 归档逐文件比较。
- 正式包包含 MOBI。Apple 三个 arm64 切片，Android 和鸿蒙各两个切片，均使用平台工具链独立链接。macOS、iOS 模拟器、Android 模拟器、鸿蒙模拟器运行相同宿主，验证加载、换字体、翻页、选区几何、引文恢复、文字、图片、裁剪、装饰线和缓存拒绝。移动端证据限于模拟器运行与目标切片链接。真实应用升级、设备体验及商店发布另行安排。
- 旧版三个 1.2.1 包与应用锁定的 SHA-256 一致，内部 revision 为 39da5a5，旧标签指向 f08bc78，归档缺少 THIRD_PARTY_NOTICES.md。保留原有标签和产物。2.0.0 对照标签、包清单、归档和许可，校验和用于发现错配，不能单独证明发布者身份。
