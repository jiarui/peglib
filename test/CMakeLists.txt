# ---------------------------------------------------------------------------
# Vendored doctest (single header, no network needed at build time)
# ---------------------------------------------------------------------------
set(doctest_include_dir ${CMAKE_CURRENT_SOURCE_DIR}/../third_party)

# Shared doctest main() — defines DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN once
# and is linked into every test executable so the other TUs only need
# `#include "doctest.h"`.
add_library(peglib_test_main OBJECT doctest_main.cpp)
# SYSTEM: doctest is vendored third-party code; marking the include path as
# system suppresses its diagnostics (notably the __COUNTER__ C2y warning on
# clang 22+, which -Werror escalates). This also keeps clang-tidy from
# analyzing doctest.h, which previously generated tens of thousands of
# warnings per TU and triggered the "too many errors" cutoff.
target_include_directories(peglib_test_main SYSTEM PRIVATE ${doctest_include_dir})

# Strict warning flags come from the root-defined peglib_test_warnings target
# (tests and headers are compiled cleanly without consumer CRT macros).

# Every test executable: peglib, the shared doctest main, the strict flags,
# the vendored doctest header as a SYSTEM include path, and two paths. The
# tests write their temporary files under PEGLIB_TEST_DATA_DIR: a directory
# of the build tree, never the checkout. PEGLIB_PROJECT_ROOT is where they
# read the repository's own files from (its LICENSE, mostly): the repository's
# root, which is not necessarily the top-level project of the build.
function(peglib_add_test name)
    add_executable(${name} ${ARGN})
    target_link_libraries(${name} PRIVATE peglib peglib_test_main peglib_test_warnings)
    target_include_directories(${name} SYSTEM PRIVATE ${doctest_include_dir})
    target_compile_definitions(${name} PRIVATE
        PEGLIB_TEST_DATA_DIR="${CMAKE_CURRENT_BINARY_DIR}"
        PEGLIB_PROJECT_ROOT="${PROJECT_SOURCE_DIR}")
    add_test(NAME ${name} COMMAND ${name})
endfunction()

# ---------------------------------------------------------------------------
# Library tests. One executable; a grammar in an anonymous namespace is
# private to its translation unit, so the files share nothing but name
# prefixes.
# ---------------------------------------------------------------------------
peglib_add_test(peglib_test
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
    operator_chain_test.cpp
    parser_test.cpp
    sourcemap_test.cpp
    streaming_test.cpp
    to_dot_test.cpp
    token_test.cpp)

peglib_add_test(peglib_commit_test commit_test.cpp)
peglib_add_test(peglib_recognition_table_test recognition_table_test.cpp)

peglib_add_test(peglib_recognition_core_test
    recognition_plan_test.cpp
    recognition_core_test.cpp
    recognition_lr_test.cpp)
peglib_add_test(peglib_recognition_reduce_test
    recognition_reduce_test.cpp
    recognition_value_test.cpp)

# ---------------------------------------------------------------------------
# The examples, each in an executable of its own: a JSON DOM through typed
# actions (with an explicit ws rule), and a Lua lexer plus a subset of Lua's
# grammar. The Lua one is gated on PEGLIB_BUILD_LUA_EXAMPLES.
# ---------------------------------------------------------------------------
peglib_add_test(peglib_json_test json_test.cpp)
if(PEGLIB_BUILD_LUA_EXAMPLES)
    peglib_add_test(peglib_lua_test lua_test.cpp)
endif()

