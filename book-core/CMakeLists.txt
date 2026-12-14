cmake_minimum_required(VERSION 3.22.1)

project(book_core VERSION 0.1.0 LANGUAGES C CXX)

option(BOOKCORE_BUILD_TESTS "Build the standalone BookCore smoke executable" OFF)
option(BOOKCORE_BUILD_HTML "Build the isolated continuous HTML/CSS backend" ON)
option(BOOKCORE_BUILD_TEXT "Build the shared HarfBuzz/FreeType text engine" ON)
option(BOOKCORE_BUILD_BIDI "Build the shared Unicode bidi/script engine" ON)

# Kindle/Mobipocket parsing stays isolated as a third-party C target. BookCore
# exposes the stable publication-directory API and does not compile the old
# command-line tools or their Android-specific JNI entry point.
add_library(bookcore_mobi STATIC
    third_party/libmobi/src/buffer.c
    third_party/libmobi/src/compression.c
    third_party/libmobi/src/debug.c
    third_party/libmobi/src/encryption.c
    third_party/libmobi/src/index.c
    third_party/libmobi/src/memory.c
    third_party/libmobi/src/meta.c
    third_party/libmobi/src/miniz.c
    third_party/libmobi/src/opf.c
    third_party/libmobi/src/parse_rawml.c
    third_party/libmobi/src/randombytes.c
    third_party/libmobi/src/read.c
    third_party/libmobi/src/sha1.c
    third_party/libmobi/src/structure.c
    third_party/libmobi/src/util.c
    third_party/libmobi/src/write.c
    third_party/libmobi/src/xmlwriter.c
)
target_include_directories(bookcore_mobi PUBLIC third_party/libmobi/src)
target_compile_definitions(bookcore_mobi PRIVATE
    USE_XMLWRITER=1
    # Keep Kindle font decompression self-contained and portable. libmobi
    # already vendors miniz; without this define util.c expects a host zlib
    # symbol that is not part of BookCore's deliberately prefixed inflater.
    USE_MINIZ=1
)
set_target_properties(bookcore_mobi PROPERTIES POSITION_INDEPENDENT_CODE ON
    C_VISIBILITY_PRESET hidden)
if (MSVC)
    target_compile_options(bookcore_mobi PRIVATE /w)
else()
    target_compile_options(bookcore_mobi PRIVATE -w)
endif()

# Decode WOFF into one host-neutral SFNT buffer before either shaping or
# platform painting. Only the inflater is linked; no gz-file APIs, encoder,
# optional host discovery, or network dependency during builds. Prefix/hidden
# symbols keep this pinned implementation isolated from platform zlib copies.
add_library(bookcore_zlib STATIC
    third_party/zlib/adler32.c third_party/zlib/crc32.c
    third_party/zlib/inflate.c third_party/zlib/inftrees.c
    third_party/zlib/inffast.c third_party/zlib/zutil.c
)
target_include_directories(bookcore_zlib PUBLIC third_party/zlib)
target_compile_definitions(bookcore_zlib PUBLIC Z_PREFIX)
set_target_properties(bookcore_zlib PROPERTIES POSITION_INDEPENDENT_CODE ON
    C_VISIBILITY_PRESET hidden)

# Decoder-only pinned WOFF2/Brotli. Do not use upstream's encoder/tool targets
# or discover a different host library. Android and the shared shaper receive
# the same reconstructed SFNT, including transformed glyf/loca/hmtx tables.
add_library(bookcore_brotli STATIC
    third_party/brotli/c/common/constants.c third_party/brotli/c/common/context.c
    third_party/brotli/c/common/dictionary.c third_party/brotli/c/common/platform.c
    third_party/brotli/c/common/shared_dictionary.c third_party/brotli/c/common/transform.c
    third_party/brotli/c/dec/bit_reader.c third_party/brotli/c/dec/decode.c
    third_party/brotli/c/dec/huffman.c third_party/brotli/c/dec/prefix.c
    third_party/brotli/c/dec/state.c third_party/brotli/c/dec/static_init.c
)
target_include_directories(bookcore_brotli PUBLIC third_party/brotli/c/include)
set_target_properties(bookcore_brotli PROPERTIES POSITION_INDEPENDENT_CODE ON
    C_VISIBILITY_PRESET hidden)
