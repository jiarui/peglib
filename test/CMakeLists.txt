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
# -Wno-c2y-extensions: clang 22+ (under -Wpedantic) flags __COUNTER__ — used by
# doctest's DOCTEST_ANONYMOUS macro at every TEST_CASE / SUBCASE site — as a C2y
# extension, landing in test code despite doctest.h being a SYSTEM header. The
# flag exists only in clang 22+; CI's clang-14/17 reject it (and -Werror
# escalates the rejection), so it's version-gated rather than probed. Library
# headers never use __COUNTER__, so this only affects doctest macro expansions.
if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang"
   AND CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL "22")
    target_compile_options(peglib_test_warnings INTERFACE -Wno-c2y-extensions)
endif()

# ---------------------------------------------------------------------------
# Core library tests
# ---------------------------------------------------------------------------
add_executable(peglib_test
    main.cpp
    rule_test.cpp
    grammar_test.cpp
    parser_test.cpp
    context_test.cpp
    file_source_test.cpp
    sourcemap_test.cpp
    parse_tree_test.cpp
    error_test.cpp
    recursive_leak_test.cpp
    negative_path_test.cpp
    char32_smoke_test.cpp
    token_char_test.cpp
    skipper_test.cpp
    to_dot_test.cpp
    recover_test.cpp
    typed_action_test.cpp
    matcher_test.cpp
    lr_triangle_repro_test.cpp
    alias_action_test.cpp
    lr_token_triangle_test.cpp
    streaming_test.cpp)

target_link_libraries(peglib_test PRIVATE peglib peglib_test_main peglib_test_warnings)
target_include_directories(peglib_test SYSTEM PRIVATE ${doctest_include_dir})

target_compile_definitions(peglib_test PRIVATE
    PEGLIB_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
    PEGLIB_PROJECT_ROOT="${CMAKE_SOURCE_DIR}")

add_test(NAME peglib_test COMMAND peglib_test)

# v2 engine tests (include/peglib/v2), a separate executable - see v2/CMakeLists.txt.
add_subdirectory(v2)

# ---------------------------------------------------------------------------
# Lua lexer/parser smoke tests (no external deps beyond doctest).
# Gated on PEGLIB_BUILD_LUA_EXAMPLES so they can be disabled independently
# of the core test suite (they're real-world examples, not library regressions).
# ---------------------------------------------------------------------------
if(PEGLIB_BUILD_LUA_EXAMPLES)
add_executable(peglib_lua_test
    lua_lex.cpp
    lua.cpp)

target_link_libraries(peglib_lua_test PRIVATE peglib peglib_test_main peglib_test_warnings)
target_include_directories(peglib_lua_test SYSTEM PRIVATE ${doctest_include_dir})
target_compile_definitions(peglib_lua_test PRIVATE
    PEGLIB_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}")

add_test(NAME peglib_lua_test COMMAND peglib_lua_test)
endif()

# ---------------------------------------------------------------------------
# JSON grammar example tests
# ---------------------------------------------------------------------------
add_executable(peglib_json_test
    json_test.cpp)

target_link_libraries(peglib_json_test PRIVATE peglib peglib_test_main peglib_test_warnings)
target_include_directories(peglib_json_test SYSTEM PRIVATE ${doctest_include_dir})
target_compile_definitions(peglib_json_test PRIVATE
    PEGLIB_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}")

add_test(NAME peglib_json_test COMMAND peglib_json_test)

# ---------------------------------------------------------------------------
# JSON-with-auto-skip comparison test. A separate target so the two JSON
# grammars (manual ws threading vs set_skipper) live in independent TUs and
# can be compared directly.
# ---------------------------------------------------------------------------
add_executable(peglib_json_skipper_test
    json_skipper_test.cpp)

target_link_libraries(peglib_json_skipper_test PRIVATE peglib peglib_test_main peglib_test_warnings)
target_include_directories(peglib_json_skipper_test SYSTEM PRIVATE ${doctest_include_dir})
target_compile_definitions(peglib_json_skipper_test PRIVATE
    PEGLIB_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}")

add_test(NAME peglib_json_skipper_test COMMAND peglib_json_skipper_test)

# ---------------------------------------------------------------------------
# Performance benchmark harness (NOT a test — not registered with ctest).
# Gated on PEGLIB_BUILD_BENCHMARKS (OFF by default) so it never perturbs the
# normal test build. Measures end-to-end parse time on representative
# workloads (JSON, arithmetic backtracking, left-recursion, Lua). Uses only
# std::chrono — no google-benchmark dependency.
# ---------------------------------------------------------------------------
if(PEGLIB_BUILD_BENCHMARKS)
    add_executable(peglib_bench
        perf/bench.cpp)
    target_link_libraries(peglib_bench PRIVATE peglib peglib_test_warnings)
    target_include_directories(peglib_bench PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/perf)
    # Optimized build only — benchmark numbers at -O0 are meaningless. The
    # peglib INTERFACE target does not impose an optimization level, so set it
    # here unconditionally without clobbering the caller's other flags.
    target_compile_options(peglib_bench PRIVATE
        $<$<OR:$<CXX_COMPILER_ID:GNU>,$<CXX_COMPILER_ID:Clang>,$<CXX_COMPILER_ID:AppleClang>>:-O2>)
endif()

