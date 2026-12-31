cmake_minimum_required(VERSION 3.22.1)

project(book_core VERSION 0.1.0 LANGUAGES C CXX)

option(BOOKCORE_BUILD_TESTS "Build the standalone BookCore smoke executable" OFF)
option(BOOKCORE_BUILD_HTML "Build the isolated continuous HTML/CSS backend" ON)
option(BOOKCORE_BUILD_TEXT "Build the shared HarfBuzz/FreeType text engine" ON)
option(BOOKCORE_BUILD_BIDI "Build the shared Unicode bidi/script engine" ON)

if (BOOKCORE_BUILD_HTML AND NOT (BOOKCORE_BUILD_TEXT AND BOOKCORE_BUILD_BIDI))
    message(FATAL_ERROR "HTML layout needs BOOKCORE_BUILD_TEXT and BOOKCORE_BUILD_BIDI")
endif()

option(BOOKCORE_ENABLE_MOBI "Build MOBI/AZW/AZW3 extraction with the bundled libmobi" ON)

if (BOOKCORE_ENABLE_MOBI)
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
    # Keep the vendored UTF-8 byte stream independent of the compiler's source
    # code page and limits on individual string literals. No host tool required.
    function(bookcore_hyphen_bytes path output)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${path}")
        file(READ "${path}" bytes HEX)
        string(REGEX REPLACE "(..)" "0x\\1," bytes "${bytes}")
        string(REPLACE "0x0a," "0x0a,\n" bytes "${bytes}")
        set(${output} "${bytes}" PARENT_SCOPE)
    endfunction()

    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/generated")
    set(bookcore_hyphen_sources "")
    foreach(language IN ITEMS en-us de-1996 es fr it pt)
        set(prefix "${CMAKE_CURRENT_SOURCE_DIR}/data/hyphenation/${language}/hyph-${language}")
        bookcore_hyphen_bytes("${prefix}.pat.txt" BOOKCORE_HYPH_PATTERNS)
        set(BOOKCORE_HYPH_EXCEPTIONS "")
        if(language STREQUAL "en-us" OR language STREQUAL "pt")
            bookcore_hyphen_bytes("${prefix}.hyp.txt" BOOKCORE_HYPH_EXCEPTIONS)
        endif()
        string(REPLACE "-" "_" BOOKCORE_HYPH_ID "${language}")
        set(output "${CMAKE_CURRENT_BINARY_DIR}/generated/hyphenation_${BOOKCORE_HYPH_ID}.cpp")
        configure_file(src/hyphenation_patterns.cpp.in "${output}" @ONLY)
        list(APPEND bookcore_hyphen_sources "${output}")
    endforeach()
endif()

add_library(book_core STATIC
    src/epub_publication.cpp
    src/epub_media_overlay.cpp
    src/epub_overlay_timeline.cpp
    src/font_woff.cpp
    src/font_woff2.cpp
    src/font_obfuscation.cpp
    src/font_names.cpp
    src/font_metrics.cpp
    src/plain_text.cpp
    src/plain_text_alignment.cpp
    src/reader_core_c.cpp
)

