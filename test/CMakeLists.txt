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
target_compile_options(peglib_test_warnings INTERFACE
    $<$<OR:$<CXX_COMPILER_ID:GNU>,$<CXX_COMPILER_ID:Clang>,$<CXX_COMPILER_ID:AppleClang>>:
        -Wall -Wextra -Wpedantic -Werror "-Wno-#warnings">
    $<$<CXX_COMPILER_ID:MSVC>:/W4 /WX /utf-8>)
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
# themselves (std::fopen in input.h is scoped with a pragma). The peglib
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

# Every test executable: peglib, the shared doctest main, the strict flags,
# the vendored doctest header as a SYSTEM include path, and the two paths the
# tests read files from (the repository's LICENSE, mostly).
function(peglib_add_test name)
    add_executable(${name} ${ARGN})
    target_link_libraries(${name} PRIVATE peglib peglib_test_main peglib_test_warnings)
    target_include_directories(${name} SYSTEM PRIVATE ${doctest_include_dir})
    target_compile_definitions(${name} PRIVATE
        PEGLIB_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
        PEGLIB_PROJECT_ROOT="${CMAKE_SOURCE_DIR}")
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
    parser_test.cpp
    recover_test.cpp
    skipper_test.cpp
    sourcemap_test.cpp
    streaming_test.cpp
    to_dot_test.cpp
    token_test.cpp)

peglib_add_test(peglib_commit_test commit_test.cpp)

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
# Performance benchmark harness (NOT a test — not registered with ctest).
# Gated on PEGLIB_BUILD_BENCHMARKS (OFF by default) so it never perturbs the
# normal test build. Measures end-to-end parse time on representative
# workloads (JSON, arithmetic backtracking, left-recursion, Lua). Uses only
# std::chrono — no google-benchmark dependency. The numbers it is compared
# against are in perf/BASELINE.md, together with compile_time.cmake.
# ---------------------------------------------------------------------------
if(PEGLIB_BUILD_BENCHMARKS)
    add_executable(peglib_bench
        perf/bench.cpp)
    target_link_libraries(peglib_bench PRIVATE peglib peglib_test_warnings)
    target_include_directories(peglib_bench PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/perf)
    # Optimized build only: numbers from an unoptimized build are not
    # comparable with BASELINE.md. The peglib INTERFACE target does not
    # impose an optimization level, so set it here for every configuration.
    # (MSVC has no such override: its Debug configuration stays unoptimized.)
    target_compile_options(peglib_bench PRIVATE
        $<$<OR:$<CXX_COMPILER_ID:GNU>,$<CXX_COMPILER_ID:Clang>,$<CXX_COMPILER_ID:AppleClang>>:-O2>)
    # An 8 MB stack, what BASELINE.md's recursion-depth figures assume. It is
    # the default on Linux; MSVC's link default is 1 MB, which the json deep
    # nest workload (depth 1500) overflows before printing anything. A build
    # with larger frames (MSVC Debug, AddressSanitizer) overflows even with
    # 8 MB; bench.cpp gives those a shallower nest.
    if(MSVC)
        target_link_options(peglib_bench PRIVATE /STACK:8388608)
    endif()
endif()
