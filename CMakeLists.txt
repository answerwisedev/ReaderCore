cmake_minimum_required(VERSION 3.22.1)

# ReaderCore is the single source for the portable reader cores. Platform
# projects may keep calling add_subdirectory() on book-core/ or
# dictionary-core/ directly; this root project exists for standalone builds,
# tests and release verification.
file(STRINGS "${CMAKE_CURRENT_LIST_DIR}/VERSION" READER_CORE_VERSION LIMIT_COUNT 1)
project(reader_core VERSION ${READER_CORE_VERSION} LANGUAGES C CXX)

option(READER_CORE_BUILD_BOOK "Build BookCore" ON)
option(READER_CORE_BUILD_DICTIONARY "Build DictionaryCore" ON)
option(READER_CORE_BUILD_DOMAIN "Build ReaderDomain (UI-free shared logic)" ON)
option(READER_CORE_BUILD_TESTS "Build and register the core tests" OFF)
option(READER_CORE_BUILD_EXAMPLES "Build runnable ReaderCore examples" OFF)
option(READER_CORE_BUILD_FUZZERS "Build the HTML/CSS layout fuzz target" OFF)

if(READER_CORE_BUILD_TESTS)
    enable_testing()
    set(BOOKCORE_BUILD_TESTS ON CACHE BOOL "" FORCE)
    set(DICTIONARY_CORE_BUILD_TESTS ON CACHE BOOL "" FORCE)
    set(READER_DOMAIN_BUILD_TESTS ON CACHE BOOL "" FORCE)
endif()

if(READER_CORE_BUILD_BOOK)
    add_subdirectory(book-core)
endif()

if(READER_CORE_BUILD_DICTIONARY)
    add_subdirectory(dictionary-core)
endif()

if(READER_CORE_BUILD_DOMAIN)
    add_subdirectory(reader-domain)
endif()

if(READER_CORE_BUILD_EXAMPLES AND READER_CORE_BUILD_BOOK)
    add_subdirectory(examples)
endif()

if(READER_CORE_BUILD_FUZZERS AND READER_CORE_BUILD_BOOK)
    add_subdirectory(book-core/fuzz)
endif()
