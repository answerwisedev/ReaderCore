#include "book/core/reader_core_c.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t* read_file_bytes(const char* path, size_t* out_size) {
    FILE* f = fopen(path, "rb");
    assert(f != NULL);
    assert(fseek(f, 0, SEEK_END) == 0);
    long sz = ftell(f);
    assert(sz > 0);
    assert(fseek(f, 0, SEEK_SET) == 0);
    uint8_t* buf = (uint8_t*)malloc((size_t)sz);
    assert(buf != NULL);
    assert(fread(buf, 1, (size_t)sz, f) == (size_t)sz);
    fclose(f);
    *out_size = (size_t)sz;
    return buf;
}

static const char* resolve_book(void* ctx, const char* ref, const char* base) {
    (void)ctx;
    if (strcmp(base, "book/page.xhtml") != 0) return NULL;
    if (!strcmp(ref, "style.css")) return "book/style.css";
    if (!strcmp(ref, "cover.png")) return "book/cover.png";
    return NULL;
}

static const char* read_book_css(void* ctx, const char* path) {
    (void)ctx;
    return !strcmp(path, "book/style.css") ? "html{writing-mode:vertical-rl}" : NULL;
}

static int cover_size(void* ctx, const char* path, float* width, float* height) {
    if (strcmp(path, "book/cover.png")) return 0;
    ++*(int*)ctx;
    *width = 70;
    *height = 90;
    return 1;
}

