if(READER_CORE_BUILD_DOMAIN)
    add_executable(reader_core_quickstart_demo quickstart_demo.cpp)
    target_compile_features(reader_core_quickstart_demo PRIVATE cxx_std_20)
    target_link_libraries(reader_core_quickstart_demo PRIVATE book_core reader_domain)

    if (MSVC)
        target_compile_options(reader_core_quickstart_demo PRIVATE /W4 /permissive-)
    else()
        target_compile_options(reader_core_quickstart_demo PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    if (READER_CORE_BUILD_TESTS)
        add_test(NAME reader_core_quickstart_demo COMMAND reader_core_quickstart_demo)
    endif()
endif()

if(BOOKCORE_BUILD_HTML AND BOOKCORE_BUILD_TEXT AND BOOKCORE_BUILD_BIDI)
    add_subdirectory(render)
endif()
