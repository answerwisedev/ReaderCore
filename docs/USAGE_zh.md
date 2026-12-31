# ReaderCore 开发者接入与使用指南

[English](./USAGE.md) | 简体中文

本指南面向希望将 `ReaderCore`（`book-core`、`dictionary-core`、`reader-domain`）集成到自有 C++20 应用或 Android / iOS / HarmonyOS / WebAssembly 宿主工程中的开发者，覆盖从 CMake 接入、EPUB/MOBI 解析、排版分页、显示列表绘制，到离线词典与同步合并的完整闭环。

> **可直接编译运行的端到端示例**：查看 [`examples/quickstart_demo.cpp`](../examples/quickstart_demo.cpp)，无需任何外部书籍文件即可一次跑通 EPUB 3 解析、HTML/CSS 排版、物理分页、绘制指令遍历、文本搜索与可移植锚点序列化，以及三方同步合并。

---

## 1. CMake 接入方式

### 方式 A：`add_subdirectory`（Git Submodule 或源码集成）

```cmake
# 按需开启所需模块
set(READER_CORE_BUILD_BOOK ON CACHE BOOL "" FORCE)
set(READER_CORE_BUILD_DICTIONARY ON CACHE BOOL "" FORCE)
set(READER_CORE_BUILD_DOMAIN ON CACHE BOOL "" FORCE)

add_subdirectory(third_party/ReaderCore)

add_executable(my_reader main.cpp)
target_compile_features(my_reader PRIVATE cxx_std_20)
target_link_libraries(my_reader PRIVATE book_core dictionary_core reader_domain)
```

### 方式 B：`FetchContent`

```cmake
include(FetchContent)
FetchContent_Declare(
    reader_core
    GIT_REPOSITORY https://github.com/answerwisedev/ReaderCore.git
    # 国内也可使用 CNB 镜像：https://cnb.cool/answer/ReaderCore.git
    GIT_TAG v1.2.1
)
FetchContent_MakeAvailable(reader_core)
target_link_libraries(my_reader PRIVATE book_core dictionary_core reader_domain)
```

### 本地编译并运行 Quickstart 示例

```bash
cmake -S . -B build \
  -DCMAKE_BUILD_TYPE=Release \
  -DREADER_CORE_BUILD_TESTS=ON \
  -DREADER_CORE_BUILD_EXAMPLES=ON
cmake --build build -j
./build/examples/reader_core_quickstart_demo
```

---

## 2. BookCore 渲染主链路（EPUB / MOBI → 场景 → 分页 → 自绘）

`BookCore` 不直接访问文件系统、ZIP 库或图形 API，宿主只需实现两个极薄的抽象边界：

1. **`bookcore::ResourceProvider`**：按路径流式提供书籍资源（可对接 ZIP 读取器、解包目录或内存数据）。
2. **`bookcore::html::Platform`**：提供字体度量/塑形、CSS 读取与图片尺寸查询。

### 第 1 步：解析 EPUB 2 / EPUB 3 出版物

头文件：`book/core/epub_publication.h`

```cpp
#include "book/core/epub_publication.h"

class ZipResourceProvider final : public bookcore::ResourceProvider {
public:
    std::optional<bookcore::ResourceInfo> describe(std::string_view href) const override {
        // 若 ZIP 或目录中存在该路径，返回其 byte_size
    }
    bool read(std::string_view href, const bookcore::ResourceReadCallback& cb) override {
        // 将文件字节分片传给 cb(ResourceChunk{ptr, len})；cb 返回 false 时中止读取
    }
};

ZipResourceProvider provider(/*...*/);
bookcore::epub::Publication pub = bookcore::epub::open_publication(provider);
// 可直接读取：
//   pub.metadata.title / author / language / identifier
//   pub.cover_href          (封面路径)
//   pub.spine               (按阅读顺序排列的章节列表)
//   pub.table_of_contents   (多级目录树 NavigationNode)
//   pub.landmarks           (封面、正文、附录等入口)
//   pub.page_list           (出版物标注的页码，可包含罗马数字)
//   pub.page_progression    (从左到右 / 从右到左翻页方向)
```

为同一本书创建一个 `bookcore::epub::NavigationIndex index(pub)`。导航项有
`node.target` 时，用 `index.spine_indices(*node.target)` 查询书脊位置。若唯一匹配，
打开对应文档，使用 `SceneInteractionIndex::element_anchor(node.target->fragment)`
查找当前位置。空片段表示文档开头。找不到指定片段时应告知宿主定位失败。重复的书脊项
需要宿主结合上下文选择。字号、屏幕或分栏改变后按同一目标重新查找。
参见[混合版式样书与 C++ 示例](../conformance/navigation/README.md)。

