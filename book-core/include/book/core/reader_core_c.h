#ifndef BOOK_CORE_READER_CORE_C_H
#define BOOK_CORE_READER_CORE_C_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Monotonic ABI version for cross-language bindings (Swift, Kotlin, ArkTS, WASM, Rust). */
#define RC_ABI_VERSION 2u

enum {
    RC_FEATURE_HTML = 1u << 0,
    RC_FEATURE_TEXT = 1u << 1,
    RC_FEATURE_BIDI = 1u << 2,
    RC_FEATURE_MOBI = 1u << 3,
    RC_FEATURE_FONT_STYLES = 1u << 4,
    RC_FEATURE_SCENE_VALIDATION = 1u << 5,
    RC_FEATURE_LAYOUT_DIAGNOSTICS = 1u << 6, /* ABI 2: rc_layout_create_v2 */
};

typedef enum rc_status_t {
    RC_OK = 0,
    RC_ERR_INVALID_ARG = 1,
    RC_ERR_LIMIT = 2,
    RC_ERR_UNSUPPORTED = 3,
    RC_ERR_NOT_FOUND = 4,
    RC_ERR_INTERNAL = 5,
} rc_status_t;

typedef enum rc_writing_mode_t {
    RC_WRITING_AUTO = 0,
    RC_WRITING_HORIZONTAL_TB = 1,
    RC_WRITING_VERTICAL_RL = 2,
    RC_WRITING_VERTICAL_LR = 3,
} rc_writing_mode_t;

typedef enum rc_paragraph_strategy_t {
    RC_PARAGRAPH_GREEDY = 0,
    RC_PARAGRAPH_OPTIMIZED = 1,
} rc_paragraph_strategy_t;

typedef struct rc_font_bundle_t rc_font_bundle_t;
typedef struct rc_layout_session_t rc_layout_session_t;

typedef struct rc_layout_options_t {
    uint32_t struct_size;
    float width;
    float height;
    rc_writing_mode_t writing_mode;
    rc_paragraph_strategy_t paragraph_strategy;
    int continuous;
    const char* reader_css;
    const char* language;
} rc_layout_options_t;

typedef struct rc_quote_t {
    char* exact;
    char* prefix;
    char* suffix;
} rc_quote_t;

uint32_t rc_abi_version(void);
uint32_t rc_features(void);
/* Cache format is independent of the SDK and C ABI. Zero means unavailable.
   Validation consumes borrowed bytes synchronously. Discard rejected caches
   and reflow the source. A checksum is not authentication. */
uint32_t rc_scene_cache_version(void);
rc_status_t rc_scene_validate(const uint8_t* bytes, size_t len, char* err, size_t err_cap);
void rc_free(void* ptr);

/* Self-contained font bundle backed by FreeType/HarfBuzz in-memory faces. */
rc_font_bundle_t* rc_font_bundle_create(void);
rc_status_t rc_font_bundle_add_memory(rc_font_bundle_t* bundle,
                                      const uint8_t* data, size_t size,
                                      const char* name,
                                      char* err, size_t err_cap);
/* Register a static face. source is a unique key for native painting,
   family is its CSS name. weight is 1..1000, italic is 0 or 1.
   Font bytes and strings are copied. The legacy add_memory entry uses
   its name as both key and family, with weight 400 and upright style. */
rc_status_t rc_font_bundle_add_face(rc_font_bundle_t* bundle,
                                    const uint8_t* data, size_t size,
                                    const char* source, const char* family,
                                    uint16_t weight, int italic,
                                    char* err, size_t err_cap);
void rc_font_bundle_destroy(rc_font_bundle_t* bundle);

/* Initialize rc_layout_options_t with ABI-safe defaults. ABI 2 removed the
   engine field: struct_size must match this header exactly, so options built
   against ABI 1 are refused instead of misread. */
rc_layout_options_t rc_layout_options_default(float width, float height);

/* Self-contained markup only. No filesystem or network access. Use the
   resource-aware entry point for external styles or intrinsic image sizes.
   Content that cannot be laid out as styled is shown as plain text, links
   and images, and reported to the diagnostic sink. */
rc_status_t rc_layout_create(const char* source_utf8, size_t source_len,
                             const char* path,
                             const rc_font_bundle_t* fonts,
                             const rc_layout_options_t* options,
                             rc_layout_session_t** out_session,
                             char* err, size_t err_cap);
/* Synchronous, borrowed callbacks. Inputs are untrusted book references.
   The host resolves them within its own resource sandbox. Returned strings
   must remain valid until the next callback or the end of the call. Return
   NULL on lookup failure, "" for a valid empty CSS file. For image_size
   return nonzero on success and write positive finite CSS pixel dimensions.
   Callbacks must not throw. Provide resolve when resources is non-NULL.
   Missing required resources fail the layout. NULL resources selects the
   self-contained behavior of rc_layout_create. */
