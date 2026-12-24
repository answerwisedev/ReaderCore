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

typedef struct collected_t {
    int count, unsupported, style_ignored;
    uint32_t begin, end;
    char subject[64];
} collected_t;

static void collect(void* ctx, const rc_diagnostic_t* d) {
    collected_t* c = (collected_t*)ctx;
    assert(d->struct_size >= sizeof(rc_diagnostic_t) && d->subject && d->message);
    ++c->count;
    if (d->code == RC_DIAG_UNSUPPORTED && d->handling == RC_HANDLING_APPROXIMATED) {
        ++c->unsupported;
        c->begin = d->source_begin;
        c->end = d->source_end;
    }
    if (d->code == RC_DIAG_STYLE_IGNORED && !c->style_ignored++) {
        strncpy(c->subject, d->subject, sizeof(c->subject) - 1);
    }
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

    /* 1. Auto resolves a vertical Japanese ruby chapter to and preserves quotes across reflow. */
    const char* doc =
        "<style>html{writing-mode:vertical-rl}body,p{margin:0;font:16px/22px serif}</style>"
        "<body><p id='p1'>\xe7\xb8\xa6\xe7\xb5\x84\xe6\x98\xa5\xe3\x81\xae\xe6\x9c\x9d"
        "<ruby>\xe9\xa2\xa8<rt>\xe3\x81\x8b\xe3\x81\x9c</rt></ruby></p></body>";
    rc_layout_options_t opt = rc_layout_options_default(240.0f, 240.0f);
    rc_layout_session_t* s1 = NULL;
    assert(rc_layout_create(doc, strlen(doc), "jp.xhtml", fonts, &opt, &s1, err, sizeof(err)) == RC_OK);
    assert(s1 != NULL);
    assert(rc_layout_writing_mode(s1) == RC_WRITING_VERTICAL_RL);
    assert(rc_layout_page_count(s1) >= 1);
    assert(rc_layout_command_count(s1) > 0);
    assert(rc_layout_anchor_count(s1) >= 1);

    uint8_t* blob = NULL;
    size_t blob_len = 0;
    assert(rc_layout_serialize_scene(s1, &blob, &blob_len, err, sizeof(err)) == RC_OK);
    assert(blob != NULL && blob_len > 16);
    assert((features & RC_FEATURE_SCENE_VALIDATION) && rc_scene_cache_version() == 38);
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
    assert(rc_layout_writing_mode(s2) == RC_WRITING_HORIZONTAL_TB);
    int matched = 0;
    assert(rc_layout_verify_quote(s2, quote.exact, quote.prefix, quote.suffix, &matched, err, sizeof(err)) == RC_OK);
    assert(matched == 1);
    rc_quote_free(&quote);
    rc_layout_destroy(s2);
    rc_layout_destroy(s1);

    /* 2. A positioned box takes nothing from the text around it. */
    const char* abs_doc =
        "<body><p style='position:absolute;top:0;left:0'>Badge</p><p>Story</p></body>";
    rc_layout_session_t* s3 = NULL;
    assert(rc_layout_create(abs_doc, strlen(abs_doc), "abs.xhtml", fonts, &opt, &s3, err, sizeof(err)) == RC_OK);
    assert(rc_layout_find_text(s3, "Story", &hits, err, sizeof(err)) == RC_OK && hits == 1);
    rc_layout_destroy(s3);

    /* Vertical writing survives content that cannot be positioned. */
    const char* positioned = "<style>body{writing-mode:vertical-rl}</style>"
                             "<p style='position:absolute'>A</p>";
    rc_layout_session_t* rejected = NULL;
    assert(rc_layout_create(positioned, strlen(positioned), "v.xhtml", fonts, &opt,
                            &s3, err, sizeof(err)) == RC_OK);
    assert(rc_layout_writing_mode(s3) == RC_WRITING_VERTICAL_RL);
    assert(rc_layout_find_text(s3, "A", &hits, err, sizeof(err)) == RC_OK && hits == 1);
    rc_layout_destroy(s3);
    rc_layout_options_t forced = opt;
    forced.writing_mode = RC_WRITING_VERTICAL_LR;
    assert(rc_layout_create(abs_doc, strlen(abs_doc), "v.xhtml", fonts, &forced,
                            &s3, err, sizeof(err)) == RC_OK);
    assert(rc_layout_writing_mode(s3) == RC_WRITING_VERTICAL_LR);
    rc_layout_destroy(s3);
    /* Options of another ABI are refused, not misread. */
    forced.struct_size += 8;
    assert(rc_layout_create(abs_doc, strlen(abs_doc), "v.xhtml", fonts, &forced,
                            &rejected, err, sizeof(err)) == RC_ERR_INVALID_ARG);
    assert(!rejected);

    assert(rc_layout_create(abs_doc, SIZE_MAX, "large.xhtml", fonts, &opt,
                            &rejected, err, sizeof(err)) == RC_ERR_LIMIT);
    assert(!rejected && strstr(err, "16 MiB"));
    /* Insets wider than the page leave the paragraph readable. */
    const char* tight = "<p style='writing-mode:vertical-rl;padding:200px 0'>A</p>";
    assert(rc_layout_create(tight, strlen(tight), "narrow.xhtml", fonts, &opt,
                            &s3, err, sizeof(err)) == RC_OK);
    assert(rc_layout_find_text(s3, "A", &hits, err, sizeof(err)) == RC_OK && hits == 1);
    rc_layout_destroy(s3);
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

    /* ABI 2: diagnostics reach an independent sink before the call returns,
       with the source range of an element that is shown plainly. */
    assert(rc_features() & RC_FEATURE_LAYOUT_DIAGNOSTICS);
    {
        collected_t seen;
        memset(&seen, 0, sizeof(seen));
        rc_diagnostic_sink_t sink = { sizeof(rc_diagnostic_sink_t), &seen, collect };
        const char* vertical_abs =
            "<style>html{writing-mode:vertical-rl}</style>"
            "<body><p>A</p><p style='position:absolute'>B</p></body>";
        rc_layout_session_t* none = NULL;
        assert(rc_layout_create_v2(vertical_abs, strlen(vertical_abs), "v.xhtml", fonts, &opt,
                                   NULL, &sink, &none, err, sizeof(err)) == RC_OK);
        assert(none && seen.unsupported == 1);
        rc_layout_destroy(none);
        const char* tag = strstr(vertical_abs, "<p style='position:absolute'>");
        assert(seen.begin == (uint32_t)(tag - vertical_abs));
        assert(seen.end == seen.begin + (uint32_t)strlen("<p style='position:absolute'>"));

        memset(&seen, 0, sizeof(seen));
        const char* styled = "<body><p style='text-justify:bogus'>Plain</p></body>";
        rc_layout_session_t* ok = NULL;
        assert(rc_layout_create_v2(styled, strlen(styled), "s.xhtml", fonts, &opt,
                                   NULL, &sink, &ok, err, sizeof(err)) == RC_OK);
        assert(ok && seen.unsupported == 0);
        assert(seen.style_ignored >= 1 && !strcmp(seen.subject, "text-justify"));
        rc_layout_destroy(ok);

        rc_diagnostic_sink_t broken = { 0, &seen, collect };
        assert(rc_layout_create_v2(styled, strlen(styled), "s.xhtml", fonts, &opt,
                                   NULL, &broken, &ok, err, sizeof(err)) == RC_ERR_INVALID_ARG);
        assert(!ok);
    }

    rc_font_bundle_destroy(fonts);
    return 0;
}