需要朗读时，在排版前让 `Platform::wants_reading_order()` 返回 `true`，
包含头文件 `book/core/html_reading.h`。使用 `ReadingIndex` 期间要保留原场景。
[朗读回调示例](../conformance/reading/README.md)展示如何将系统返回的 UTF-16
位置换算为 UTF-8 原文范围，再取得当前版面的选区。

书中有录音时，在进入章节后调用 `read_media_overlay(provider, pub, spine_index)`。
用 `OverlayTimeline` 换算播放时间，用 `OverlayTextIndex` 查询当前版面的高亮或由选区
找回录音。换字号后只需重建与版面有关的索引。参见[接入示例和音轨](../conformance/overlays/README.md)。

读取加密或混淆字体清单（`META-INF/encryption.xml`）

```cpp
auto encrypted_fonts = bookcore::epub::read_encrypted_font_resources(provider);
```

### 第 2 步：解包 Kindle MOBI / AZW / AZW3

头文件：`book/core/mobi_publication.h`

```cpp
#include "book/core/mobi_publication.h"

auto result = bookcore::mobi::extract_publication_directory(
    "/path/to/book.azw3", "/path/to/cache/book-dir");
if (result.ok()) {
    // 解包后的目录直接符合 BookCore 出版物规范，
    // 后续可直接复用与 EPUB 完全相同的 open_publication() 链路！
}
```

### 第 3 步：内嵌字体规范化（去混淆 + WOFF / WOFF2 解码）

头文件：`book/core/font_obfuscation.h`、`book/core/font_woff.h`

```cpp
#include "book/core/font_obfuscation.h"
#include "book/core/font_woff.h"

// 1. 若字体在 encryption.xml 中声明了 IDPF / Adobe 混淆，原地还原
bookcore::fonts::transform_obfuscated_font(font_bytes, algorithm, identifier);

// 2. WOFF 1.0 -> 标准 SFNT (TTF/OTF)
std::size_t sfnt_size = bookcore::fonts::woff_decoded_size(font_bytes);
std::vector<std::uint8_t> sfnt(sfnt_size);
bookcore::fonts::decode_woff(font_bytes, sfnt);

// 或 WOFF 2.0 -> SFNT/TTC
std::vector<std::uint8_t> sfnt2 = bookcore::fonts::decode_woff2(font_bytes);
```

### 第 4 步：执行章节 HTML/CSS 排版，生成连续场景 `Scene`

头文件：`book/core/html_document.h`

继承 `bookcore::html::Platform`（仅需实现 `font_face`、`font`、`measure`、`resolve`、`read_css`、`image_size` 六个纯虚函数；生产环境建议同时覆写 `shape` 并接入 `book/core/text_engine.h` 的 HarfBuzz + FreeType 塑形引擎）：

```cpp
#include "book/core/html_document.h"

const bookcore::html::Scene scene = bookcore::html::layout(
    chapter_xhtml,
    chapter_href,
    viewport_width_css_px,
    viewport_height_css_px,
    my_platform,
    /*reader_styles=*/"body { line-height: 1.7; }",
    pub.metadata.language);
```

对于超长章节，可调用 `bookcore::html::layout_staged(...)`：当首屏可视区域绘制完成后立即通过 `preview_ready` 回调上屏，后台继续完成整章权威场景。

### 第 5 步：确定性分页与单页合成

头文件：`book/core/html_pagination.h`

`BookCore` 在不可变连续场景之上执行零重塑分页，不复制绘制指令、不重新塑形字形：

```cpp
#include "book/core/html_pagination.h"

bookcore::html::PaginationConfig cfg;
cfg.viewport_height = viewport_height_css_px;
cfg.inset_top = 16.0f;
cfg.inset_bottom = 16.0f;

// 1. 计算整章合法分页切片（支持跨页表头/表尾重复、脚注提升、多栏与 Flex 保护）
std::vector<bookcore::html::PageSlice> pages =
    bookcore::html::paginate_continuous_scene(scene, cfg);

// 2. 将第 i 页合成为有序的裁剪/平移片段列表
bookcore::html::PageComposition page =
    bookcore::html::compose_page(scene, pages[i], cfg);
```

