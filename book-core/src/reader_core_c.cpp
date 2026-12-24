#include "book/core/reader_core_c.h"

#include "book/core/book_core.h"
#if BOOKCORE_BUILD_HTML && BOOKCORE_BUILD_TEXT && BOOKCORE_BUILD_BIDI
#include "book/core/html_interaction.h"
#include "book/core/html_layout.h"
#include "book/core/html_native_text.h"
#include "html_dispatch.h"
#include "html_scene_limits.h"
#include "book/core/html_pagination.h"
#include "book/core/html_scene_cache.h"
#include "book/core/text_engine.h"
#endif

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace {

void write_error(char* err, size_t cap, const char* msg) {
    if (!err || cap == 0) return;
    if (!msg) { err[0] = '\0'; return; }
    const size_t n = std::min(cap - 1, std::strlen(msg));
    std::memcpy(err, msg, n);
    err[n] = '\0';
}

char* dup_cstr(const std::string& s) {
    auto* p = static_cast<char*>(std::malloc(s.size() + 1));
    if (!p) return nullptr;
    std::memcpy(p, s.data(), s.size());
    p[s.size()] = '\0';
    return p;
}

} // namespace

#if BOOKCORE_BUILD_HTML && BOOKCORE_BUILD_TEXT && BOOKCORE_BUILD_BIDI
struct rc_font_bundle_t {
    bookcore::text::TextEngine engine;
    struct Face {
        bookcore::text::FontFace shaper;
        bookcore::html::GlyphFont descriptor;
        std::string family;
    };
    std::vector<Face> faces;
    std::size_t bytes = 0;
};

struct rc_layout_session_t {
    bookcore::html::LayoutResult result;
    std::size_t page_count = 0;
};

namespace {

using namespace bookcore::html;

struct MissingResource : std::runtime_error { using std::runtime_error::runtime_error; };

std::string family_key(std::string name) {
    for (auto& c : name) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return name;
}

struct BundlePlatform final : NativeTextPlatform {
    const rc_font_bundle_t& bundle;
    const rc_resources_t* resources;
    BundlePlatform(const rc_font_bundle_t& b, const rc_resources_t* r) : bundle(b), resources(r) {}

    void font_face(const FontFace&) override {}
    Font font(const std::vector<std::string>& families, float size, int weight, bool italic,
              int, float spacing, const std::vector<FontFeature>& features) override {
        std::vector<std::string> keys;
        for (const auto& name : families) keys.push_back(family_key(name));
        using Face = rc_font_bundle_t::Face;
        std::vector<const Face*> order;
        for (const auto& face : bundle.faces) order.push_back(&face);
        const auto rank = [&](const Face* face) {
            const auto& d = face->descriptor;
            return std::tuple{std::find(keys.begin(), keys.end(), face->family) - keys.begin(),
                              d.italic != italic, std::abs(int(d.weight) - weight)};
        };
        std::stable_sort(order.begin(), order.end(),
                         [&](auto a, auto b) { return rank(a) < rank(b); });
        FontCascade fonts;
        for (const auto* face : order) {
            fonts.faces.push_back(face->shaper);
            fonts.descriptors.push_back(face->descriptor);
        }
        return register_style(std::move(fonts), size, spacing, features);
    }
    std::string resolve(const std::string& ref, const std::string& base) override {
        if (!resources || ref.empty() || ref.front() == '#') return ref;
        const char* path = resources->resolve(resources->context, ref.c_str(), base.c_str());
        if (!path || !*path) throw MissingResource("Unresolved book reference");
        return path;
    }
    std::string read_css(const std::string& path) override {
        if (!resources) return {};
        const char* css = resources->read_css ?
            resources->read_css(resources->context, path.c_str()) : nullptr;
        if (!css) throw MissingResource("Stylesheet unavailable");
        return css;
    }
    Box image_size(const std::string& path) override {
        if (!resources) return {};
        Box box;
        if (!resources->image_size ||
            !resources->image_size(resources->context, path.c_str(), &box.width, &box.height) ||
            !(box.width > 0 && box.height > 0 && std::isfinite(box.width) && std::isfinite(box.height)))
            throw MissingResource("Image dimensions unavailable");
        return box;
    }
};

rc_writing_mode_t to_c_writing(bookcore::WritingMode m) {
    switch (m) {
    case bookcore::WritingMode::VerticalRl: return RC_WRITING_VERTICAL_RL;
    case bookcore::WritingMode::VerticalLr: return RC_WRITING_VERTICAL_LR;
    default: return RC_WRITING_HORIZONTAL_TB;
    }
}

} // namespace
#else
struct rc_font_bundle_t {};
struct rc_layout_session_t {};
#endif

