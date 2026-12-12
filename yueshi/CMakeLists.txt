cmake_minimum_required(VERSION 3.22)
project(yueshi CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# yueshi needs POSIX: coroutines are ucontext swaps (corolib.cpp, heap.cpp),
# io and os use unistd.h and sys/wait.h. There is no Windows port, so this
# directory contributes no targets there instead of failing in the first
# #include.
if(NOT UNIX)
    message(STATUS "yueshi needs POSIX (ucontext.h, unistd.h, sys/wait.h); not built on ${CMAKE_SYSTEM_NAME}")
    return()
endif()

# peglib is the parent project of this directory (the repository root adds it
# with add_subdirectory(yueshi)): the header-only INTERFACE target `peglib`,
# C++20 propagation included, already exists when this file runs.

add_executable(yueshi)
target_link_libraries(yueshi PRIVATE peglib)
target_include_directories(yueshi PUBLIC include)
target_sources(yueshi PRIVATE
    src/yueshi.cpp
    src/lua/state.cpp
    src/lua/evaluator.cpp
    src/lua/compile.cpp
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
    src/lua/parser.cpp
    src/lua/lex.cpp)

add_executable(yueshic)
target_link_libraries(yueshic PRIVATE peglib)
target_include_directories(yueshic PUBLIC include)
target_sources(yueshic PRIVATE
    src/yueshic.cpp
    src/lua/state.cpp
    src/lua/evaluator.cpp
    src/lua/compile.cpp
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
    src/lua/parser.cpp
    src/lua/lex.cpp)

# Sanitizers: no option of its own. The parent project's
# PEGLIB_ENABLE_SANITIZERS adds -fsanitize=address,undefined to every target
# in this directory and below (it runs before add_subdirectory(yueshi)), so
# yueshi's programs and its test translation units are all covered.

# The tests are registered with the ctest of the build: the repository root
# enables testing when peglib is the top-level project, and a project that
# adds this directory has done so itself, or not.
option(YUESHI_BUILD_TESTS "Build unit tests (doctest, bundled with peglib)" ON)
if(YUESHI_BUILD_TESTS)
    add_subdirectory(test)
endif()
