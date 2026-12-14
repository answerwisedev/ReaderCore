cmake_minimum_required(VERSION 3.22.1)

project(dictionary_core VERSION 0.1.0 LANGUAGES C CXX)

option(DICTIONARY_CORE_BUILD_TESTS "Build portable DictionaryCore tests" OFF)

add_library(dictionary_lzokay STATIC third_party/lzokay/lzokay.cpp)
target_include_directories(dictionary_lzokay PUBLIC third_party/lzokay)
target_compile_features(dictionary_lzokay PUBLIC cxx_std_20)
set_target_properties(dictionary_lzokay PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden
)

if(ANDROID)
    find_library(DICTIONARY_ZLIB_TARGET z REQUIRED)
else()
    find_package(ZLIB REQUIRED)
    set(DICTIONARY_ZLIB_TARGET ZLIB::ZLIB)
endif()

add_library(dictionary_core STATIC src/mdict.cpp)
target_include_directories(dictionary_core PUBLIC include)
target_compile_features(dictionary_core PUBLIC cxx_std_20)
target_link_libraries(dictionary_core PRIVATE dictionary_lzokay ${DICTIONARY_ZLIB_TARGET})
set_target_properties(dictionary_core PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden
)

if(MSVC)
    target_compile_options(dictionary_core PRIVATE /W4 /permissive-)
else()
    target_compile_options(dictionary_core PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(DICTIONARY_CORE_BUILD_TESTS)
    enable_testing()
    add_executable(dictionary_core_test tests/mdict_test.cpp)
    target_compile_features(dictionary_core_test PRIVATE cxx_std_20)
    target_link_libraries(dictionary_core_test PRIVATE
        dictionary_core
        dictionary_lzokay
        ${DICTIONARY_ZLIB_TARGET}
    )
    add_test(NAME dictionary_core_test COMMAND dictionary_core_test)
endif()
