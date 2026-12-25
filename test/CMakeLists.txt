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

# ---------------------------------------------------------------------------
# Warning flags for the TEST targets only (not the INTERFACE peglib library,
# so consumers of peglib are not forced into -Werror). GCC/Clang get the full
# -Wall -Wextra -Wpedantic -Werror treatment; MSVC uses /W4 /WX. This catches
# issues in both the tests and the header-only library as compiled here.
# ---------------------------------------------------------------------------
add_library(peglib_test_warnings INTERFACE)
# -Wno-#warnings has a #, which only a quoted argument can hold; and a
# closing quote right before the > that ends an expression is what CMake 4
# warns the author about. The flag comes from a variable instead.
set(peglib_no_warning_directive "-Wno-#warnings")
target_compile_options(peglib_test_warnings INTERFACE
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:
        -Wall -Wextra -Wpedantic -Werror ${peglib_no_warning_directive}>
    $<$<CXX_COMPILER_ID:MSVC>:/W4 /WX /utf-8 /bigobj>)
# /utf-8 (MSVC): the source and execution charsets are UTF-8 whatever the
# machine's code page is, so the UTF-8 literals in the tests are the same
# bytes on a zh-CN desktop (code page 936) as on the en-US CI runner. Without
# it MSVC reads the files in the active code page: C4819 (an error under
# /WX) on 936, and silently re-encoded bytes on 1252. It lives here, not on
# the peglib INTERFACE target, on purpose: consumers decide for their own
# targets (the library headers themselves are ASCII-only).
# -Wno-#warnings: libstdc++ 16's <ciso646> (removed in C++20) emits a #warning
# that -Werror escalates; doctest.h pulls it in transitively. Only libstdc++
# 16 fires it, but the flag is harmless elsewhere — GCC silently ignores
# unknown -Wno-* options, and clang has long recognized -W#warnings — so it's
# applied unconditionally rather than probed.
#
# No _CRT_SECURE_NO_WARNINGS with /W4 /WX: the tests compile the headers the
# way a consumer that copies include/ does, and they are clean there by
# themselves (std::fopen in file_source.h is scoped with a pragma). The peglib
# target does not define it either.
#
# -Wno-c2y-extensions: clang 22+ (under -Wpedantic) flags __COUNTER__ — used by
# doctest's DOCTEST_ANONYMOUS macro at every TEST_CASE / SUBCASE site — as a C2y
# extension, landing in test code despite doctest.h being a SYSTEM header. The
# flag exists only in clang 22+; older Clang rejects it (and -Werror
# escalates the rejection), so it's version-gated rather than probed. Library
# headers never use __COUNTER__, so this only affects doctest macro expansions.
if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang"
   AND CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL "22")
    target_compile_options(peglib_test_warnings INTERFACE -Wno-c2y-extensions)
endif()

target_link_libraries(peglib_yueshi_frontend PRIVATE peglib_test_warnings)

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

# RecognitionTable R0 compile-only probes. They instantiate parse/reduce
# declarations without linking (R1/R2 provide the bodies). Kept in ALL so
# every compiler/warning configuration checks the no-ACT API examples.
foreach(_mode IN ITEMS 1 2 3)
    add_library(peglib_recognition_r0_probe_${_mode} OBJECT
        perf/recognition_r0_probe.cpp)
    target_link_libraries(peglib_recognition_r0_probe_${_mode}
        PRIVATE peglib peglib_test_warnings)
    target_compile_definitions(peglib_recognition_r0_probe_${_mode}
        PRIVATE RECOGNITION_PROBE_MODE=${_mode})
endforeach()

# RecognitionTable R1 recognition core tests and compile-scale / clang-tidy
# probes. R1 probe includes only <peglib/parse.h> and <peglib/context.h>.
peglib_add_test(peglib_recognition_core_test
    recognition_plan_test.cpp
    recognition_core_test.cpp
    recognition_lr_test.cpp)
peglib_add_test(peglib_recognition_reduce_test
    recognition_reduce_test.cpp
    recognition_value_test.cpp)
foreach(_mode IN ITEMS 1 2 3)
    add_library(peglib_recognition_r1_probe_${_mode} OBJECT
        perf/recognition_r1_probe.cpp)
    target_link_libraries(peglib_recognition_r1_probe_${_mode}
        PRIVATE peglib peglib_test_warnings)
    target_compile_definitions(peglib_recognition_r1_probe_${_mode}
        PRIVATE RECOGNITION_R1_PROBE_MODE=${_mode})
