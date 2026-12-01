# doctest is bundled inside the peglib submodule (third_party/doctest.h).
set(doctest_include_dir ${CMAKE_SOURCE_DIR}/include/peglib/third_party)

# Shared doctest main() — defines DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN once.
add_library(yueshi_test_main OBJECT doctest_main.cpp)
target_include_directories(yueshi_test_main PRIVATE ${doctest_include_dir})

# Apply sanitizer flags to test translation units too, so the ASan+UBSan CI
# matrix actually instruments the code under test (lex.cpp is compiled into
# the test binary, not linked from the yueshi target).
function(yueshi_test_enable_sanitizers target)
    if(YUESHI_ENABLE_SANITIZERS AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${target} PRIVATE
            -fsanitize=address,undefined -fno-omit-frame-pointer -g)
        target_link_options(${target} PRIVATE -fsanitize=address,undefined)
    endif()
endfunction()

# The standard library + runtime TUs shared by every evaluator-driving test
# target. Kept in one place so adding a new lib (utf8, debug, ...) doesn't
# require touching every target definition.
set(yueshi_eval_tus
    ../src/lua/state.cpp
    ../src/lua/evaluator.cpp
    ../src/lua/compile.cpp
    ../src/lua/goto_check.cpp
    ../src/lua/strlib.cpp
    ../src/lua/tablib.cpp
    ../src/lua/mathlib.cpp
    ../src/lua/iolib.cpp
    ../src/lua/oslib.cpp
    ../src/lua/utf8lib.cpp
    ../src/lua/packagelib.cpp
    ../src/lua/dblib.cpp
    ../src/lua/corolib.cpp
    ../src/lua/free_vars.cpp
    ../src/lua/pattern.cpp
    ../src/lua/numops.cpp
    ../src/lua/heap.cpp
    ../src/lua/parser.cpp
    ../src/lua/lex.cpp)

# Helper: declare a test target that compiles `main_src` + the shared
# evaluator TUs, links peglib + doctest, optionally defines YUESHI_CORPUS_DIR,
# registers with ctest.
function(yueshi_eval_test name main_src)
    cmake_parse_arguments(ARG
        "WITHOUT_STATE"          # one-value options
        "CORPUS_DIR;TIMEOUT"     # single-value
        ""                       # multi-value
        ${ARGN})
    if(ARG_WITHOUT_STATE)
        set(tus ${yueshi_eval_tus})
        list(REMOVE_ITEM tus ../src/lua/state.cpp)
    else()
        set(tus ${yueshi_eval_tus})
    endif()
    add_executable(${name} ${main_src} ${tus})
    target_link_libraries(${name} PRIVATE peglib yueshi_test_main)
    target_include_directories(${name} PRIVATE
        ${doctest_include_dir}
        ${CMAKE_SOURCE_DIR}/include)
    if(ARG_CORPUS_DIR)
        target_compile_definitions(${name} PRIVATE
            YUESHI_CORPUS_DIR="${ARG_CORPUS_DIR}")
    endif()
    yueshi_test_enable_sanitizers(${name})
    add_test(NAME ${name} COMMAND ${name})
    if(ARG_TIMEOUT)
        set_tests_properties(${name} PROPERTIES TIMEOUT ${ARG_TIMEOUT})
    endif()
endfunction()

# Lexer unit tests: existing cases + the correctness/regression suite.
add_executable(yueshi_lua_lex_test
    test.cpp
    lex_correctness.cpp
    ../src/lua/lex.cpp)
target_link_libraries(yueshi_lua_lex_test PRIVATE peglib yueshi_test_main)
target_include_directories(yueshi_lua_lex_test PRIVATE
    ${doctest_include_dir}
    ${CMAKE_SOURCE_DIR}/include)
yueshi_test_enable_sanitizers(yueshi_lua_lex_test)
add_test(NAME yueshi_lua_lex_test COMMAND yueshi_lua_lex_test)

# Parser unit tests: lex → Parser::parse → ASTPrinter assertions on precedence,
# left-recursion (var/functioncall/prefixexp), statements. The grammar/AST
# code lives in headers; only parser.cpp + lex.cpp compile in here.
add_executable(yueshi_lua_parser_test
    parser_test.cpp
    parser_structure.cpp
    ../src/lua/parser.cpp
    ../src/lua/lex.cpp)
target_link_libraries(yueshi_lua_parser_test PRIVATE peglib yueshi_test_main)
target_include_directories(yueshi_lua_parser_test PRIVATE
    ${doctest_include_dir}
    ${CMAKE_SOURCE_DIR}/include)