target_include_directories(book_core
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_features(book_core PUBLIC cxx_std_20)
if(CMAKE_SYSTEM_NAME STREQUAL "OHOS")
    # The OHOS libc++ gates C++20 range algorithms behind this opt-in.
    target_compile_definitions(book_core PRIVATE _LIBCPP_ENABLE_EXPERIMENTAL)
endif()
target_include_directories(book_core PRIVATE third_party/woff2/src)
target_link_libraries(book_core PRIVATE bookcore_zlib bookcore_woff2)
target_compile_definitions(book_core PUBLIC BOOKCORE_ENABLE_MOBI=$<BOOL:${BOOKCORE_ENABLE_MOBI}>)
target_compile_definitions(book_core PRIVATE
    BOOKCORE_BUILD_HTML=$<BOOL:${BOOKCORE_BUILD_HTML}>
    BOOKCORE_BUILD_TEXT=$<BOOL:${BOOKCORE_BUILD_TEXT}>
    BOOKCORE_BUILD_BIDI=$<BOOL:${BOOKCORE_BUILD_BIDI}>
)
if (BOOKCORE_ENABLE_MOBI)
    target_sources(book_core PRIVATE src/mobi_publication.cpp)
    target_link_libraries(book_core PRIVATE bookcore_mobi)
endif()
if (BOOKCORE_BUILD_HTML)
    target_sources(book_core PRIVATE src/epub_fixed.cpp src/epub_svg_styles.cpp src/epub_overlay_index.cpp src/html_reading.cpp src/html_reading_dom.cpp)
    target_sources(book_core PRIVATE
        src/html_renderer.cpp
        src/html_native_text.cpp
        src/html_pages.cpp
        src/html_page_checkpoint.cpp
        src/html_page_columns.cpp
        src/html_page_deferred.cpp
        src/html_page_dom.cpp
        src/html_page_background.cpp
        src/html_page_boxes.cpp
        src/html_page_decoration.cpp
        src/html_page_float_box.cpp
        src/html_page_keep.cpp
        src/html_page_line.cpp
        src/html_page_line_painter.cpp
        src/html_page_paragraph.cpp
        src/html_page_shaper.cpp
        src/html_page_stack.cpp
        src/html_page_stops.cpp
        src/html_page_list.cpp
        src/html_page_math.cpp
        src/html_page_math_dom.cpp
        src/html_page_notes.cpp
        src/html_page_orthogonal.cpp
        src/html_page_table.cpp
        src/html_page_table_dom.cpp
        src/html_page_flex_dom.cpp
        src/html_page_typography.cpp
        src/html_page_vertical.cpp
        src/html_layout.cpp
        src/reader.cpp
        src/html_paragraph.cpp
    )
    target_sources(book_core PRIVATE src/html_document.cpp src/embedded_images.cpp src/html_markup.cpp src/html_chapter_request.cpp src/layout_diagnostics.cpp src/html_plate.cpp src/html_scene_cache.cpp src/html_pagination.cpp src/html_interaction.cpp src/html_math.cpp src/html_fonts.cpp src/html_text.cpp src/html_paint.cpp src/html_gradient.cpp src/hyphenation.cpp ${bookcore_hyphen_sources} src/svg.cpp)
    target_link_libraries(book_core PRIVATE litehtml bookcore_unibreak lunasvg plutovg)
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
    set_property(SOURCE src/html_layout.cpp APPEND PROPERTY
        COMPILE_DEFINITIONS BOOKCORE_TEST_LAYOUT_OBSERVATION=1)

    add_executable(book_core_bounded_lru_test tests/bounded_lru_test.cpp)
    target_link_libraries(book_core_bounded_lru_test PRIVATE book_core)
    target_compile_features(book_core_bounded_lru_test PRIVATE cxx_std_20)
    add_test(NAME book_core_bounded_lru_test COMMAND book_core_bounded_lru_test)

    add_executable(book_core_scene_cache_test
        tests/html_scene_cache_test.cpp
    )
    target_link_libraries(book_core_scene_cache_test PRIVATE book_core)
    target_compile_features(book_core_scene_cache_test PRIVATE cxx_std_20)
    add_test(NAME book_core_scene_cache_test COMMAND book_core_scene_cache_test
        "${CMAKE_CURRENT_SOURCE_DIR}/../conformance/experiments/fonts/FieldJP-Regular.otf")

    add_executable(book_core_html_pagination_test tests/html_pagination_test.cpp)
    target_link_libraries(book_core_html_pagination_test PRIVATE book_core)
    target_compile_features(book_core_html_pagination_test PRIVATE cxx_std_20)
    add_test(NAME book_core_html_pagination_test COMMAND book_core_html_pagination_test)

    add_executable(book_core_html_layout_limits_test tests/html_layout_limits_test.cpp)
    target_link_libraries(book_core_html_layout_limits_test PRIVATE book_core)
    target_compile_features(book_core_html_layout_limits_test PRIVATE cxx_std_20)
    add_test(NAME book_core_html_layout_limits_test COMMAND book_core_html_layout_limits_test)
    # Before the M0 F2 fix the nested-flex case did not finish; keep a hang visible.
    set_tests_properties(book_core_html_layout_limits_test PROPERTIES TIMEOUT 120)

    # Nested containers and continuation.
    add_executable(book_core_m2a_nested_test tests/m2a_nested_test.cpp)
    target_link_libraries(book_core_m2a_nested_test PRIVATE book_core)
    target_compile_features(book_core_m2a_nested_test PRIVATE cxx_std_20)
    add_test(NAME book_core_m2a_nested_test COMMAND book_core_m2a_nested_test
        "${CMAKE_CURRENT_SOURCE_DIR}/../conformance/migration/m2a"
        "${CMAKE_CURRENT_SOURCE_DIR}/../conformance/fonts/SourceSerif4-Regular.otf")
    set_tests_properties(book_core_m2a_nested_test PROPERTIES TIMEOUT 120)

    add_executable(book_core_page_flow_test tests/html_page_flow_test.cpp)
    target_link_libraries(book_core_page_flow_test PRIVATE book_core)
    target_compile_features(book_core_page_flow_test PRIVATE cxx_std_20)
    add_test(NAME book_core_page_flow_test COMMAND book_core_page_flow_test
        "${CMAKE_CURRENT_SOURCE_DIR}/../conformance/fonts/SourceSerif4-Regular.otf")
    add_executable(book_core_inline_targets_test tests/inline_targets_test.cpp)
    target_link_libraries(book_core_inline_targets_test PRIVATE book_core)
    target_compile_features(book_core_inline_targets_test PRIVATE cxx_std_20)
    add_test(NAME book_core_inline_targets_test COMMAND book_core_inline_targets_test
        "${CMAKE_CURRENT_SOURCE_DIR}/../conformance/fonts/SourceSerif4-Regular.otf"
        "${CMAKE_CURRENT_SOURCE_DIR}/../conformance/experiments/fonts/FieldSC-Regular.otf")

    add_executable(book_core_html_text_nodes_test tests/html_text_nodes_test.cpp)
    target_link_libraries(book_core_html_text_nodes_test PRIVATE book_core)
    target_compile_features(book_core_html_text_nodes_test PRIVATE cxx_std_20)
    add_test(NAME book_core_html_text_nodes_test COMMAND book_core_html_text_nodes_test
        "${CMAKE_CURRENT_SOURCE_DIR}/fuzz/seeds")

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

    set(bookcore_test_targets book_core_bounded_lru_test book_core_scene_cache_test book_core_html_pagination_test book_core_font_obfuscation_test book_core_font_woff_test book_core_font_woff2_test book_core_epub_publication_test book_core_epub_publication_probe)
    add_executable(book_core_epub_media_overlay_test tests/epub_media_overlay_test.cpp)
    target_link_libraries(book_core_epub_media_overlay_test PRIVATE book_core)
    add_test(NAME book_core_epub_media_overlay_test COMMAND book_core_epub_media_overlay_test)
    list(APPEND bookcore_test_targets book_core_epub_media_overlay_test)
    if (BOOKCORE_ENABLE_MOBI)
        add_executable(book_core_mobi_publication_test tests/mobi_publication_test.cpp)
        target_link_libraries(book_core_mobi_publication_test PRIVATE book_core)
        target_compile_features(book_core_mobi_publication_test PRIVATE cxx_std_20)
        add_test(NAME book_core_mobi_publication_test COMMAND book_core_mobi_publication_test)
        list(APPEND bookcore_test_targets book_core_mobi_publication_test)
    endif()
    if (BOOKCORE_BUILD_HTML)
        find_package(Threads REQUIRED)
        add_executable(book_core_epub_fixed_test tests/epub_fixed_test.cpp)
        target_link_libraries(book_core_epub_fixed_test PRIVATE book_core)
        target_compile_features(book_core_epub_fixed_test PRIVATE cxx_std_20)
        add_test(NAME book_core_epub_fixed_test COMMAND book_core_epub_fixed_test)
        list(APPEND bookcore_test_targets book_core_epub_fixed_test)

        add_executable(book_core_reading_test tests/html_reading_test.cpp)
        target_link_libraries(book_core_reading_test PRIVATE book_core)
        target_compile_features(book_core_reading_test PRIVATE cxx_std_20)
        add_test(NAME book_core_reading_test COMMAND book_core_reading_test)
        list(APPEND bookcore_test_targets book_core_reading_test)

        add_executable(book_core_epub_overlay_index_test tests/epub_overlay_index_test.cpp)
        target_link_libraries(book_core_epub_overlay_index_test PRIVATE book_core)
        add_test(NAME book_core_epub_overlay_index_test COMMAND book_core_epub_overlay_index_test)
        list(APPEND bookcore_test_targets book_core_epub_overlay_index_test)

        add_executable(book_core_hyphenation_test tests/hyphenation_test.cpp)
        target_link_libraries(book_core_hyphenation_test PRIVATE book_core Threads::Threads)
        target_compile_features(book_core_hyphenation_test PRIVATE cxx_std_20)
        if (MSVC)
            target_compile_options(book_core_hyphenation_test PRIVATE /utf-8)
        endif()
        add_test(NAME book_core_hyphenation_test COMMAND book_core_hyphenation_test)
        list(APPEND bookcore_test_targets book_core_hyphenation_test)

        add_executable(book_core_text_quote_test tests/text_quote_test.cpp)
        target_link_libraries(book_core_text_quote_test PRIVATE book_core Threads::Threads)
        target_compile_features(book_core_text_quote_test PRIVATE cxx_std_20)
        add_test(NAME book_core_text_quote_test COMMAND book_core_text_quote_test)
        list(APPEND bookcore_test_targets book_core_text_quote_test)

        add_executable(book_core_page_interaction_test tests/html_page_interaction_test.cpp)
        target_link_libraries(book_core_page_interaction_test PRIVATE book_core)
        target_compile_features(book_core_page_interaction_test PRIVATE cxx_std_20)
        add_test(NAME book_core_page_interaction_test COMMAND book_core_page_interaction_test)
        list(APPEND bookcore_test_targets book_core_page_interaction_test)

        if (BOOKCORE_BUILD_TEXT AND BOOKCORE_BUILD_BIDI)
            add_executable(book_core_paragraph_test tests/html_paragraph_test.cpp)
            target_link_libraries(book_core_paragraph_test PRIVATE book_core)
            target_compile_features(book_core_paragraph_test PRIVATE cxx_std_20)
            add_test(NAME book_core_paragraph_test COMMAND book_core_paragraph_test)
            list(APPEND bookcore_test_targets book_core_paragraph_test)

            add_executable(book_core_page_math_test tests/html_page_math_test.cpp)
            target_link_libraries(book_core_page_math_test PRIVATE book_core)
            target_compile_features(book_core_page_math_test PRIVATE cxx_std_20)
            list(APPEND bookcore_test_targets book_core_page_math_test)
            add_test(NAME book_core_page_math_test COMMAND book_core_page_math_test
                "${CMAKE_CURRENT_SOURCE_DIR}/../conformance/math/fonts/NotoSansMath-Regular.ttf"
                "${CMAKE_CURRENT_SOURCE_DIR}/../conformance/fonts/SourceSerif4-Regular.otf"
                "${CMAKE_CURRENT_SOURCE_DIR}/../conformance/experiments/fonts/FieldJP-Regular.otf")

            foreach(suite IN ITEMS page_floats page_break_dom page_column_dom page_vertical_dom page_math_dom markup embedded_image)
                add_executable(book_core_${suite}_test tests/html_${suite}_test.cpp)
                target_link_libraries(book_core_${suite}_test PRIVATE book_core)
                target_compile_features(book_core_${suite}_test PRIVATE cxx_std_20)
                add_test(NAME book_core_${suite}_test COMMAND book_core_${suite}_test)
                list(APPEND bookcore_test_targets book_core_${suite}_test)
            endforeach()

            foreach(suite IN ITEMS page page_columns page_vertical page_deferred page_keep page_side page_media page_surface page_table page_table_dom page_footnote)
                add_executable(book_core_${suite}_test tests/html_${suite}_test.cpp)
                target_link_libraries(book_core_${suite}_test PRIVATE book_core)
                target_compile_features(book_core_${suite}_test PRIVATE cxx_std_20)
                set(encoded_font)
                if(suite STREQUAL "page_surface")
                    set(encoded_font "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/substituted-cjk.ttf")
                endif()
                add_test(NAME book_core_${suite}_test COMMAND book_core_${suite}_test
                    "${CMAKE_CURRENT_SOURCE_DIR}/../conformance/experiments/fonts/FieldJP-Regular.otf" ${encoded_font})
                list(APPEND bookcore_test_targets book_core_${suite}_test)
            endforeach()

            add_executable(book_core_page_note_dom_test tests/html_page_note_dom_test.cpp)
            target_link_libraries(book_core_page_note_dom_test PRIVATE book_core)
            target_compile_features(book_core_page_note_dom_test PRIVATE cxx_std_20)
            add_test(NAME book_core_page_note_dom_test COMMAND book_core_page_note_dom_test
                "${CMAKE_CURRENT_SOURCE_DIR}/../conformance/publication/notes.xhtml")
            list(APPEND bookcore_test_targets book_core_page_note_dom_test)

            add_executable(book_core_html_layout_auto_test tests/html_layout_auto_test.cpp)
            target_link_libraries(book_core_html_layout_auto_test PRIVATE book_core)
            target_compile_features(book_core_html_layout_auto_test PRIVATE cxx_std_20)
            add_test(NAME book_core_html_layout_auto_test COMMAND book_core_html_layout_auto_test
                "${CMAKE_CURRENT_SOURCE_DIR}/../conformance/experiments/fonts/FieldJP-Regular.otf")
            list(APPEND bookcore_test_targets book_core_html_layout_auto_test)

            add_executable(book_core_c_abi_test tests/reader_core_c_test.c)
            target_link_libraries(book_core_c_abi_test PRIVATE book_core)
            set_target_properties(book_core_c_abi_test PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON LINKER_LANGUAGE CXX)
            add_test(NAME book_core_c_abi_test COMMAND book_core_c_abi_test
                "${CMAKE_CURRENT_SOURCE_DIR}/../conformance/experiments/fonts/FieldJP-Regular.otf")
            add_executable(book_core_c_fonts_test tests/reader_core_c_fonts_test.cpp)
            target_link_libraries(book_core_c_fonts_test PRIVATE book_core)
            add_test(NAME book_core_c_fonts_test COMMAND book_core_c_fonts_test
                "${CMAKE_CURRENT_SOURCE_DIR}/../conformance/experiments/fonts/FieldJP-Regular.otf"
                "${CMAKE_CURRENT_SOURCE_DIR}/../conformance/fonts/SourceSerif4-Regular.otf")
            list(APPEND bookcore_test_targets book_core_c_abi_test book_core_c_fonts_test)
            add_executable(book_core_sdk_test ../examples/sdk/main.cpp)
            target_link_libraries(book_core_sdk_test PRIVATE book_core)
            add_test(NAME book_core_sdk_test COMMAND book_core_sdk_test
                "${CMAKE_CURRENT_SOURCE_DIR}/../conformance/experiments/fonts/FieldJP-Regular.otf"
                "${CMAKE_CURRENT_SOURCE_DIR}/../conformance/fonts/SourceSerif4-Regular.otf")
        endif()

        # Opt in explicitly. Timing varies by host and is not a CTest gate.
        add_executable(book_core_text_quote_benchmark EXCLUDE_FROM_ALL tests/text_quote_benchmark.cpp)
        target_link_libraries(book_core_text_quote_benchmark PRIVATE book_core)
        target_compile_features(book_core_text_quote_benchmark PRIVATE cxx_std_20)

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

    if (BOOKCORE_BUILD_TEXT)
        find_package(Threads REQUIRED)
        add_executable(book_core_math_metrics_test tests/math_metrics_test.cpp)
        target_link_libraries(book_core_math_metrics_test PRIVATE book_core Threads::Threads)
        target_compile_features(book_core_math_metrics_test PRIVATE cxx_std_20)
        list(APPEND bookcore_test_targets book_core_math_metrics_test)
        add_test(NAME book_core_math_metrics_test COMMAND book_core_math_metrics_test
            "${CMAKE_CURRENT_SOURCE_DIR}/../conformance/math/fonts/NotoSansMath-Regular.ttf"
            "${CMAKE_CURRENT_SOURCE_DIR}/../conformance/fonts/SourceSerif4-Regular.otf")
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
