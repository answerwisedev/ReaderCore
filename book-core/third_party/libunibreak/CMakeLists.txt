# BookCore build adapter; upstream sources are unmodified.
add_library(bookcore_unibreak STATIC
    src/unibreakbase.c src/unibreakdef.c
    src/linebreak.c src/linebreakdata.c src/linebreakdef.c
    src/eastasianwidthdef.c src/emojidef.c src/graphemebreak.c src/wordbreak.c
)
target_include_directories(bookcore_unibreak PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
set_target_properties(bookcore_unibreak PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_compile_features(bookcore_unibreak PRIVATE c_std_99)