yueshi_test_enable_sanitizers(yueshi_lua_parser_test)
add_test(NAME yueshi_lua_parser_test COMMAND yueshi_lua_parser_test)

# Parser corpus acceptance: run the parser over the official Lua 5.4.8 test
# suite and assert clean parses (with an explicit known-failure allowlist).
# The corpus is checked in under test/corpus/lua-5.4.8-tests/; the path is
# baked in via YUESHI_CORPUS_DIR so the test does not depend on CWD.
add_executable(yueshi_lua_parser_corpus
    parser_corpus.cpp
    ../src/lua/parser.cpp
    ../src/lua/lex.cpp)
target_link_libraries(yueshi_lua_parser_corpus PRIVATE peglib yueshi_test_main)
target_include_directories(yueshi_lua_parser_corpus PRIVATE
    ${doctest_include_dir}
    ${CMAKE_SOURCE_DIR}/include)
target_compile_definitions(yueshi_lua_parser_corpus PRIVATE
    YUESHI_CORPUS_DIR="${CMAKE_SOURCE_DIR}/test/corpus/lua-5.4.8-tests")
yueshi_test_enable_sanitizers(yueshi_lua_parser_corpus)
add_test(NAME yueshi_lua_parser_corpus COMMAND yueshi_lua_parser_corpus)

# Heap/GC unit tests: verify the runtime memory layer (value.h + heap.cpp) in
# isolation, before the evaluator is stacked on top. heap.cpp is the only TU
# under test (the object types are header-only).
add_executable(yueshi_lua_gc_test
    gc_test.cpp
    ../src/lua/heap.cpp)
target_link_libraries(yueshi_lua_gc_test PRIVATE peglib yueshi_test_main)
target_include_directories(yueshi_lua_gc_test PRIVATE
    ${doctest_include_dir}
    ${CMAKE_SOURCE_DIR}/include)
yueshi_test_enable_sanitizers(yueshi_lua_gc_test)
add_test(NAME yueshi_lua_gc_test COMMAND yueshi_lua_gc_test)

# Evaluator unit tests: lex -> parse -> Evaluator::run, assert on returned
# LuaValues. The evaluator + heap + parser + lex TUs compile in here.
yueshi_eval_test(yueshi_lua_evaluator_test evaluator_test.cpp
    WITHOUT_STATE
    CORPUS_DIR "${CMAKE_SOURCE_DIR}/test/corpus")

# string.pack/unpack/packsize corpus acceptance: run the official tpack.lua
# end-to-end through the evaluator. High-leverage gate for M3.2.5 (~420
# runtime assertions in a single file).
yueshi_eval_test(yueshi_lua_pack_corpus pack_corpus.cpp
    WITHOUT_STATE
    CORPUS_DIR "${CMAKE_SOURCE_DIR}/test/corpus/lua-5.4.8-tests")

# goto corpus acceptance: runs the FULL official goto.lua (compile checks
# R1-R4 + runtime goto + debug.upvalueid topology + <close> scope closing).
yueshi_eval_test(yueshi_lua_goto_corpus goto_corpus.cpp
    CORPUS_DIR "${CMAKE_SOURCE_DIR}/test/corpus")

# vararg corpus: vararg.lua exercises varargs/select/pack/unpack. No M4 deps.
yueshi_eval_test(yueshi_lua_vararg_corpus vararg_corpus.cpp
    CORPUS_DIR "${CMAKE_SOURCE_DIR}/test/corpus")

# sort corpus: sort.lua exercises table.sort/insert/move/unpack/concat.
# Sets _soft=true to use the 5000-element limit.
yueshi_eval_test(yueshi_lua_sort_corpus sort_corpus.cpp
    CORPUS_DIR "${CMAKE_SOURCE_DIR}/test/corpus")

# verybig corpus: verybig.lua tests large programs. _soft=true skips >64k.
yueshi_eval_test(yueshi_lua_verybig_corpus verybig_corpus.cpp
    CORPUS_DIR "${CMAKE_SOURCE_DIR}/test/corpus")

# utf8 corpus: full utf8.lua (lax mode + all edge cases).
yueshi_eval_test(yueshi_lua_utf8_corpus utf8_corpus.cpp
    CORPUS_DIR "${CMAKE_SOURCE_DIR}/test/corpus")

# pm corpus: pm.lua with _soft=true (full pattern engine).
yueshi_eval_test(yueshi_lua_pm_corpus pm_corpus.cpp
    CORPUS_DIR "${CMAKE_SOURCE_DIR}/test/corpus")

# bitwise corpus: bitwise.lua (+ require"bwcoercion" via package.path).
yueshi_eval_test(yueshi_lua_bitwise_corpus bitwise_corpus.cpp
    CORPUS_DIR "${CMAKE_SOURCE_DIR}/test/corpus")