滚动阅读模式下如需“点按翻一屏”，可构造 `bookcore::html::ContinuousPageStepIndex(scene)` 并以 `O(log n)` 复杂度调用 `.step(current_top, PageStepDirection::Forward, cfg)`。

### 第 6 步：将显示列表绘制到宿主画布

宿主绘制层（Android Canvas、Skia、CoreGraphics、Direct2D 或 HTML5 Canvas）按 `page.fragments` 顺序回放 `scene.commands`：

```cpp
canvas.save();
canvas.clipRect(page.content_clip);

for (const auto& frag : page.fragments) {
    canvas.save();
    canvas.clipRect(frag.destination);
    canvas.translate(frag.destination.x - frag.source.x,
                     frag.destination.y - frag.source.y);

    for (const auto& cmd : scene.commands) {
        // 可按 cmd.box 与 frag.source 相交测试做快速视口剔除
        switch (cmd.kind) {
            case bookcore::html::CommandKind::Text:
                // 优先绘制 cmd.shaped_text（精确 HarfBuzz 字形与位置），
                // 原点为 (cmd.text_x + cmd.text_offset_x, cmd.text_baseline)；
                // 否则回退到按 cmd.font 绘制 cmd.text。
                break;
            case bookcore::html::CommandKind::Fill:
                // 用 ARGB 颜色 cmd.color 填充 cmd.box。
                break;
            case bookcore::html::CommandKind::Image:
                // 将 cmd.text 指向的已解码图片绘制到 cmd.box。
                // 若 cmd.text 是 scene.svgs 中的 key，图片就写在书的正文里：source 以 "data:" 开头时，
                // 用 book/core/embedded_image.h 的 data_url_bytes 取得图片文件，否则 source 是 SVG 文档。
                // ImageSlice 同理。
                break;
            case bookcore::html::CommandKind::Svg:
                // 调用 book/core/svg.h 光栅化 scene.svgs 中对应的矢量图。
                break;
            case bookcore::html::CommandKind::FillPath:
            case bookcore::html::CommandKind::StrokePath:
            case bookcore::html::CommandKind::ClipPath:
                // 解析平台无关路径流 cmd.path：0=move(x,y), 1=line(x,y), 2=cubic(cx1,cy1,cx2,cy2,x,y), 3=close。
                break;
            case bookcore::html::CommandKind::Clip:
                // 压入裁剪矩形 cmd.box。
                break;
            case bookcore::html::CommandKind::Restore:
                // 弹出裁剪状态。
                break;
            default:
                // 渐变、阴影、透明度组、文字装饰线等。
                break;
        }
    }
    canvas.restore();
}
canvas.restore();
```

---

## 3. 划词选中、全文搜索与可移植笔记锚点

头文件：`book/core/html_interaction.h`

```cpp
#include "book/core/html_interaction.h"

bookcore::html::SceneTextIndex text_idx(scene);
bookcore::html::SceneInteractionIndex ui_idx(scene);

// 1. 命中测试（连续场景坐标）并扩展到完整词边界
if (auto hit = text_idx.hit_test(tap_x, tap_y, /*max_distance=*/24.0f)) {
    if (auto word = text_idx.word_range(hit->cluster_begin, hit->cluster_end)) {
        std::string phrase = text_idx.selected_text(word->start, word->end);
        auto boxes = text_idx.selection_geometry(word->start, word->end);

        // 2. 捕获跨字号/跨屏幕尺寸持久有效的文本引用锚点
        if (auto sel = text_idx.capture_selector(*word)) {
            std::vector<std::uint8_t> bytes =
                bookcore::html::serialize_text_quote_selector(*sel);
            // 可存入本地数据库或同步到云端

            // 3. 在其他设备或重新排版后恢复批注
            if (auto restored = bookcore::html::deserialize_text_quote_selector(bytes)) {
                const auto result = text_idx.resolve_selector_detailed(*restored);
                if (result.resolution) {
                    const auto& range = result.resolution->range;
                    auto highlights = text_idx.selection_geometry(range.start, range.end);
                } else if (result.status == bookcore::html::TextQuoteStatus::Ambiguous) {
                    // 存在多个候选或定位依据冲突，保留原记录，请读者确认位置。
                } else {
                    // 找不到目标，保留笔记，暂不绘制高亮。
                }
            }
        }
    }
}

// 4. 章内全文检索
auto results = text_idx.find_text("关键词");

// 5. 超链接点击与目录 fragment 锚点定位
if (auto link = ui_idx.hit_test_link(tap_x, tap_y)) { /* 跳转 link->href */ }
if (auto target = ui_idx.element_anchor("chapter-2")) { /* 滚动到 target->bounds.y */ }
```

