# ---------------------------------------------------------------------------
# v2 engine tests.
#
# The v2 headers live in include/peglib/v2 while the v1 headers still exist
# (docs/DESIGN.md section 9: v1 goes away at the end of phase 5). The two
# define some of the same names in namespace peg, so the v2 tests get their
# own executable; no translation unit includes both.
# ---------------------------------------------------------------------------
add_executable(peglib_v2_test
    context_test.cpp
    error_test.cpp
    file_source_test.cpp
    invariant_test.cpp
    lr_token_triangle_test.cpp
    lr_triangle_repro_test.cpp
    negative_path_test.cpp
    parser_test.cpp
    recover_test.cpp
    sourcemap_test.cpp
    streaming_test.cpp)

target_link_libraries(peglib_v2_test PRIVATE peglib peglib_test_main peglib_test_warnings)
target_include_directories(peglib_v2_test SYSTEM PRIVATE ${doctest_include_dir})

target_compile_definitions(peglib_v2_test PRIVATE
    PEGLIB_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
    PEGLIB_PROJECT_ROOT="${CMAKE_SOURCE_DIR}")

add_test(NAME peglib_v2_test COMMAND peglib_v2_test)
