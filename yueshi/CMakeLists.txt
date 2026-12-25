cmake_minimum_required(VERSION 3.22)
project(yueshi CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# peglib is the parent project of this directory (the repository root adds it
# with add_subdirectory(yueshi)): the header-only INTERFACE target `peglib`,
# C++20 propagation included, already exists when this file runs.

# Frontend translation units (lexer, parser, compile_source) shared by the
# runtime and yueshi tests. Lives under yueshi ownership so it is only built
# when PEGLIB_BUILD_YUESHI=ON and always carries its own warning/charset flags
# via peglib_test_warnings (independent of PEGLIB_BUILD_TESTS).
add_library(yueshi_frontend OBJECT
    src/lua/compile.cpp
    src/lua/compile_single.cpp
    src/lua/lex.cpp
    src/lua/parser.cpp)
target_link_libraries(yueshi_frontend PUBLIC peglib PRIVATE peglib_test_warnings)
target_include_directories(yueshi_frontend PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)

# Runtime translation units shared by yueshi, yueshic and every evaluator
# test, compiled once per build tree into OBJECT libraries. state.cpp is kept
# separate because a few evaluator unit tests intentionally run WITHOUT_STATE.
set(yueshi_runtime_sources
    src/lua/evaluator.cpp
    src/lua/goto_check.cpp
    src/lua/strlib.cpp
    src/lua/tablib.cpp
    src/lua/mathlib.cpp
    src/lua/iolib.cpp
    src/lua/oslib.cpp
    src/lua/utf8lib.cpp
    src/lua/packagelib.cpp
    src/lua/dblib.cpp
    src/lua/corolib.cpp
    src/lua/free_vars.cpp
    src/lua/pattern.cpp
    src/lua/numops.cpp
    src/lua/heap.cpp
    src/lua/prototype.cpp
    src/lua/vm.cpp
    src/lua/bytecode_compiler.cpp
    src/lua/bytecode_expr.cpp
    src/lua/bytecode_stmt.cpp
    src/lua/bytecode_entry.cpp
    src/lua/platform.cpp
    src/lua/fiber_backend.cpp)

add_library(yueshi_runtime_base OBJECT ${yueshi_runtime_sources})
add_library(yueshi_state OBJECT src/lua/state.cpp)

# OBJECT library object files only propagate to targets that link them
# directly (transitive OBJECT links pass usage requirements, not objects), so
# every executable below names yueshi_frontend explicitly.
foreach(runtime_target IN ITEMS yueshi_runtime_base yueshi_state)
    target_include_directories(${runtime_target} PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(${runtime_target} PRIVATE peglib yueshi_frontend)
    target_compile_options(${runtime_target} PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/utf-8 /bigobj>)
endforeach()

add_executable(yueshi src/yueshi.cpp)
target_link_libraries(yueshi PRIVATE
    peglib yueshi_frontend yueshi_runtime_base yueshi_state)
target_compile_options(yueshi PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/utf-8 /bigobj>)

add_executable(yueshic src/yueshic.cpp)
target_link_libraries(yueshic PRIVATE
    peglib yueshi_frontend yueshi_runtime_base yueshi_state)
target_compile_options(yueshic PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/utf-8 /bigobj>)

if(MSVC)
    target_link_options(yueshi PRIVATE /STACK:8388608)
    target_link_options(yueshic PRIVATE /STACK:8388608)
endif()

# Sanitizers: no option of its own. The parent project's
# PEGLIB_ENABLE_SANITIZERS adds -fsanitize=address,undefined to every target
# in this directory and below (it runs before add_subdirectory(yueshi)), so
# yueshi's programs and its test translation units are all covered.

# YUESHI_BUILD_TESTS is defined by the parent (default ${PEGLIB_BUILD_TESTS}).
# This file is only added when PEGLIB_BUILD_YUESHI is ON.
if(YUESHI_BUILD_TESTS)
    add_subdirectory(test)
endif()
