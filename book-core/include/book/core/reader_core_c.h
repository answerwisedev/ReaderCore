#ifndef BOOK_CORE_READER_CORE_C_H
#define BOOK_CORE_READER_CORE_C_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Monotonic ABI version for cross-language bindings (Swift, Kotlin, ArkTS, WASM, Rust). */
#define RC_ABI_VERSION 1u

enum {
    RC_FEATURE_HTML = 1u << 0,
    RC_FEATURE_TEXT = 1u << 1,
    RC_FEATURE_BIDI = 1u << 2,
    RC_FEATURE_MOBI = 1u << 3,
    RC_FEATURE_FONT_STYLES = 1u << 4,
    RC_FEATURE_SCENE_VALIDATION = 1u << 5,
};

typedef enum rc_status_t {
    RC_OK = 0,
    RC_ERR_INVALID_ARG = 1,
    RC_ERR_LIMIT = 2,
    RC_ERR_UNSUPPORTED = 3,
    RC_ERR_NOT_FOUND = 4,
    RC_ERR_INTERNAL = 5,
} rc_status_t;

typedef enum rc_engine_t {
    RC_ENGINE_AUTO = 0,
    RC_ENGINE_FLOW = 1,
    RC_ENGINE_RICH = 2,
} rc_engine_t;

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
    rc_engine_t engine;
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

/* Initialize rc_layout_options_t with ABI-safe defaults. */
rc_layout_options_t rc_layout_options_default(float width, float height);

/* Self-contained markup only. No filesystem or network access. Use the
   resource-aware entry point for external styles or intrinsic image sizes.
   Check the resolved engine and writing mode after automatic fallback. */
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
void rc_layout_destroy(rc_layout_session_t* session);

rc_engine_t rc_layout_resolved_engine(const rc_layout_session_t* session);
const char* rc_layout_fallback_reason(const rc_layout_session_t* session);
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