add_library(bookcore_woff2 STATIC
    third_party/woff2/src/table_tags.cc third_party/woff2/src/variable_length.cc
    third_party/woff2/src/woff2_common.cc third_party/woff2/src/woff2_dec.cc
    third_party/woff2/src/woff2_out.cc
)
target_include_directories(bookcore_woff2 PUBLIC third_party/woff2/include)
target_compile_features(bookcore_woff2 PUBLIC cxx_std_20)
target_link_libraries(bookcore_woff2 PRIVATE bookcore_brotli)
set_target_properties(bookcore_woff2 PROPERTIES POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden)

if (BOOKCORE_BUILD_TEXT)
    # FreeType must not discover HarfBuzz while HarfBuzz itself links FreeType.
    # Optional compression/image dependencies are added deliberately when the
    # corresponding EPUB font formats enter the conformance gate.
    set(FT_DISABLE_ZLIB ON CACHE BOOL "" FORCE)
    set(FT_DISABLE_BZIP2 ON CACHE BOOL "" FORCE)
    set(FT_DISABLE_PNG ON CACHE BOOL "" FORCE)
    set(FT_DISABLE_HARFBUZZ ON CACHE BOOL "" FORCE)
    set(FT_DISABLE_BROTLI ON CACHE BOOL "" FORCE)
    add_subdirectory(third_party/freetype EXCLUDE_FROM_ALL)
    set_target_properties(freetype PROPERTIES POSITION_INDEPENDENT_CODE ON)

    add_library(bookcore_harfbuzz STATIC third_party/harfbuzz/src/harfbuzz-world.cc)
    target_include_directories(bookcore_harfbuzz PUBLIC third_party/harfbuzz/src)
    # The bundled FreeType provides these APIs. Without the feature defines,
    # hb-ft silently omits variation synchronization: descriptors/Canvas use
    # the selected axes while shared advances remain at the default instance.
    # Bitmap strike scaling also requires the FT transform API.
    target_compile_definitions(bookcore_harfbuzz PRIVATE
        HB_HAS_FREETYPE=1
        HAVE_FT_GET_VAR_BLEND_COORDINATES=1
        HAVE_FT_DONE_MM_VAR=1
        HAVE_FT_GET_TRANSFORM=1
    )
    target_compile_features(bookcore_harfbuzz PUBLIC cxx_std_20)
    target_link_libraries(bookcore_harfbuzz PRIVATE freetype)
    set_target_properties(bookcore_harfbuzz PROPERTIES POSITION_INDEPENDENT_CODE ON)
    if (MSVC)
        target_compile_options(bookcore_harfbuzz PRIVATE /w)
    else()
        # Keep BookCore warnings strict without flooding every ABI build with
        # diagnostics originating in the pinned upstream unity translation unit.
        target_compile_options(bookcore_harfbuzz PRIVATE -w)
    endif()
endif()

if (BOOKCORE_BUILD_HTML OR BOOKCORE_BUILD_TEXT)
    add_subdirectory(third_party/libunibreak EXCLUDE_FROM_ALL)
endif()

if (BOOKCORE_BUILD_BIDI)
    set(SB_CONFIG_UNITY ON CACHE BOOL "" FORCE)
    set(SB_CONFIG_EXPERIMENTAL_TEXT_API OFF CACHE BOOL "" FORCE)
    set(BUILD_GENERATOR OFF CACHE BOOL "" FORCE)
    add_subdirectory(third_party/sheenbidi EXCLUDE_FROM_ALL)
    set_target_properties(SheenBidi PROPERTIES POSITION_INDEPENDENT_CODE ON)
endif()

if (BOOKCORE_BUILD_HTML)
    set(LUNASVG_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(LUNASVG_DISABLE_LOAD_SYSTEM_FONTS ON CACHE BOOL "" FORCE)
    add_subdirectory(third_party/lunasvg EXCLUDE_FROM_ALL)
    set_target_properties(lunasvg plutovg PROPERTIES POSITION_INDEPENDENT_CODE ON)
    add_subdirectory(third_party/litehtml EXCLUDE_FROM_ALL)
    set_target_properties(litehtml gumbo PROPERTIES POSITION_INDEPENDENT_CODE ON)
endif()

if (BOOKCORE_BUILD_HTML)
    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/data/hyphenation/en-us/hyph-en-us.pat.txt"
        BOOKCORE_HYPH_EN_US_PATTERNS)
    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/data/hyphenation/en-us/hyph-en-us.hyp.txt"
        BOOKCORE_HYPH_EN_US_EXCEPTIONS)
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/generated")
    configure_file(src/hyphenation_patterns.cpp.in
        "${CMAKE_CURRENT_BINARY_DIR}/generated/hyphenation_patterns.cpp" @ONLY)