endforeach()

# RecognitionTable R2 reduction / seal compile-scale and clang-tidy probes.
# Modes 5 and 6 compare an anchored root vs an unanchored root over the same
# 80-rule 8-tier DAG subgraph (unified full-graph verification baseline).
foreach(_mode IN ITEMS 1 2 3 5 6)
    add_library(peglib_recognition_r2_probe_${_mode} OBJECT
        perf/recognition_r2_probe.cpp)
    target_link_libraries(peglib_recognition_r2_probe_${_mode}
        PRIVATE peglib peglib_test_warnings)
    target_compile_definitions(peglib_recognition_r2_probe_${_mode}
        PRIVATE RECOGNITION_R2_PROBE_MODE=${_mode})
endforeach()

# Full LuaParser typed AST + fixed bytecode Actions compile-scale probe.
add_library(peglib_recognition_r2_yueshi_probe OBJECT
    perf/recognition_r2_yueshi_probe.cpp)
target_link_libraries(peglib_recognition_r2_yueshi_probe
    PRIVATE peglib peglib_test_warnings)
target_include_directories(peglib_recognition_r2_yueshi_probe
    PRIVATE ${PROJECT_SOURCE_DIR}/yueshi/include)

# Cross-platform frontend tests for the owning TokenStream, compact
# StreamToken text references, AST fold/move semantics, and compatibility
# adapters. Only lexer/parser/compile TUs are needed (no POSIX evaluator).
peglib_add_test(peglib_yueshi_frontend_test
    yueshi_frontend_test.cpp)
target_link_libraries(peglib_yueshi_frontend_test PRIVATE peglib_yueshi_frontend)
target_include_directories(peglib_yueshi_frontend_test PRIVATE
    ${PROJECT_SOURCE_DIR}/yueshi/include)


# Existing yueshi lexer/parser unit tests also build as peglib tests,
# exercising the legacy tokenize()/Parser
# compatibility adapters over the new TokenStream implementation.
peglib_add_test(peglib_yueshi_compat_test
    ../yueshi/test/test.cpp
    ../yueshi/test/lex_correctness.cpp
    ../yueshi/test/parser_test.cpp
    ../yueshi/test/parser_structure.cpp
    ../yueshi/test/parser_corpus.cpp)
target_link_libraries(peglib_yueshi_compat_test PRIVATE peglib_yueshi_frontend)
target_include_directories(peglib_yueshi_compat_test PRIVATE
    ${PROJECT_SOURCE_DIR}/yueshi/include
    ${PROJECT_SOURCE_DIR}/yueshi/test)
target_compile_definitions(peglib_yueshi_compat_test PRIVATE
    YUESHI_CORPUS_DIR="${PROJECT_SOURCE_DIR}/yueshi/test/corpus/lua-5.4.8-tests")

# ---------------------------------------------------------------------------
# The examples, each in an executable of its own: a JSON DOM through typed
# actions (with a skipper), and a Lua lexer plus a subset of Lua's grammar.
# The Lua one is gated on PEGLIB_BUILD_LUA_EXAMPLES so it can be disabled
# independently of the core test suite.
# ---------------------------------------------------------------------------
peglib_add_test(peglib_json_test json_test.cpp)
if(PEGLIB_BUILD_LUA_EXAMPLES)
    peglib_add_test(peglib_lua_test lua_test.cpp)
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
    # Each test runs the build tool on this build tree; two at once collide
    # (the VS generator's ZERO_CHECK reads its logs while another writes).
    set_tests_properties(${_target} PROPERTIES RUN_SERIAL TRUE)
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
# It builds in this tree, like the cases above.
set_tests_properties(peglib_warnings_are_errors PROPERTIES RUN_SERIAL TRUE)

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

# ---------------------------------------------------------------------------
# Benchmarks: legacy benchmark executables were removed in R3. R4 rebuilds
# benchmark harnesses on the new RecognitionTable public API. Keep the
# PEGLIB_BUILD_BENCHMARKS option accepted so existing CMake invocations work.
# ---------------------------------------------------------------------------
