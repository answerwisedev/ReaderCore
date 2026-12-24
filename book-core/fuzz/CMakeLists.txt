# M0 item 8: HTML/CSS fuzzing of the chapter entry points.
# Configure with -DREADER_CORE_BUILD_FUZZERS=ON. Sanitizers are recommended:
#   -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer"
# With a clang that ships libFuzzer, add -DREADER_CORE_LIBFUZZER=ON to link
# the libFuzzer engine instead of the bundled mutation driver.
option(READER_CORE_LIBFUZZER "Link the fuzz target against libFuzzer" OFF)

set(_fuzz_font "${CMAKE_CURRENT_SOURCE_DIR}/../../conformance/experiments/fonts/FieldJP-Regular.otf")
if(READER_CORE_LIBFUZZER)
    add_executable(reader-layout-fuzz html_layout_fuzz.cpp)
    target_compile_options(reader-layout-fuzz PRIVATE -fsanitize=fuzzer)
    target_link_options(reader-layout-fuzz PRIVATE -fsanitize=fuzzer)
else()
    add_executable(reader-layout-fuzz html_layout_fuzz.cpp fuzz_main.cpp)
endif()
target_link_libraries(reader-layout-fuzz PRIVATE book_core)
target_compile_features(reader-layout-fuzz PRIVATE cxx_std_20)
target_compile_definitions(reader-layout-fuzz PRIVATE READER_FUZZ_DEFAULT_FONT="${_fuzz_font}")

if(BOOKCORE_BUILD_TESTS AND NOT READER_CORE_LIBFUZZER)
    # Short, deterministic smoke run on every test pass; longer campaigns run
    # the same binary with --seconds.
    add_test(NAME reader_layout_fuzz_smoke
        COMMAND reader-layout-fuzz "${CMAKE_CURRENT_SOURCE_DIR}/seeds"
                --runs 400 --seed 1 --timeout 60 --out "${CMAKE_CURRENT_BINARY_DIR}/smoke")
endif()