# ---------------------------------------------------------------------------
# "Must not compile" (docs/DESIGN.md section 6). Every file in compile_fail/
# is a grammar the compiler has to reject, for the reason its first line names
# (`// expect: <a piece of the diagnostic>`).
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

    set(_target "peglib_compile_fail_${_case}")
    add_library(${_target} OBJECT "${_src}")
    set_target_properties(${_target} PROPERTIES
        EXCLUDE_FROM_ALL TRUE FOLDER "compile fail")
    target_link_libraries(${_target} PRIVATE peglib peglib_test_warnings)

    add_test(NAME ${_target}
        COMMAND "${CMAKE_COMMAND}"
            "-DTARGET=${_target}" "-DEXPECT=${_expect}"
            "-DBINARY_DIR=${CMAKE_BINARY_DIR}" "-DCONFIG=$<CONFIG>"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/compile_fail/check.cmake")
    # Resource-locked with warnings_are_errors on this build tree: they never
    # build concurrently with each other (avoiding MSBuild ZERO_CHECK collisions),
    # but unlike RUN_SERIAL they do not block other tests under ctest -j.
    set_tests_properties(${_target} PROPERTIES
        RESOURCE_LOCK peglib_build_tree)
endforeach()

# ---------------------------------------------------------------------------
# Three checks on the build files themselves, each with the generator and the
# compiler of this build.
#
# The warning flags above are errors on every compiler of the matrix: a
# translation unit with one plain warning (warnings_check.cpp) does not build
# with them. Without this, an edit that lost -Werror or /WX on one compiler
# would leave the tests passing there, only more quietly. It is built the way
# the must-not-compile cases are, and must name the variable, so a failure for
# another reason does not pass for this one.
#
# The repository, configured as the top-level project (configure_check.cmake),
# warns about nothing. CMake's warnings to the author of a build file are
# shown only there, and a generator expression that is not well formed under
# GCC or Clang would otherwise wait for a developer with that compiler.
#
# And the repository as a subproject (subproject/): a consumer adds it with
# add_subdirectory and links peglib::peglib.
# ---------------------------------------------------------------------------
add_library(peglib_warnings_check OBJECT warnings_check.cpp)
set_target_properties(peglib_warnings_check PROPERTIES
    EXCLUDE_FROM_ALL TRUE FOLDER "compile fail")
target_link_libraries(peglib_warnings_check PRIVATE peglib_test_warnings)

add_test(NAME peglib_warnings_are_errors
    COMMAND "${CMAKE_COMMAND}"
        "-DTARGET=peglib_warnings_check" "-DEXPECT='unused'"
        "-DBINARY_DIR=${CMAKE_BINARY_DIR}" "-DCONFIG=$<CONFIG>"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/compile_fail/check.cmake")
# Builds in this tree, so shares the same build resource lock.
set_tests_properties(peglib_warnings_are_errors PROPERTIES
    RESOURCE_LOCK peglib_build_tree)

# The two below configure other trees; they build nothing in this one.
set(_peglib_build_args
    "-DGENERATOR:INTERNAL=${CMAKE_GENERATOR}"
    "-DGENERATOR_PLATFORM:INTERNAL=${CMAKE_GENERATOR_PLATFORM}"
    "-DCXX_COMPILER:INTERNAL=${CMAKE_CXX_COMPILER}"
    "-DCONFIG=$<CONFIG>")
if(NOT CMAKE_CONFIGURATION_TYPES)
    # A single-configuration generator builds what CMAKE_BUILD_TYPE names. A
    # multi-configuration one warns about a CMAKE_BUILD_TYPE it is given.
    list(APPEND _peglib_build_args "-DBUILD_TYPE=$<CONFIG>")
endif()

add_test(NAME peglib_configure_is_clean
    COMMAND "${CMAKE_COMMAND}"
        "-DPEGLIB_DIR=${PROJECT_SOURCE_DIR}"
        "-DBINARY_DIR=${CMAKE_BINARY_DIR}/configure-check"
        ${_peglib_build_args}
        -P "${CMAKE_CURRENT_SOURCE_DIR}/configure_check.cmake")

add_test(NAME peglib_as_subproject
    COMMAND "${CMAKE_COMMAND}"
        "-DPEGLIB_DIR=${PROJECT_SOURCE_DIR}"
        "-DBINARY_DIR=${CMAKE_BINARY_DIR}/subproject-check"
        "-DEXE_SUFFIX:INTERNAL=${CMAKE_EXECUTABLE_SUFFIX}"
        ${_peglib_build_args}
        -P "${CMAKE_CURRENT_SOURCE_DIR}/subproject/check.cmake")

# PEGLIB_BUILD_BENCHMARKS is an R4 placeholder and defines no targets here.