endif()

add_library(book_core STATIC
    src/epub_publication.cpp
    src/mobi_publication.cpp
    src/font_woff.cpp
    src/font_woff2.cpp
    src/font_obfuscation.cpp
    src/book_core.cpp
    src/font_names.cpp
    src/font_metrics.cpp
    src/plain_text.cpp
    src/plain_text_alignment.cpp
)

target_include_directories(book_core
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_features(book_core PUBLIC cxx_std_20)
target_include_directories(book_core PRIVATE third_party/woff2/src)
target_link_libraries(book_core PRIVATE bookcore_zlib bookcore_woff2 bookcore_mobi)
if (BOOKCORE_BUILD_HTML)
    target_sources(book_core PRIVATE src/html_document.cpp src/html_scene_cache.cpp src/html_pagination.cpp src/html_interaction.cpp src/html_fonts.cpp src/html_text.cpp src/html_paint.cpp src/html_gradient.cpp src/hyphenation.cpp "${CMAKE_CURRENT_BINARY_DIR}/generated/hyphenation_patterns.cpp" src/svg.cpp)
    target_link_libraries(book_core PRIVATE litehtml bookcore_unibreak lunasvg)
endif()
if (BOOKCORE_BUILD_TEXT)
    target_sources(book_core PRIVATE src/text_engine.cpp)
    target_link_libraries(book_core PRIVATE bookcore_harfbuzz freetype bookcore_unibreak)
endif()
if (BOOKCORE_BUILD_BIDI)
    target_sources(book_core PRIVATE src/bidi_engine.cpp)
    target_link_libraries(book_core PRIVATE SheenBidi::SheenBidi)
endif()
if (BOOKCORE_BUILD_TEXT AND BOOKCORE_BUILD_BIDI)
    target_sources(book_core PRIVATE src/text_itemizer.cpp)
endif()

if (MSVC)
    target_compile_options(book_core PRIVATE /W4 /permissive-)
else()
    target_compile_options(book_core PRIVATE -Wall -Wextra -Wpedantic)
endif()

if (BOOKCORE_BUILD_TESTS)
    enable_testing()

    add_executable(book_core_smoke
        tests/book_core_smoke.cpp
    )
    target_link_libraries(book_core_smoke PRIVATE book_core)
    target_compile_features(book_core_smoke PRIVATE cxx_std_20)

    add_test(NAME book_core_smoke COMMAND book_core_smoke)

    add_executable(book_core_bounded_lru_test tests/bounded_lru_test.cpp)
    target_link_libraries(book_core_bounded_lru_test PRIVATE book_core)
    target_compile_features(book_core_bounded_lru_test PRIVATE cxx_std_20)
    add_test(NAME book_core_bounded_lru_test COMMAND book_core_bounded_lru_test)

    add_executable(book_core_scene_cache_test
        tests/html_scene_cache_test.cpp
    )
    target_link_libraries(book_core_scene_cache_test PRIVATE book_core)
    target_compile_features(book_core_scene_cache_test PRIVATE cxx_std_20)
    add_test(NAME book_core_scene_cache_test COMMAND book_core_scene_cache_test)

    add_executable(book_core_html_pagination_test tests/html_pagination_test.cpp)
    target_link_libraries(book_core_html_pagination_test PRIVATE book_core)
    target_compile_features(book_core_html_pagination_test PRIVATE cxx_std_20)
    add_test(NAME book_core_html_pagination_test COMMAND book_core_html_pagination_test)

    add_executable(book_core_font_obfuscation_test tests/font_obfuscation_test.cpp)
    target_link_libraries(book_core_font_obfuscation_test PRIVATE book_core)
    target_compile_features(book_core_font_obfuscation_test PRIVATE cxx_std_20)
    add_test(NAME book_core_font_obfuscation_test COMMAND book_core_font_obfuscation_test)

    add_executable(book_core_font_woff_test tests/font_woff_test.cpp)
    target_link_libraries(book_core_font_woff_test PRIVATE book_core)
    target_compile_features(book_core_font_woff_test PRIVATE cxx_std_20)
    add_test(NAME book_core_font_woff_test COMMAND book_core_font_woff_test)

    add_executable(book_core_font_woff2_test tests/font_woff2_test.cpp)
    target_link_libraries(book_core_font_woff2_test PRIVATE book_core)
    target_compile_features(book_core_font_woff2_test PRIVATE cxx_std_20)
    add_test(NAME book_core_font_woff2_test COMMAND book_core_font_woff2_test)

    add_executable(book_core_epub_publication_test tests/epub_publication_test.cpp)
    target_link_libraries(book_core_epub_publication_test PRIVATE book_core)
    target_compile_features(book_core_epub_publication_test PRIVATE cxx_std_20)
    add_test(NAME book_core_epub_publication_test COMMAND book_core_epub_publication_test)

    add_executable(book_core_epub_publication_probe tests/epub_publication_probe.cpp)
    target_link_libraries(book_core_epub_publication_probe PRIVATE book_core)
    target_compile_features(book_core_epub_publication_probe PRIVATE cxx_std_20)

    add_executable(book_core_mobi_publication_test tests/mobi_publication_test.cpp)
    target_link_libraries(book_core_mobi_publication_test PRIVATE book_core)
    target_compile_features(book_core_mobi_publication_test PRIVATE cxx_std_20)
    add_test(NAME book_core_mobi_publication_test COMMAND book_core_mobi_publication_test)

    set(bookcore_test_targets book_core_smoke book_core_bounded_lru_test book_core_scene_cache_test book_core_html_pagination_test book_core_font_obfuscation_test book_core_font_woff_test book_core_font_woff2_test book_core_epub_publication_test book_core_epub_publication_probe book_core_mobi_publication_test)
    if (BOOKCORE_BUILD_HTML)
        add_executable(book_core_css_parser_cache_test tests/css_parser_cache_test.cpp)
        target_link_libraries(book_core_css_parser_cache_test PRIVATE book_core litehtml)
        target_compile_features(book_core_css_parser_cache_test PRIVATE cxx_std_20)
        add_test(NAME book_core_css_parser_cache_test COMMAND book_core_css_parser_cache_test)
        list(APPEND bookcore_test_targets book_core_css_parser_cache_test)

        add_executable(book_core_unicode_range_test tests/unicode_range_test.cpp)
        target_link_libraries(book_core_unicode_range_test PRIVATE book_core litehtml)
        target_compile_features(book_core_unicode_range_test PRIVATE cxx_std_20)
        add_test(NAME book_core_unicode_range_test COMMAND book_core_unicode_range_test)
        list(APPEND bookcore_test_targets book_core_unicode_range_test)
    endif()
    if (BOOKCORE_BUILD_TEXT)
        add_executable(book_core_text_state_test tests/text_state_test.cpp)
        target_link_libraries(book_core_text_state_test PRIVATE book_core freetype)
        target_compile_features(book_core_text_state_test PRIVATE cxx_std_20)
        list(APPEND bookcore_test_targets book_core_text_state_test)
        # Fonts are supplied by the test host, not embedded into the engine or
        # silently skipped. The executable can also run directly on a device.
        set(BOOKCORE_TEST_FONT_DIR "" CACHE PATH "Font fixtures for native text-state tests")
        if (BOOKCORE_TEST_FONT_DIR)
            add_test(NAME book_core_text_state_test
                COMMAND book_core_text_state_test "${BOOKCORE_TEST_FONT_DIR}")
        endif()
    endif()

    if (BOOKCORE_BUILD_TEXT AND BOOKCORE_BUILD_BIDI)
        add_executable(book_core_substituted_font_test tests/substituted_font_test.cpp)
        target_link_libraries(book_core_substituted_font_test PRIVATE book_core)
        target_compile_features(book_core_substituted_font_test PRIVATE cxx_std_20)
        list(APPEND bookcore_test_targets book_core_substituted_font_test)
        add_test(NAME book_core_substituted_font_test COMMAND book_core_substituted_font_test "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
    endif()

    # Tests use assert for semantic checks (and some checked operations). An
    # optimized library build must not silently turn the executables into no-op
    # success reports. Only test translation units undefine NDEBUG; the core and
    # dependencies keep their production optimization/assertion configuration.
    foreach(bookcore_test_target IN LISTS bookcore_test_targets)
        if (MSVC)
            target_compile_options(${bookcore_test_target} PRIVATE /UNDEBUG)
        else()
            target_compile_options(${bookcore_test_target} PRIVATE -UNDEBUG)
        endif()
    endforeach()
endif()
