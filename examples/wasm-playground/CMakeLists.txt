cmake_minimum_required(VERSION 3.22)
project(reader_core_wasm_playground LANGUAGES C CXX)

if(NOT EMSCRIPTEN)
    message(FATAL_ERROR "examples/wasm-playground must be configured with the Emscripten CMake toolchain")
endif()

set(READER_CORE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../..")

set(BOOKCORE_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(BOOKCORE_BUILD_HTML ON CACHE BOOL "" FORCE)
set(BOOKCORE_BUILD_TEXT ON CACHE BOOL "" FORCE)
set(BOOKCORE_BUILD_BIDI ON CACHE BOOL "" FORCE)
set(BOOKCORE_ENABLE_MOBI ON CACHE BOOL "" FORCE)

add_compile_options(-fexceptions)

add_subdirectory("${READER_CORE_ROOT}/book-core" book-core)

set(minizip_dir "${READER_CORE_ROOT}/book-core/third_party/zlib/contrib/minizip")
add_library(playground_zip STATIC "${minizip_dir}/ioapi.c" "${minizip_dir}/unzip.c")
target_compile_definitions(playground_zip PRIVATE NOUNCRYPT)
target_include_directories(playground_zip PUBLIC "${minizip_dir}")
target_link_libraries(playground_zip PUBLIC bookcore_zlib)

add_executable(reader_playground
    playground_wasm.cpp
    "${READER_CORE_ROOT}/examples/render/resources.cpp"
    "${READER_CORE_ROOT}/examples/render/text_platform.cpp"
)
target_compile_features(reader_playground PRIVATE cxx_std_20)
target_include_directories(reader_playground PRIVATE
    "${READER_CORE_ROOT}/examples/render"
)
target_link_libraries(reader_playground PRIVATE book_core playground_zip embind)

foreach(dependency IN ITEMS freetype plutovg)
    target_include_directories(reader_playground PRIVATE
        "$<TARGET_PROPERTY:${dependency},INTERFACE_INCLUDE_DIRECTORIES>")
    target_compile_definitions(reader_playground PRIVATE
        "$<TARGET_PROPERTY:${dependency},INTERFACE_COMPILE_DEFINITIONS>")
endforeach()

target_link_options(reader_playground PRIVATE
    --no-entry
    -fexceptions
    -sDISABLE_EXCEPTION_CATCHING=0
    -sMODULARIZE=1
    -sEXPORT_ES6=1
    -sEXPORT_NAME=createReaderCorePlayground
    -sALLOW_MEMORY_GROWTH=1
    -sINITIAL_MEMORY=33554432
    -sMAXIMUM_MEMORY=536870912
    -sSTACK_SIZE=2097152
    -sFILESYSTEM=1
    -sENVIRONMENT=web
    -sDYNAMIC_EXECUTION=0
)
set_target_properties(reader_playground PROPERTIES SUFFIX ".mjs")