typedef struct rc_resources_t {
    uint32_t struct_size;
    void* context;
    const char* (*resolve)(void* context, const char* ref, const char* base);
    const char* (*read_css)(void* context, const char* path);
    int (*image_size)(void* context, const char* path, float* width, float* height);
} rc_resources_t;

rc_status_t rc_layout_create_with_resources(const char* source_utf8, size_t source_len,
                                           const char* path,
                                           const rc_font_bundle_t* fonts,
                                           const rc_layout_options_t* options,
                                           const rc_resources_t* resources,
                                           rc_layout_session_t** out_session,
                                           char* err, size_t err_cap);

/* ABI 2: structured diagnostics. Codes and handling values are stable; the
   message is English detail for logs and must not be parsed. */
typedef enum rc_diagnostic_code_t {
    RC_DIAG_UNSUPPORTED = 1,          /* an element is shown as plain content */
    RC_DIAG_FONTS_PENDING = 3,        /* required fonts are not available yet */
    RC_DIAG_FONT_SUPPLY_FAILED = 4,   /* the font supply failed */
    RC_DIAG_FONTS_MISSING = 5,        /* glyphs drawn as missing; count is set */
    RC_DIAG_STYLE_IGNORED = 6,        /* a computed style was not applied */
    RC_DIAG_STYLE_APPROXIMATED = 7,   /* a computed style was drawn approximately */
    RC_DIAG_RESOURCE_UNAVAILABLE = 8, /* a referenced resource could not be used */
    RC_DIAG_LIMIT_REACHED = 9,        /* a budget truncated output or stopped layout */
} rc_diagnostic_code_t;

typedef enum rc_diagnostic_handling_t {
    RC_HANDLING_REJECTED = 1,
    RC_HANDLING_PROVISIONAL = 3,
    RC_HANDLING_SUBSTITUTED = 4,
    RC_HANDLING_IGNORED = 5,
    RC_HANDLING_APPROXIMATED = 6,
} rc_diagnostic_handling_t;

typedef struct rc_diagnostic_t {
    uint32_t struct_size;
    uint32_t code;          /* rc_diagnostic_code_t; ignore unknown values */
    uint32_t handling;      /* rc_diagnostic_handling_t; ignore unknown values */
    const char* subject;    /* CSS property, element, capability or ""; never NULL */
    const char* message;    /* never NULL */
    uint32_t source_begin;  /* UTF-8 byte range in the chapter source; */
    uint32_t source_end;    /* both 0 when unknown */
    uint32_t count;         /* code-specific count, otherwise 0 */
} rc_diagnostic_t;

/* Independent of the session: report runs synchronously, on the calling
   thread, before rc_layout_create_v2 returns, for success and
   rejections alike. Pointers are valid only during the call. report must not
   throw or call back into the layout session API. */
typedef struct rc_diagnostic_sink_t {
    uint32_t struct_size;
    void* context;
    void (*report)(void* context, const rc_diagnostic_t* diagnostic);
} rc_diagnostic_sink_t;

/* rc_layout_create_with_resources plus a diagnostic sink (NULL for none).
   Status codes and the no-session-on-failure rule are unchanged. */
rc_status_t rc_layout_create_v2(const char* source_utf8, size_t source_len,
                                const char* path,
                                const rc_font_bundle_t* fonts,
                                const rc_layout_options_t* options,
                                const rc_resources_t* resources,
                                const rc_diagnostic_sink_t* diagnostics,
                                rc_layout_session_t** out_session,
                                char* err, size_t err_cap);

void rc_layout_destroy(rc_layout_session_t* session);

rc_writing_mode_t rc_layout_writing_mode(const rc_layout_session_t* session);
size_t rc_layout_page_count(const rc_layout_session_t* session);
size_t rc_layout_command_count(const rc_layout_session_t* session);
size_t rc_layout_anchor_count(const rc_layout_session_t* session);
size_t rc_layout_link_count(const rc_layout_session_t* session);

/* Serialize the completed scene into the versioned portable Scene Cache format. */
rc_status_t rc_layout_serialize_scene(const rc_layout_session_t* session,
                                      uint8_t** out_bytes, size_t* out_len,
                                      char* err, size_t err_cap);

/* Search counts all matches. Capture takes a zero-based occurrence and
   returns RC_ERR_LIMIT if exact text exceeds the selector budget. */
rc_status_t rc_layout_find_text(const rc_layout_session_t* session,
                                const char* needle_utf8,
                                size_t* out_count,
                                char* err, size_t err_cap);
rc_status_t rc_layout_capture_quote(const rc_layout_session_t* session,
                                    const char* needle_utf8,
                                    size_t occurrence,
                                    rc_quote_t* out_quote,
                                    char* err, size_t err_cap);
void rc_quote_free(rc_quote_t* quote);
rc_status_t rc_layout_verify_quote(const rc_layout_session_t* session,
                                   const char* exact,
                                   const char* prefix,
                                   const char* suffix,
                                   int* out_matched,
                                   char* err, size_t err_cap);

#ifdef __cplusplus
}
#endif

#endif /* BOOK_CORE_READER_CORE_C_H */