yueshi_eval_test(yueshi_lua_closure_corpus closure_corpus.cpp
    CORPUS_DIR "${CMAKE_SOURCE_DIR}/test/corpus")

# big corpus: big.lua with _soft=true (trivial early-return path).
yueshi_eval_test(yueshi_lua_big_corpus big_corpus.cpp
    CORPUS_DIR "${CMAKE_SOURCE_DIR}/test/corpus")

# nextvar corpus: nextvar.lua (next/pairs/#/sort). testC sections auto-skip.
yueshi_eval_test(yueshi_lua_nextvar_corpus nextvar_corpus.cpp
    CORPUS_DIR "${CMAKE_SOURCE_DIR}/test/corpus")

# api corpus: api.lua (vacuous — entire file testC-gated, skips without T).
yueshi_eval_test(yueshi_lua_api_corpus api_corpus.cpp
    CORPUS_DIR "${CMAKE_SOURCE_DIR}/test/corpus")

# coroutine corpus: coroutine.lua (_soft=true; testC sections auto-skip).
yueshi_eval_test(yueshi_lua_coroutine_corpus coroutine_corpus.cpp
    CORPUS_DIR "${CMAKE_SOURCE_DIR}/test/corpus")

# errors corpus: errors.lua (_soft=true skips stack-overflow; testC skips).
yueshi_eval_test(yueshi_lua_errors_corpus errors_corpus.cpp
    CORPUS_DIR "${CMAKE_SOURCE_DIR}/test/corpus")

# locals corpus: locals.lua (_soft + T stub + package.path for tracegc).
yueshi_eval_test(yueshi_lua_locals_corpus locals_corpus.cpp
    CORPUS_DIR "${CMAKE_SOURCE_DIR}/test/corpus")

# calls corpus: calls.lua (string.dump section M5-blocked; known-limitation).
yueshi_eval_test(yueshi_lua_calls_corpus calls_corpus.cpp
    CORPUS_DIR "${CMAKE_SOURCE_DIR}/test/corpus")

# db corpus: db.lua (string.dump stripped-code sections M5-blocked).
yueshi_eval_test(yueshi_lua_db_corpus db_corpus.cpp
    CORPUS_DIR "${CMAKE_SOURCE_DIR}/test/corpus")

# constructs corpus: constructs.lua (_soft=true keeps short-circuit level at 3).
# The operator-load stress section (63-97) is slow under sanitizers.
yueshi_eval_test(yueshi_lua_constructs_corpus constructs_corpus.cpp
    CORPUS_DIR "${CMAKE_SOURCE_DIR}/test/corpus"
    TIMEOUT 120)

# literals corpus: literals.lua (escape sequences + lex-error format).
# WARN-gated: the lexerror suite's exact "near" token wording for malformed
# escapes is polish for a later pass.
yueshi_eval_test(yueshi_lua_literals_corpus literals_corpus.cpp
    CORPUS_DIR "${CMAKE_SOURCE_DIR}/test/corpus")

# files corpus: files.lua (_soft=true; binary I/O section M5-blocked, WARN-gated).
yueshi_eval_test(yueshi_lua_files_corpus files_corpus.cpp
    CORPUS_DIR "${CMAKE_SOURCE_DIR}/test/corpus")

# strings corpus (M4.9): the string.rep hang (missing MAXSIZE guard) is now
# fixed; the runner no longer times out on lines 114-124. It remains WARN-gated
# because the heavy string.format combinatorial sections (the for l=12,14 triple
# loop at strings.lua:502, %.99f near 280) are pure perf and still need the M5
# bytecode VM. Generous TIMEOUT so the format sections complete without hitting
# the ctest default under sanitizers.
yueshi_eval_test(yueshi_lua_strings_corpus strings_corpus.cpp
    CORPUS_DIR "${CMAKE_SOURCE_DIR}/test/corpus"
    TIMEOUT 180)

# Pattern engine unit tests: pure-C++ tests over std::string_view.
add_executable(yueshi_lua_pattern_test
    pattern_test.cpp
    ../src/lua/pattern.cpp)
target_link_libraries(yueshi_lua_pattern_test PRIVATE peglib yueshi_test_main)
target_include_directories(yueshi_lua_pattern_test PRIVATE
    ${doctest_include_dir}
    ${CMAKE_SOURCE_DIR}/include)
yueshi_test_enable_sanitizers(yueshi_lua_pattern_test)
add_test(NAME yueshi_lua_pattern_test COMMAND yueshi_lua_pattern_test)
