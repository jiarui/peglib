# ---------------------------------------------------------------------------
# v2 engine tests.
#
# The v2 headers live in include/peglib/v2 while the v1 headers still exist
# (docs/DESIGN.md section 9: v1 goes away at the end of phase 5). The two
# define some of the same names in namespace peg, so the v2 tests get their
# own executable; no translation unit includes both.
# ---------------------------------------------------------------------------
add_executable(peglib_v2_test
    action_test.cpp
    char32_test.cpp
    context_test.cpp
    error_test.cpp
    file_source_test.cpp
    invariant_test.cpp
    lr_token_triangle_test.cpp
    lr_triangle_repro_test.cpp
    matcher_test.cpp
    negative_path_test.cpp
    parser_test.cpp
    recover_test.cpp
    skipper_test.cpp
    sourcemap_test.cpp
    streaming_test.cpp
    to_dot_test.cpp
    token_test.cpp)

target_link_libraries(peglib_v2_test PRIVATE peglib peglib_test_main peglib_test_warnings)
target_include_directories(peglib_v2_test SYSTEM PRIVATE ${doctest_include_dir})

target_compile_definitions(peglib_v2_test PRIVATE
    PEGLIB_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
    PEGLIB_PROJECT_ROOT="${CMAKE_SOURCE_DIR}")

add_test(NAME peglib_v2_test COMMAND peglib_v2_test)

# ---------------------------------------------------------------------------
# The examples, as v2 grammars: each in an executable of its own, like the
# v1 ones (../../CMakeLists.txt).
# ---------------------------------------------------------------------------
function(peglib_add_v2_example name source)
    add_executable(${name} ${source})
    target_link_libraries(${name} PRIVATE peglib peglib_test_main peglib_test_warnings)
    target_include_directories(${name} SYSTEM PRIVATE ${doctest_include_dir})
    target_compile_definitions(${name} PRIVATE
        PEGLIB_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
        PEGLIB_PROJECT_ROOT="${CMAKE_SOURCE_DIR}")
    add_test(NAME ${name} COMMAND ${name})
endfunction()

peglib_add_v2_example(peglib_v2_json_test json_test.cpp)
if(PEGLIB_BUILD_LUA_EXAMPLES)
peglib_add_v2_example(peglib_v2_lua_test lua_test.cpp)
endif()

# ---------------------------------------------------------------------------
# "Must not compile" (docs/DESIGN.md I1, section 8.3 and appendix A). Every
# file in compile_fail/ is a grammar the compiler has to reject, for the
# reason its first line names (`// expect: <a piece of the diagnostic>`).
#
# Each case is a target outside the build, so a broken case cannot break the
# build; a ctest test builds it and wants the failure - with that diagnostic
# in the output, so a typo does not pass for the right error. The cases are
# compiled like the tests (the same flags), which is what makes "rejected"
# exact.
# ---------------------------------------------------------------------------
file(GLOB _peglib_compile_fail_sources CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/compile_fail/*.cpp")
foreach(_src IN LISTS _peglib_compile_fail_sources)
    get_filename_component(_case "${_src}" NAME_WE)
    file(STRINGS "${_src}" _expect_line REGEX "^// expect: ")
    if(NOT _expect_line)
        message(FATAL_ERROR "${_src}: a must-not-compile case starts with `// expect: <diagnostic>`")
    endif()
    string(REGEX REPLACE "^// expect: " "" _expect "${_expect_line}")

    set(_target "peglib_v2_compile_fail_${_case}")
    add_library(${_target} OBJECT "${_src}")
    set_target_properties(${_target} PROPERTIES
        EXCLUDE_FROM_ALL TRUE FOLDER "compile fail")
    target_link_libraries(${_target} PRIVATE peglib peglib_test_warnings)

    add_test(NAME ${_target}
        COMMAND "${CMAKE_COMMAND}"
            "-DTARGET=${_target}" "-DEXPECT=${_expect}"
            "-DBINARY_DIR=${CMAKE_BINARY_DIR}" "-DCONFIG=$<CONFIG>"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/compile_fail/check.cmake")
    # Each test runs the build tool on this build tree; two at once collide
    # (the VS generator's ZERO_CHECK reads its logs while another writes).
    set_tests_properties(${_target} PROPERTIES RUN_SERIAL TRUE)
endforeach()