int main(int argc, char** argv) {
    assert(argc == 2);
    assert(rc_abi_version() == RC_ABI_VERSION);
    const uint32_t features = rc_features();
    assert((features & RC_FEATURE_HTML) != 0);
    assert((features & RC_FEATURE_TEXT) != 0);
    assert((features & RC_FEATURE_BIDI) != 0);
    assert((features & RC_FEATURE_FONT_STYLES) != 0);

    size_t font_len = 0;
    uint8_t* font_bytes = read_file_bytes(argv[1], &font_len);

    rc_font_bundle_t* fonts = rc_font_bundle_create();
    assert(fonts != NULL);
    char err[256] = {0};
    assert(rc_font_bundle_add_memory(fonts, font_bytes, font_len, "FieldJP", err, sizeof(err)) == RC_OK);
    assert(rc_font_bundle_add_face(fonts, font_bytes, font_len, "FieldJP-bold", "FieldJP",
                                   700, 0, err, sizeof(err)) == RC_OK);
    free(font_bytes);

    /* 1. Flow-first Auto resolves vertical Japanese ruby chapter to Flow and preserves quotes across reflow. */
    const char* doc =
        "<style>html{writing-mode:vertical-rl}body,p{margin:0;font:16px/22px serif}</style>"
        "<body><p id='p1'>\xe7\xb8\xa6\xe7\xb5\x84\xe6\x98\xa5\xe3\x81\xae\xe6\x9c\x9d"
        "<ruby>\xe9\xa2\xa8<rt>\xe3\x81\x8b\xe3\x81\x9c</rt></ruby></p></body>";
    rc_layout_options_t opt = rc_layout_options_default(240.0f, 240.0f);
    rc_layout_session_t* s1 = NULL;
    assert(rc_layout_create(doc, strlen(doc), "jp.xhtml", fonts, &opt, &s1, err, sizeof(err)) == RC_OK);
    assert(s1 != NULL);
    assert(rc_layout_resolved_engine(s1) == RC_ENGINE_FLOW);
    assert(strlen(rc_layout_fallback_reason(s1)) == 0);
    assert(rc_layout_writing_mode(s1) == RC_WRITING_VERTICAL_RL);
    assert(rc_layout_page_count(s1) >= 1);
    assert(rc_layout_command_count(s1) > 0);
    assert(rc_layout_anchor_count(s1) >= 1);

    uint8_t* blob = NULL;
    size_t blob_len = 0;
    assert(rc_layout_serialize_scene(s1, &blob, &blob_len, err, sizeof(err)) == RC_OK);
    assert(blob != NULL && blob_len > 16);
    assert((features & RC_FEATURE_SCENE_VALIDATION) && rc_scene_cache_version() == 36);
    assert(rc_scene_validate(blob, blob_len, err, sizeof(err)) == RC_OK && !*err);
    assert(rc_scene_validate(blob, SIZE_MAX, err, sizeof(err)) == RC_ERR_LIMIT);
    assert(rc_scene_validate(blob, 6, err, sizeof(err)) == RC_ERR_INVALID_ARG && *err);
    blob[8] ^= 1;
    assert(rc_scene_validate(blob, blob_len, err, sizeof(err)) == RC_ERR_INVALID_ARG && strstr(err, "version"));
    blob[8] ^= 1;
    blob[blob_len-1] ^= 1;
    assert(rc_scene_validate(blob, blob_len, err, sizeof(err)) == RC_ERR_INVALID_ARG && strstr(err, "checksum"));
    rc_free(blob);

    /* Capture quote in vertical-rl and verify after reflowing into horizontal-tb! */
    const char* needle = "\xe6\x98\xa5\xe3\x81\xae\xe6\x9c\x9d"; /* 春の朝 */
    size_t hits = 0;
    assert(rc_layout_find_text(s1, needle, &hits, err, sizeof(err)) == RC_OK && hits == 1);
    rc_quote_t quote = {0};
    assert(rc_layout_capture_quote(s1, needle, 0, &quote, err, sizeof(err)) == RC_OK);
    assert(strcmp(quote.exact, needle) == 0);

    rc_layout_options_t opt_h = rc_layout_options_default(320.0f, 480.0f);
    opt_h.writing_mode = RC_WRITING_HORIZONTAL_TB;
    rc_layout_session_t* s2 = NULL;
    assert(rc_layout_create(doc, strlen(doc), "jp.xhtml", fonts, &opt_h, &s2, err, sizeof(err)) == RC_OK);
    assert(rc_layout_resolved_engine(s2) == RC_ENGINE_FLOW);
    assert(rc_layout_writing_mode(s2) == RC_WRITING_HORIZONTAL_TB);
    int matched = 0;
    assert(rc_layout_verify_quote(s2, quote.exact, quote.prefix, quote.suffix, &matched, err, sizeof(err)) == RC_OK);
    assert(matched == 1);
    rc_quote_free(&quote);
    rc_layout_destroy(s2);
    rc_layout_destroy(s1);

    /* 2. Unsupported Flow construct falls back cleanly to Rich with diagnostic reason. */
    const char* abs_doc =
        "<body><p style='position:absolute;top:0;left:0'>Badge</p><p>Story</p></body>";
    rc_layout_session_t* s3 = NULL;
    assert(rc_layout_create(abs_doc, strlen(abs_doc), "abs.xhtml", fonts, &opt, &s3, err, sizeof(err)) == RC_OK);
    assert(rc_layout_resolved_engine(s3) == RC_ENGINE_RICH);
    assert(strlen(rc_layout_fallback_reason(s3)) > 0);
    assert(rc_layout_find_text(s3, "Story", &hits, err, sizeof(err)) == RC_OK && hits == 1);
    rc_layout_destroy(s3);

    /* Rich cannot preserve vertical writing when Flow rejects positioning. */
    const char* positioned = "<style>body{writing-mode:vertical-rl}</style>"
                             "<p style='position:absolute'>A</p>";
    rc_layout_session_t* rejected = NULL;
    assert(rc_layout_create(positioned, strlen(positioned), "v.xhtml", fonts, &opt,
                            &rejected, err, sizeof(err)) == RC_ERR_UNSUPPORTED);
    assert(!rejected && *err);
    rc_layout_options_t forced = opt;
    forced.writing_mode = RC_WRITING_VERTICAL_LR;
    assert(rc_layout_create(abs_doc, strlen(abs_doc), "v.xhtml", fonts, &forced,
                            &rejected, err, sizeof(err)) == RC_ERR_UNSUPPORTED);
    assert(!rejected);

    assert(rc_layout_create(abs_doc, SIZE_MAX, "large.xhtml", fonts, &opt,
                            &rejected, err, sizeof(err)) == RC_ERR_LIMIT);
    assert(!rejected && strstr(err, "16 MiB"));
    const char* tight = "<p style='padding:0 200px'>A</p>";
    assert(rc_layout_create(tight, strlen(tight), "narrow.xhtml", fonts, &opt,
                            &rejected, err, sizeof(err)) == RC_ERR_LIMIT);
    assert(!rejected);
    rc_layout_options_t invalid = opt;
    invalid.width = 0;
    assert(rc_layout_create(abs_doc, strlen(abs_doc), "invalid.xhtml", fonts, &invalid,
                            &rejected, err, sizeof(err)) == RC_ERR_INVALID_ARG);
    assert(!rejected);

    /* The C API reports all occurrences, including those beyond the
       default vector limit of the C++ convenience search. */
    char repeated[1100] = "<p>";
    for (int i = 0; i < 300; ++i) strcat(repeated, "A ");
    strcat(repeated, "end</p>");
    rc_layout_session_t* many = NULL;
    assert(rc_layout_create(repeated, strlen(repeated), "many.xhtml", fonts, &opt_h,
                            &many, err, sizeof(err)) == RC_OK);
    assert(rc_layout_find_text(many, "A", &hits, err, sizeof(err)) == RC_OK);
    assert(hits == 300);
    assert(rc_layout_capture_quote(many, "A", 299, &quote, err, sizeof(err)) == RC_OK);
    assert(strstr(quote.suffix, "end") != NULL);
    rc_quote_free(&quote);
    assert(rc_layout_capture_quote(many, "A", 300, &quote, err, sizeof(err)) == RC_ERR_NOT_FOUND);
    assert(rc_layout_capture_quote(many, "A", SIZE_MAX, &quote, err, sizeof(err)) == RC_ERR_NOT_FOUND);
    rc_layout_destroy(many);
    const char* linked = "<html><head><link rel='stylesheet' href='style.css'/></head>"
                         "<body><p>A</p><img src='cover.png'/></body></html>";
    int sizes = 0;
    rc_resources_t resources = {sizeof(rc_resources_t), &sizes, resolve_book, read_book_css, cover_size};
    rc_layout_session_t* book = NULL;
    assert(rc_layout_create_with_resources(linked, strlen(linked), "book/page.xhtml", fonts, &opt,
                                           &resources, &book, err, sizeof(err)) == RC_OK);
    assert(rc_layout_writing_mode(book) == RC_WRITING_VERTICAL_RL);
    assert(sizes > 0);
    rc_layout_destroy(book);
    resources.image_size = NULL;
    assert(rc_layout_create_with_resources(linked, strlen(linked), "book/page.xhtml", fonts, &opt,
                                           &resources, &book, err, sizeof(err)) == RC_ERR_NOT_FOUND);
    assert(!book && strstr(err, "Image"));
    resources.read_css = NULL;
    assert(rc_layout_create_with_resources(linked, strlen(linked), "book/page.xhtml", fonts, &opt,
                                           &resources, &book, err, sizeof(err)) == RC_ERR_NOT_FOUND);
    assert(!book && strstr(err, "Stylesheet"));
    resources.struct_size = 0;
    assert(rc_layout_create_with_resources(linked, strlen(linked), "book/page.xhtml", fonts, &opt,
                                           &resources, &book, err, sizeof(err)) == RC_ERR_INVALID_ARG);
    assert(!book);
    rc_font_bundle_destroy(fonts);
    return 0;
}