同一章的批注可复用一个索引。旧版 BQA1 数据无需转换。原有的 `resolve_selector`
在位置有歧义或目标缺失时都返回 `std::nullopt`。请将书籍和章节标识与锚点一起保存。
如果另一段文字恰好占据原地址，且选中文字和已保存的上下文完全相同，内核仍会接受该地址。
详见[批注恢复策略与批量测试](../book-core/README.md#restoring-annotations-after-edits)。

---

## 4. 离线词典查询（`dictionary-core`）

头文件：`dictionary/core/mdict.h`

```cpp
#include "dictionary/core/mdict.h"

std::string error;
auto dict = dictionary::core::Mdict::open("/path/to/oxford.mdx", &error);
if (dict) {
    const std::string word = "serendipity";
    std::span<const std::uint8_t> encoded(
        reinterpret_cast<const std::uint8_t*>(word.data()), word.size());

    std::int64_t pos = dict->lookup(encoded, word, /*strict=*/true, &error);
    if (pos >= 0) {
        std::vector<std::uint8_t> record_bytes;
        if (dict->record_at(static_cast<std::uint64_t>(pos), record_bytes, &error)) {
            // 按 dict->metadata().encoding 在宿主边界完成字符集解码
        }
    }
}
```

> 同一个 `Mdict` 类也支持打开 `.mdd` 资源包，按资源路径键提取词典内嵌图片、CSS 或发音音频。

---

## 5. 跨端同步三方合并（`reader-domain`）

头文件：`reader/domain/record_merge.h`

- **C++20 接口**：`reader::domain::merge_record(base, local, remote)`
- **C ABI（供 JNI / Swift / 鸿蒙 N-API / Embind 直接调用）**：

```c
#include "reader/domain/record_merge.h"

char* merged = NULL;
char* error = NULL;
if (reader_domain_merge_record(base_json, local_json, remote_json, &merged, &error) == 0) {
    /* 使用 merged */
    reader_domain_free(merged);
} else {
    /* 处理 error */
    reader_domain_free(error);
}
```

---

## 6. 多端交叉编译与预编译包打包

### Android NDK（兼容 Google Play 16 KB ELF 页对齐）

```bash
cmake -S . -B build-android-arm64 \
  -DCMAKE_TOOLCHAIN_FILE="$ANDROID_NDK_HOME/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI=arm64-v8a \
  -DANDROID_PLATFORM=android-26 \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_SHARED_LINKER_FLAGS="-Wl,-z,max-page-size=16384"
cmake --build build-android-arm64 -j
```

### iOS / macOS

```bash
cmake -S . -B build-ios \
  -DCMAKE_SYSTEM_NAME=iOS \
  -DCMAKE_OSX_ARCHITECTURES=arm64 \
  -DCMAKE_OSX_DEPLOYMENT_TARGET=15.0 \
  -DCMAKE_BUILD_TYPE=Release
cmake --build build-ios -j
```

### WebAssembly（Emscripten）

```bash
emcmake cmake -S . -B build-wasm \
  -DCMAKE_BUILD_TYPE=Release \
  -DREADER_CORE_BUILD_DICTIONARY=OFF
cmake --build build-wasm -j
```

### 打包多 ABI 静态库归档

在发布 tag 上编译好各切片后，可运行 `packaging/stage-native.py` 生成包含静态库、头文件、许可声明与 `ReaderCoreBinary.cmake` 的归档目录：

```bash
python3 packaging/stage-native.py android ./slices ./dist-android \
  --scope @myorg \
  --strip "$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/darwin-x86_64/bin/llvm-strip"
```

---

## 7. 统一排版入口与跨语言 C ABI

### 7.1 章节排版（C++）

头文件：`book/core/reader.h`

内核只有一套排版引擎。`bookcore::reader::layout` 处理横排、竖排、公式、分栏、表格、浮动和固定版式。`Options::continuous` 为真时输出一整条可滚动的内容，否则每页占满给定高度。

- 单处样式或元素暂不支持时，保留文字、链接、图片和锚点，并在 `Diagnostics::items` 中说明。书页不会因此打不开。
- 无效参数、资源超限和取消直接抛给调用方。
- 字体尚未到齐时 `needs_fonts` 为真。此时的结果只能临时显示，不要确认、缓存或保存续排检查点，字体到齐后重新排版。
- 判断诊断时使用结构化代码，不要匹配警告文字。

```cpp
#include "book/core/reader.h"

bookcore::reader::Options options;
options.continuous = scrolling;
options.font_supply = [&](uint32_t font, const bookcore::html::Scene& text) {
    bookcore::html::FontSupply supply;
    supply.fonts = host_fonts(font, text);   // 现在可用的字体
    supply.pending = host_loading_ranges();  // 仍在加载的字符范围
    return supply;
};
auto page = bookcore::reader::layout(chapter_xhtml, "OEBPS/ch01.xhtml", width, height, platform, options);
```

### 7.2 精简版本化 C ABI（Swift / Kotlin / ArkTS / Rust / WASM）

头文件：`book/core/reader_core_c.h`（当前 `RC_ABI_VERSION == 2`）

排版失败时会清空输出会话。无效参数返回 `RC_ERR_INVALID_ARG`，超出预算返回 `RC_ERR_LIMIT`，资源查询失败返回 `RC_ERR_NOT_FOUND`。暂不支持的内容按普通文字、链接和图片显示，并列在诊断中。

C ABI 使用不透明句柄与内置内存字体束（`rc_font_bundle_t`），所有 C++ 异常在边界处转换为 `rc_status_t` 与错误字符串，适合直接通过 FFI/JNI/N-API 绑定：

```c
#include "book/core/reader_core_c.h"

rc_font_bundle_t* fonts = rc_font_bundle_create();
rc_font_bundle_add_memory(fonts, font_bytes, font_len, "MainFont", err, sizeof(err));

rc_layout_options_t opt = rc_layout_options_default(390.0f, 844.0f);
rc_layout_session_t* session = NULL;
if (rc_layout_create(xhtml, xhtml_len, "ch01.xhtml", fonts, &opt, &session, err, sizeof(err)) == RC_OK) {
    size_t pages = rc_layout_page_count(session);
    // 可导出 Scene Cache 二进制流、检索文本、捕获与跨重排校验 TextQuoteSelector
    rc_layout_destroy(session);
}
rc_font_bundle_destroy(fonts);
```

能力位 `rc_features() & RC_FEATURE_FONT_STYLES`。使用含新符号的 SDK 时，可以在创建布局前注册同一家族的多个字形，例如
```c
rc_status_t status = rc_font_bundle_add_face(fonts, bold_bytes, bold_len,
    "MainFont-Bold", "MainFont", 700, 0, err, sizeof(err));
```
请检查每次注册的返回值。来源标识必须唯一，家族名不能为空，字重为 1–1000，斜体标志为 0 或 1。按 CSS 家族顺序、斜体是否匹配、字重差距排序，同分按注册顺序，缺字按此顺序回退。只折叠 ASCII 字母大小写。旧接口将传入的非空名称同时用作来源和家族，默认 400 正体，重复来源现在会报错。每束最多 64 个字体，每个最多 32 MiB，合计最多 128 MiB。宿主需自行注册书内字体。

C++ 宿主可继承 [NativeTextPlatform](../book-core/include/book/core/html_native_text.h)，实现资源读取和选字，通过 `register_style` 注册字体序列。每个实例最多注册 4096 次样式。

`rc_layout_create` 适合样式自包含的章节。它不会从文件系统读取资源，外链样式可能被忽略。对 EPUB 章节，使用 `rc_layout_create_with_resources`，在 options 后传入 `rc_resources_t` 指针。设置 `struct_size = sizeof(rc_resources_t)`，由宿主通过 `resolve` 在书内解析相对路径，用 `read_css` 和 `image_size` 返回 CSS 和图片固有尺寸。限制访问范围，避免直接打开书中指定的任意路径或网址。回调同步执行，不得抛异常。返回的字符串至少保留到下一次回调或排版调用结束。资源查询失败会返回 `RC_ERR_NOT_FOUND`。示例见 [C11 测试](../book-core/tests/reader_core_c_test.c)。


---

## 8. 商用与开源合规提醒

- **开源使用**：遵守 **GNU AGPL v3.0**（[`LICENSE`](../LICENSE)）并保留 [`THIRD_PARTY_NOTICES.md`](../THIRD_PARTY_NOTICES.md) 中的第三方许可声明。
- **闭源商业集成**：请申请商业授权（见 [`COMMERCIAL_LICENSE.md`](../COMMERCIAL_LICENSE.md)，联系 `feedback@answer.ac.cn`），并注意内置的 Kindle 解析库 `libmobi` 仍遵循 LGPL-3.0-or-later。
