cmake_minimum_required(VERSION 3.22)

project(peglib
    VERSION 0.1.0
    DESCRIPTION "Header-only Parsing Expression Grammar (PEG) library in C++20"
    LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(CMAKE_EXPORT_COMPILE_COMMANDS)
    # Available for clangd / IDE integration.
endif()

# ---------------------------------------------------------------------------
# Library target (header-only / INTERFACE)
# ---------------------------------------------------------------------------
add_library(peglib INTERFACE)
target_include_directories(peglib INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)

target_compile_features(peglib INTERFACE cxx_std_20)

# The name a project that adds this directory links: peglib::peglib. It is
# the same target as peglib, under a name that cannot collide with a target
# of its own.
add_library(peglib::peglib ALIAS peglib)

# Nothing is defined for MSVC here. The headers are clean under /W4 /WX by
# themselves, also for a consumer that copies include/ (the one call MSVC
# reports, std::fopen, is scoped in file_source.h); _CRT_SECURE_NO_WARNINGS on
# this target would reach the consumer's own translation units.

# ---------------------------------------------------------------------------
# Options
# ---------------------------------------------------------------------------
# The tests and yueshi are this repository's own build. A project that adds
# the directory with add_subdirectory or FetchContent gets the library alone
# unless it asks for them.
set(peglib_own_default ON)
if(NOT PROJECT_IS_TOP_LEVEL)
    set(peglib_own_default OFF)
endif()

option(PEGLIB_BUILD_TESTS "Build peglib unit tests" ${peglib_own_default})
option(PEGLIB_BUILD_LUA_EXAMPLES "Build Lua lexer/parser examples (requires doctest only)" ON)
option(PEGLIB_BUILD_BENCHMARKS "Build the performance harnesses (not tests; OFF by default)" OFF)
option(PEGLIB_COVERAGE "Enable coverage instrumentation (GCC/Clang)" OFF)
option(PEGLIB_ENABLE_CLANG_TIDY "Run clang-tidy during build" OFF)
option(PEGLIB_ENABLE_SANITIZERS "Enable ASan/UBSan (GCC/Clang)" OFF)
option(PEGLIB_BUILD_YUESHI "Build yueshi, the Lua 5.4 frontend living in this repository (needs POSIX)" ${peglib_own_default})

if(PEGLIB_ENABLE_SANITIZERS)
    if(NOT CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        message(FATAL_ERROR "Sanitizers only supported on GCC/Clang")
    endif()
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined)
endif()

if(PEGLIB_COVERAGE)
    if(NOT CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        message(FATAL_ERROR "Coverage only supported on GCC/Clang")
    endif()
    add_compile_options(--coverage -O0 -g)
    add_link_options(--coverage)
endif()

if(PEGLIB_ENABLE_CLANG_TIDY)
    # The first clang-tidy on the PATH, or the binary CLANG_TIDY_EXE names
    # (find_program keeps a value it is given). CI names it: its image has an
    # older clang-tidy under the plain name.
    find_program(CLANG_TIDY_EXE NAMES clang-tidy)
    if(CLANG_TIDY_EXE)
        # clang-tidy is scoped to a single TU that includes the umbrella
        # header (peglib.h), which pulls in every library header. This avoids
        # running tidy on test code, where doctest's macros produce
        # false-positives (bugprone-unchecked-optional-access can't model
        # REQUIRE) and version-specific noise (__COUNTER__ flagged as a C2y
        # extension on clang 22+). The library headers are the public API —
        # that's where tidy catches real bugs.
        #
        # -Wno-#warnings suppresses a #warning from GCC 16's <ciso646> header
        # (removed in C++20) that would abort tidy on bleeding-edge libstdc++.
        # It's harmless on CI's clang-22. No -Wno-c2y-extensions is needed
        # because the tidy TU doesn't include doctest.
        set(peglib_clang_tidy
            "${CLANG_TIDY_EXE};--quiet;--extra-arg=-Wno-#warnings")

        # Not a test — it has no test assertions, it exists solely so tidy
        # has a TU to analyze. Don't register it with ctest.
        add_executable(peglib_tidy_check "${CMAKE_CURRENT_SOURCE_DIR}/test/tidy_check.cpp")
        target_link_libraries(peglib_tidy_check PRIVATE peglib)
        set_target_properties(peglib_tidy_check PROPERTIES
            CXX_CLANG_TIDY "${peglib_clang_tidy}")
    else()
        message(WARNING "clang-tidy not found")
    endif()
endif()

# ---------------------------------------------------------------------------
# Testing
# ---------------------------------------------------------------------------
# ctest collects the tests of a build from its top level. This is the top
# level here; in a project that adds this directory, enabling testing is
# that project's call, made before add_subdirectory.
if(PEGLIB_BUILD_TESTS OR PEGLIB_BUILD_YUESHI)
    if(PROJECT_IS_TOP_LEVEL)
        enable_testing()
    endif()
endif()

# Compile the ordinary Lua frontend once for every consumer. Benchmark targets
# keep their own objects because their optimization and instrumentation differ.
if(PEGLIB_BUILD_TESTS OR (PEGLIB_BUILD_YUESHI AND UNIX))
    set(peglib_yueshi_frontend_sources
        "${PROJECT_SOURCE_DIR}/yueshi/src/lua/compile.cpp"
        "${PROJECT_SOURCE_DIR}/yueshi/src/lua/compile_single.cpp"
        "${PROJECT_SOURCE_DIR}/yueshi/src/lua/lex.cpp"
        "${PROJECT_SOURCE_DIR}/yueshi/src/lua/parser.cpp"
        "${PROJECT_SOURCE_DIR}/yueshi/src/lua/parser_tree_full.cpp"
        "${PROJECT_SOURCE_DIR}/yueshi/src/lua/parser_tree_single.cpp"
        "${PROJECT_SOURCE_DIR}/yueshi/src/lua/parser_capture_full.cpp"
        "${PROJECT_SOURCE_DIR}/yueshi/src/lua/parser_capture_single.cpp")
    add_library(peglib_yueshi_frontend OBJECT ${peglib_yueshi_frontend_sources})
    target_link_libraries(peglib_yueshi_frontend PUBLIC peglib)
    target_include_directories(peglib_yueshi_frontend PUBLIC yueshi/include)
endif()

if(PEGLIB_BUILD_TESTS)
    add_subdirectory(test)
endif()

# ---------------------------------------------------------------------------
# yueshi: the Lua 5.4 frontend built on peglib, living in this repository.
# Added after the sanitizer/coverage blocks so those directory-wide options
# reach its targets. A project that adds this directory gets it only by
# asking: PEGLIB_BUILD_YUESHI is off unless that project sets it.
# ---------------------------------------------------------------------------
if(PEGLIB_BUILD_YUESHI)
    add_subdirectory(yueshi)
endif()
