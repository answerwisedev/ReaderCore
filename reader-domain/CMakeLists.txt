cmake_minimum_required(VERSION 3.22.1)

project(reader_domain VERSION 0.1.0 LANGUAGES CXX)

option(READER_DOMAIN_BUILD_TESTS "Build ReaderDomain tests" OFF)

# UI-free shared reader logic (sync record merge, ...). Depends on nothing but the
# C++ standard library; it must never depend on platform APIs or on book-core.
add_library(reader_domain STATIC
    src/json.cpp
    src/record_merge.cpp
)
target_include_directories(reader_domain PUBLIC include)
target_compile_features(reader_domain PUBLIC cxx_std_20)
set_target_properties(reader_domain PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden
)
if(MSVC)
    target_compile_options(reader_domain PRIVATE /W4 /permissive-)
else()
    target_compile_options(reader_domain PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(READER_DOMAIN_BUILD_TESTS)
    enable_testing()
    add_executable(reader_domain_test tests/reader_domain_test.cpp)
    target_link_libraries(reader_domain_test PRIVATE reader_domain)
    target_compile_definitions(reader_domain_test PRIVATE
        READER_CONFORMANCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../conformance")
    add_test(NAME reader_domain_test COMMAND reader_domain_test)
endif()