extern "C" {

uint32_t rc_abi_version(void) { return RC_ABI_VERSION; }

uint32_t rc_features(void) {
    uint32_t mask = 0;
#if BOOKCORE_BUILD_HTML
    mask |= RC_FEATURE_HTML;
#endif
#if BOOKCORE_BUILD_TEXT
    mask |= RC_FEATURE_TEXT;
#endif
#if BOOKCORE_BUILD_BIDI
    mask |= RC_FEATURE_BIDI;
#endif
#if BOOKCORE_ENABLE_MOBI
    mask |= RC_FEATURE_MOBI;
#endif
#if BOOKCORE_BUILD_HTML && BOOKCORE_BUILD_TEXT && BOOKCORE_BUILD_BIDI
    mask |= RC_FEATURE_FONT_STYLES | RC_FEATURE_SCENE_VALIDATION | RC_FEATURE_LAYOUT_DIAGNOSTICS;
#endif
    return mask;
}

uint32_t rc_scene_cache_version(void) {
#if BOOKCORE_BUILD_HTML && BOOKCORE_BUILD_TEXT && BOOKCORE_BUILD_BIDI
    return scene_cache_version;
#else
    return 0;
#endif
}

rc_status_t rc_scene_validate(const uint8_t* bytes, size_t len, char* err, size_t err_cap) {
    write_error(err, err_cap, "");
#if BOOKCORE_BUILD_HTML && BOOKCORE_BUILD_TEXT && BOOKCORE_BUILD_BIDI
    if (!bytes || !len) {
        write_error(err, err_cap, "Missing scene cache");
        return RC_ERR_INVALID_ARG;
    }
    if (len > 256u * 1024 * 1024) {
        write_error(err, err_cap, "Scene exceeds 256 MiB");
        return RC_ERR_LIMIT;
    }
    try {
        (void)deserialize_scene({bytes, len});
        return RC_OK;
    } catch (const std::invalid_argument& e) {
        write_error(err, err_cap, e.what());
        return RC_ERR_INVALID_ARG;
    } catch (const std::length_error& e) {
        write_error(err, err_cap, e.what());
        return RC_ERR_LIMIT;
    } catch (const std::exception& e) {
        write_error(err, err_cap, e.what());
        return RC_ERR_INTERNAL;
    } catch (...) {
        write_error(err, err_cap, "Unknown scene error");
        return RC_ERR_INTERNAL;
    }
#else
    (void)bytes; (void)len;
    write_error(err, err_cap, "Scene cache unavailable");
    return RC_ERR_UNSUPPORTED;
#endif
}

void rc_free(void* ptr) { std::free(ptr); }

rc_layout_options_t rc_layout_options_default(float width, float height) {
    rc_layout_options_t opt{};
    opt.struct_size = sizeof(rc_layout_options_t);
    opt.width = width;
    opt.height = height;
    opt.writing_mode = RC_WRITING_AUTO;
    opt.paragraph_strategy = RC_PARAGRAPH_GREEDY;
    opt.continuous = 0;
    opt.reader_css = nullptr;
    opt.language = nullptr;
    return opt;
}

rc_font_bundle_t* rc_font_bundle_create(void) {
    try { return new rc_font_bundle_t(); }
    catch (...) { return nullptr; }
}

rc_status_t rc_font_bundle_add_memory(rc_font_bundle_t* bundle,
                                      const uint8_t* data, size_t size,
                                      const char* name,
                                      char* err, size_t err_cap) {
    if (name && *name)
        return rc_font_bundle_add_face(bundle, data, size, name, name, 400, 0, err, err_cap);
#if BOOKCORE_BUILD_HTML && BOOKCORE_BUILD_TEXT && BOOKCORE_BUILD_BIDI
    if (bundle && !bundle->faces.empty()) {
        char key[48];
        std::snprintf(key, sizeof(key), "memory-font-%zu", bundle->faces.size());
        return rc_font_bundle_add_face(bundle, data, size, key, "memory-font", 400, 0, err, err_cap);
    }
#endif
    return rc_font_bundle_add_face(bundle, data, size, "memory-font", "memory-font", 400, 0, err, err_cap);
}

rc_status_t rc_font_bundle_add_face(rc_font_bundle_t* bundle,
                                    const uint8_t* data, size_t size,
                                    const char* source, const char* family,
                                    uint16_t weight, int italic,
                                    char* err, size_t err_cap) {
    write_error(err, err_cap, "");
#if BOOKCORE_BUILD_HTML && BOOKCORE_BUILD_TEXT && BOOKCORE_BUILD_BIDI
    if (!bundle || !data || size == 0 || !source || !*source || !family || !*family ||
        weight < 1 || weight > 1000 || (italic != 0 && italic != 1)) {
        write_error(err, err_cap, "Invalid font data, source, family or style");
        return RC_ERR_INVALID_ARG;
    }
    try {
        if (bundle->faces.size() >= 64 || size > 32u * 1024 * 1024 ||
            size > 128u * 1024 * 1024 - bundle->bytes)
            throw std::length_error("Font budget exceeded (64 faces, 32 MiB each, 128 MiB total)");
        for (const auto& face : bundle->faces)
            if (face.descriptor.source == source)
                throw std::invalid_argument("Duplicate font source");
        auto face = bundle->engine.load_font(std::span<const uint8_t>(data, size));
        bundle->faces.push_back({std::move(face), {source, 0, weight, italic != 0, {}}, family_key(family)});
        bundle->bytes += size;
        return RC_OK;
    } catch (const std::invalid_argument& e) {
        write_error(err, err_cap, e.what());
        return RC_ERR_INVALID_ARG;
    } catch (const std::length_error& e) {
        write_error(err, err_cap, e.what());
        return RC_ERR_LIMIT;
    } catch (const std::exception& e) {
        write_error(err, err_cap, e.what());
        return RC_ERR_INTERNAL;
    }
#else
    (void)bundle; (void)data; (void)size; (void)source; (void)family; (void)weight; (void)italic;
    write_error(err, err_cap, "HTML/text engine disabled at build time");
    return RC_ERR_UNSUPPORTED;
#endif
}

void rc_font_bundle_destroy(rc_font_bundle_t* bundle) { delete bundle; }

rc_status_t rc_layout_create(const char* source_utf8, size_t source_len,
                             const char* path,
                             const rc_font_bundle_t* fonts,
                             const rc_layout_options_t* options,
                             rc_layout_session_t** out_session,
                             char* err, size_t err_cap) {
    return rc_layout_create_with_resources(source_utf8, source_len, path, fonts, options,
                                           nullptr, out_session, err, err_cap);
}

rc_status_t rc_layout_create_with_resources(const char* source_utf8, size_t source_len,
                             const char* path,
                             const rc_font_bundle_t* fonts,
                             const rc_layout_options_t* options,
                             const rc_resources_t* resources,
                             rc_layout_session_t** out_session,
                             char* err, size_t err_cap) {
    return rc_layout_create_v2(source_utf8, source_len, path, fonts, options, resources,
                               nullptr, out_session, err, err_cap);
}

#if BOOKCORE_BUILD_HTML && BOOKCORE_BUILD_TEXT && BOOKCORE_BUILD_BIDI
namespace {
void deliver(const rc_diagnostic_sink_t* sink, const LayoutDiagnostic& item) {
    if (!sink) return;
    rc_diagnostic_t out{};
    out.struct_size = sizeof(rc_diagnostic_t);
    out.code = static_cast<std::uint32_t>(item.code);
    out.handling = static_cast<std::uint32_t>(item.handling);
    out.subject = item.subject.c_str();
    out.message = item.message.c_str();
    out.source_begin = item.source_begin;
    out.source_end = item.source_end;
    out.count = item.count;
    sink->report(sink->context, &out);
}
void deliver_rejection(const rc_diagnostic_sink_t* sink, DiagnosticCode code, const char* message) {
    LayoutDiagnostic item;
    item.code = code;
    item.handling = DiagnosticHandling::Rejected;
    item.message = message;
    deliver(sink, item);
}
} // namespace
#endif

rc_status_t rc_layout_create_v2(const char* source_utf8, size_t source_len,
                                const char* path,
                                const rc_font_bundle_t* fonts,
                                const rc_layout_options_t* options,
                                const rc_resources_t* resources,
                                const rc_diagnostic_sink_t* diagnostics,
                                rc_layout_session_t** out_session,
                                char* err, size_t err_cap) {
    write_error(err, err_cap, "");
    if (out_session) *out_session = nullptr;
#if BOOKCORE_BUILD_HTML && BOOKCORE_BUILD_TEXT && BOOKCORE_BUILD_BIDI
    if (diagnostics && (diagnostics->struct_size < sizeof(rc_diagnostic_sink_t) || !diagnostics->report)) {
        write_error(err, err_cap, "Invalid diagnostic sink");
        return RC_ERR_INVALID_ARG;
    }
    if (!source_utf8 || !fonts || !options || !out_session ||
        (resources && (resources->struct_size < sizeof(rc_resources_t) || !resources->resolve)) ||
        options->struct_size != sizeof(rc_layout_options_t) ||
        !(options->width > 0 && std::isfinite(options->width)) ||
        !(options->height > 0 && std::isfinite(options->height)) ||
        fonts->faces.empty()) {
        write_error(err, err_cap, "Invalid layout arguments or empty font bundle");
        return RC_ERR_INVALID_ARG;
    }
    try {
        // Check the byte budget before allocating the host-supplied length.
        if (source_len > detail::html_source_limit)
            throw std::length_error("HTML source exceeds 16 MiB");
        if (options->reader_css && std::strlen(options->reader_css) > detail::reader_style_limit)
            throw std::length_error("Reader stylesheet exceeds 256 KiB");
        BundlePlatform platform(*fonts, resources);
        FontResolver resolve = [&platform](std::uint32_t id) {
            return platform.font_cascade(id);
        };
        LayoutOptions opt;
        switch (options->writing_mode) {
        case RC_WRITING_HORIZONTAL_TB: opt.page.writing_mode = bookcore::WritingMode::HorizontalTb; break;
        case RC_WRITING_VERTICAL_RL: opt.page.writing_mode = bookcore::WritingMode::VerticalRl; break;
        case RC_WRITING_VERTICAL_LR: opt.page.writing_mode = bookcore::WritingMode::VerticalLr; break;
        default: opt.page.writing_mode.reset(); break;
        }
        opt.page.paragraph = options->paragraph_strategy == RC_PARAGRAPH_OPTIMIZED
            ? ParagraphStrategy::Optimized : ParagraphStrategy::Greedy;
        opt.page.continuous = options->continuous != 0;
        if (options->reader_css) opt.reader_styles = options->reader_css;
        if (options->language) opt.document_language = options->language;

        const std::string src(source_utf8, source_len);
        const std::string doc_path = path ? std::string(path) : std::string("chapter.xhtml");
        auto session = std::make_unique<rc_layout_session_t>();
        session->result = layout_chapter(src, doc_path, options->width, options->height,
                                      platform, std::move(resolve), std::move(opt));
        if (options->continuous) {
            session->page_count = 1;
        } else {
            PaginationConfig cfg;
            cfg.viewport_height = options->height;
            PaginationCursor pager(session->result.scene, cfg);
            while (pager.next()) ++session->page_count;
        }
        for (const auto& item : session->result.diagnostics.items) deliver(diagnostics, item);
        *out_session = session.release();
        return RC_OK;
    } catch (const UnsupportedLayout& e) {
        write_error(err, err_cap, e.what());
        deliver_rejection(diagnostics, DiagnosticCode::FontSupplyFailed, e.what());
        return RC_ERR_UNSUPPORTED;
    } catch (const MissingResource& e) {
        write_error(err, err_cap, e.what());
        deliver_rejection(diagnostics, DiagnosticCode::ResourceUnavailable, e.what());
        return RC_ERR_NOT_FOUND;
    } catch (const std::invalid_argument& e) {
        write_error(err, err_cap, e.what());
        return RC_ERR_INVALID_ARG;
    } catch (const std::length_error& e) {
        write_error(err, err_cap, e.what());
        deliver_rejection(diagnostics, DiagnosticCode::LimitReached, e.what());
        return RC_ERR_LIMIT;
    } catch (const std::exception& e) {
        write_error(err, err_cap, e.what());
        return RC_ERR_INTERNAL;
    }
#else
    (void)resources; (void)diagnostics; (void)source_utf8; (void)source_len; (void)path; (void)fonts; (void)options;
    write_error(err, err_cap, "HTML/text engine disabled at build time");
    return RC_ERR_UNSUPPORTED;
#endif
}

void rc_layout_destroy(rc_layout_session_t* session) { delete session; }

rc_writing_mode_t rc_layout_writing_mode(const rc_layout_session_t* session) {
#if BOOKCORE_BUILD_HTML && BOOKCORE_BUILD_TEXT && BOOKCORE_BUILD_BIDI
    return session ? to_c_writing(session->result.diagnostics.writing_mode) : RC_WRITING_HORIZONTAL_TB;
#else
    (void)session;
    return RC_WRITING_HORIZONTAL_TB;
#endif
}

size_t rc_layout_page_count(const rc_layout_session_t* session) {
#if BOOKCORE_BUILD_HTML && BOOKCORE_BUILD_TEXT && BOOKCORE_BUILD_BIDI
    return session ? session->page_count : 0;
#else
    (void)session;
    return 0;
#endif
}

size_t rc_layout_command_count(const rc_layout_session_t* session) {
#if BOOKCORE_BUILD_HTML && BOOKCORE_BUILD_TEXT && BOOKCORE_BUILD_BIDI
    return session ? session->result.scene.commands.size() : 0;
#else
    (void)session;
    return 0;
#endif
}

size_t rc_layout_anchor_count(const rc_layout_session_t* session) {
#if BOOKCORE_BUILD_HTML && BOOKCORE_BUILD_TEXT && BOOKCORE_BUILD_BIDI
    return session ? session->result.scene.anchors.size() : 0;
#else
    (void)session;
    return 0;
#endif
}

size_t rc_layout_link_count(const rc_layout_session_t* session) {
#if BOOKCORE_BUILD_HTML && BOOKCORE_BUILD_TEXT && BOOKCORE_BUILD_BIDI
    return session ? session->result.scene.links.size() : 0;
#else
    (void)session;
    return 0;
#endif
}

rc_status_t rc_layout_serialize_scene(const rc_layout_session_t* session,
                                      uint8_t** out_bytes, size_t* out_len,
                                      char* err, size_t err_cap) {
    write_error(err, err_cap, "");
    if (out_bytes) *out_bytes = nullptr;
    if (out_len) *out_len = 0;
#if BOOKCORE_BUILD_HTML && BOOKCORE_BUILD_TEXT && BOOKCORE_BUILD_BIDI
    if (!session || !out_bytes || !out_len) {
        write_error(err, err_cap, "Invalid serialize arguments");
        return RC_ERR_INVALID_ARG;
    }
    try {
        const auto bytes = serialize_scene(session->result.scene);
        auto* buf = static_cast<uint8_t*>(std::malloc(bytes.size()));
        if (!buf && !bytes.empty()) {
            write_error(err, err_cap, "Out of memory");
            return RC_ERR_INTERNAL;
        }
        if (!bytes.empty()) std::memcpy(buf, bytes.data(), bytes.size());
        *out_bytes = buf;
        *out_len = bytes.size();
        return RC_OK;
    } catch (const std::exception& e) {
        write_error(err, err_cap, e.what());
        return RC_ERR_INTERNAL;
    }
#else
    (void)session;
    write_error(err, err_cap, "HTML/text engine disabled at build time");
    return RC_ERR_UNSUPPORTED;
#endif
}

rc_status_t rc_layout_find_text(const rc_layout_session_t* session,
                                const char* needle_utf8,
                                size_t* out_count,
                                char* err, size_t err_cap) {
    write_error(err, err_cap, "");
    if (out_count) *out_count = 0;
#if BOOKCORE_BUILD_HTML && BOOKCORE_BUILD_TEXT && BOOKCORE_BUILD_BIDI
    if (!session || !needle_utf8 || !out_count) {
        write_error(err, err_cap, "Invalid search arguments");
        return RC_ERR_INVALID_ARG;
    }
    try {
        const SceneTextIndex idx(session->result.scene);
        *out_count = idx.count_text(needle_utf8);
        return RC_OK;
    } catch (const std::exception& e) {
        write_error(err, err_cap, e.what());
        return RC_ERR_INTERNAL;
    }
#else
    (void)session; (void)needle_utf8;
    write_error(err, err_cap, "HTML/text engine disabled at build time");
    return RC_ERR_UNSUPPORTED;
#endif
}

rc_status_t rc_layout_capture_quote(const rc_layout_session_t* session,
                                    const char* needle_utf8,
                                    size_t occurrence,
                                    rc_quote_t* out_quote,
                                    char* err, size_t err_cap) {
    write_error(err, err_cap, "");
    if (out_quote) *out_quote = rc_quote_t{nullptr, nullptr, nullptr};
#if BOOKCORE_BUILD_HTML && BOOKCORE_BUILD_TEXT && BOOKCORE_BUILD_BIDI
    if (!session || !needle_utf8 || !out_quote) {
        write_error(err, err_cap, "Invalid capture quote arguments");
        return RC_ERR_INVALID_ARG;
    }
    try {
        const SceneTextIndex idx(session->result.scene);
        const auto hit = idx.text_occurrence(needle_utf8, occurrence);
        if (!hit) {
            write_error(err, err_cap, "Text occurrence not found");
            return RC_ERR_NOT_FOUND;
        }
        const auto quote = idx.capture_selector(*hit);
        if (!quote) {
            write_error(err, err_cap, "Could not capture text quote");
            return RC_ERR_NOT_FOUND;
        }
        if (!quote->exact_complete) {
            write_error(err, err_cap, "Quote exceeds the exact text limit");
            return RC_ERR_LIMIT;
        }
        out_quote->exact = dup_cstr(quote->exact);
        out_quote->prefix = dup_cstr(quote->start.prefix);
        out_quote->suffix = dup_cstr(quote->end.suffix);
        if (!out_quote->exact || !out_quote->prefix || !out_quote->suffix) {
            rc_quote_free(out_quote);
            write_error(err, err_cap, "Out of memory");
            return RC_ERR_INTERNAL;
        }
        return RC_OK;
    } catch (const std::exception& e) {
        write_error(err, err_cap, e.what());
        return RC_ERR_INTERNAL;
    }
#else
    (void)session; (void)needle_utf8; (void)occurrence;
    write_error(err, err_cap, "HTML/text engine disabled at build time");
    return RC_ERR_UNSUPPORTED;
#endif
}

void rc_quote_free(rc_quote_t* quote) {
    if (!quote) return;
    std::free(quote->exact);
    std::free(quote->prefix);
    std::free(quote->suffix);
    quote->exact = quote->prefix = quote->suffix = nullptr;
}

rc_status_t rc_layout_verify_quote(const rc_layout_session_t* session,
                                   const char* exact,
                                   const char* prefix,
                                   const char* suffix,
                                   int* out_matched,
                                   char* err, size_t err_cap) {
    write_error(err, err_cap, "");
    if (out_matched) *out_matched = 0;
#if BOOKCORE_BUILD_HTML && BOOKCORE_BUILD_TEXT && BOOKCORE_BUILD_BIDI
    if (!session || !exact || !out_matched) {
        write_error(err, err_cap, "Invalid verify quote arguments");
        return RC_ERR_INVALID_ARG;
    }
    try {
        TextQuoteSelector selector;
        selector.exact = exact;
        if (prefix) selector.start.prefix = prefix;
        if (suffix) selector.end.suffix = suffix;
        const auto resolved = resolve_text_quote_detailed(session->result.scene, selector);
        *out_matched = resolved.status == TextQuoteStatus::Resolved ? 1 : 0;
        return RC_OK;
    } catch (const std::exception& e) {
        write_error(err, err_cap, e.what());
        return RC_ERR_INTERNAL;
    }
#else
    (void)session; (void)exact; (void)prefix; (void)suffix;
    write_error(err, err_cap, "HTML/text engine disabled at build time");
    return RC_ERR_UNSUPPORTED;
#endif
}

} // extern "C"
