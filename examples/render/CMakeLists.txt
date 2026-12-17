# The reader CLI is a standalone reference host, excluded from SDK binaries.
set(minizip_dir "${PROJECT_SOURCE_DIR}/book-core/third_party/zlib/contrib/minizip")
add_library(reader_render_zip STATIC "${minizip_dir}/ioapi.c" "${minizip_dir}/unzip.c")
target_compile_definitions(reader_render_zip PRIVATE NOUNCRYPT)
target_include_directories(reader_render_zip PUBLIC "${minizip_dir}")
target_link_libraries(reader_render_zip PUBLIC bookcore_zlib)

set(reference_font "${PROJECT_SOURCE_DIR}/conformance/fonts/SourceSerif4-Regular.otf")
file(SHA256 "${reference_font}" reference_font_digest)
if(NOT reference_font_digest STREQUAL "edf160d0d584deee8a3bb2c3371b2a7624ca63580fbe02c57c1f4c91e84d8787")
    message(FATAL_ERROR "Reference font differs from conformance/fonts/README.md")
endif()
add_executable(reader-render main.cpp fixed.cpp text_platform.cpp resources.cpp painter.cpp report.cpp)
set_target_properties(reader-render PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/..")
target_compile_features(reader-render PRIVATE cxx_std_20)
target_compile_definitions(reader-render PRIVATE READER_DEFAULT_FONT="${reference_font}")
# BookCore already links these static archives. Import their compile
# requirements here without adding duplicate libraries to the link line.
target_link_libraries(reader-render PRIVATE book_core reader_render_zip)
foreach(dependency IN ITEMS freetype plutovg)
    target_include_directories(reader-render PRIVATE
        "$<TARGET_PROPERTY:${dependency},INTERFACE_INCLUDE_DIRECTORIES>")
    target_compile_definitions(reader-render PRIVATE
        "$<TARGET_PROPERTY:${dependency},INTERFACE_COMPILE_DEFINITIONS>")
endforeach()
if (MSVC)
    target_compile_options(reader-render PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(reader-render PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(READER_CORE_BUILD_TESTS)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    add_test(NAME reader_render_resources COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/test_resources.py" "$<TARGET_FILE:reader-render>")
    add_test(NAME reader_render_paint COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/test_paint.py" "$<TARGET_FILE:reader-render>")
    add_test(NAME reader_render_columns COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/test_columns.py" "$<TARGET_FILE:reader-render>")
    add_test(NAME reader_render_sides COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/test_sides.py" "$<TARGET_FILE:reader-render>")
    add_test(NAME reader_render_fixed COMMAND "${Python3_EXECUTABLE}"
        "${PROJECT_SOURCE_DIR}/conformance/fixed/check.py" "$<TARGET_FILE:reader-render>" --smoke)
    add_test(NAME reader_render_reading_order COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/test_reading.py" "$<TARGET_FILE:reader-render>")
    add_test(NAME reader_render_reading COMMAND "${Python3_EXECUTABLE}"
        "${PROJECT_SOURCE_DIR}/conformance/reading/check.py" "$<TARGET_FILE:reader-render>")
    add_test(NAME reader_render_nested COMMAND "${Python3_EXECUTABLE}"
        "${PROJECT_SOURCE_DIR}/conformance/nested/check.py" "$<TARGET_FILE:reader-render>")
    add_test(NAME reader_render_boxes COMMAND "${Python3_EXECUTABLE}"
        "${PROJECT_SOURCE_DIR}/conformance/benchmarks/boxes.py" "$<TARGET_FILE:reader-render>")
    add_test(NAME reader_render_insets COMMAND "${Python3_EXECUTABLE}"
        "${PROJECT_SOURCE_DIR}/conformance/benchmarks/insets.py" "$<TARGET_FILE:reader-render>")
    add_test(NAME reader_render_cascade COMMAND "${Python3_EXECUTABLE}"
        "${PROJECT_SOURCE_DIR}/conformance/benchmarks/cascade.py" "$<TARGET_FILE:reader-render>")
    add_test(NAME reader_render_first_page COMMAND "${Python3_EXECUTABLE}"
        "${PROJECT_SOURCE_DIR}/conformance/benchmarks/first_page.py" "$<TARGET_FILE:reader-render>")
    add_test(NAME reader_render_media_overlay COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/test_overlay.py" "$<TARGET_FILE:reader-render>")
    add_test(NAME reader_render_overlays COMMAND "${Python3_EXECUTABLE}"
        "${PROJECT_SOURCE_DIR}/conformance/overlays/check.py" "$<TARGET_FILE:reader-render>")
    foreach(group IN ITEMS layout multilingual publication navigation books experiments typography illustrated tables footnotes)
        add_test(NAME reader_render_${group} COMMAND "${Python3_EXECUTABLE}"
            "${PROJECT_SOURCE_DIR}/conformance/${group}/check.py" "$<TARGET_FILE:reader-render>")
    endforeach()
    add_test(NAME reader_render_flow_matrix COMMAND "${Python3_EXECUTABLE}"
        "${PROJECT_SOURCE_DIR}/conformance/experiments/rich_vs_flow.py" "$<TARGET_FILE:reader-render>" --check)
    add_test(NAME reader_render_math COMMAND "${Python3_EXECUTABLE}"
        "${PROJECT_SOURCE_DIR}/conformance/math/check.py" "$<TARGET_FILE:reader-render>")
    add_test(NAME reader_render_bidi_flow COMMAND "${Python3_EXECUTABLE}"
        "${PROJECT_SOURCE_DIR}/conformance/typography/check_bidi.py" "$<TARGET_FILE:reader-render>")
    add_test(NAME reader_render_updates COMMAND "${Python3_EXECUTABLE}"
        "${PROJECT_SOURCE_DIR}/conformance/experiments/check_updates.py" "$<TARGET_FILE:reader-render>")
    add_test(NAME reader_render_plate COMMAND "${Python3_EXECUTABLE}"
        "${PROJECT_SOURCE_DIR}/conformance/experiments/check_plate.py" "$<TARGET_FILE:reader-render>")
    add_test(NAME reader_render_flow_blocks COMMAND "${Python3_EXECUTABLE}"
        "${PROJECT_SOURCE_DIR}/conformance/experiments/check_flow_blocks.py" "$<TARGET_FILE:reader-render>")
    add_test(NAME reader_render_vertical_notes COMMAND "${Python3_EXECUTABLE}"
        "${PROJECT_SOURCE_DIR}/conformance/vertical/notes.py" "$<TARGET_FILE:reader-render>")
    add_test(NAME reader_render_vertical_tables COMMAND "${Python3_EXECUTABLE}"
        "${PROJECT_SOURCE_DIR}/conformance/vertical/tables.py" "$<TARGET_FILE:reader-render>")
    add_test(NAME reader_render_vertical_images COMMAND "${Python3_EXECUTABLE}"
        "${PROJECT_SOURCE_DIR}/conformance/vertical/images.py" "$<TARGET_FILE:reader-render>")
    add_test(NAME reader_render_vertical_combined COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/test_vertical_combined.py" "$<TARGET_FILE:reader-render>")
    add_test(NAME reader_render_vertical_marks COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/test_vertical_marks.py" "$<TARGET_FILE:reader-render>")
    add_test(NAME reader_render_vertical COMMAND "${Python3_EXECUTABLE}"
        "${PROJECT_SOURCE_DIR}/conformance/experiments/check_vertical.py" "$<TARGET_FILE:reader-render>")
    if((APPLE OR CMAKE_SYSTEM_NAME STREQUAL "Linux") AND Python3_VERSION VERSION_GREATER_EQUAL 3.9)
        add_test(NAME reader_render_benchmark_smoke COMMAND "${Python3_EXECUTABLE}"
            "${PROJECT_SOURCE_DIR}/conformance/benchmarks/render.py" "$<TARGET_FILE:reader-render>" --smoke)
    endif()
endif()
