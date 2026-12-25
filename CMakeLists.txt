cmake_minimum_required(VERSION 3.22)

project(peglib
    VERSION 0.1.0
    DESCRIPTION "Header-only Parsing Expression Grammar (PEG) library in C++20"
    LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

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
option(PEGLIB_BUILD_LUA_EXAMPLES "Build Lua grammar example tests (part of peglib tests)" ${peglib_own_default})
# Benchmarks were removed in R3; R4 rebuilds benchmarks on the new API. The
# vendored third_party/lua-5.4.8 source is kept for R4's official reference.
option(PEGLIB_BUILD_BENCHMARKS "Build the performance harnesses (reserved for R4; currently empty)" OFF)
option(PEGLIB_COVERAGE "Enable coverage instrumentation (GCC/Clang)" OFF)
option(PEGLIB_ENABLE_CLANG_TIDY "Run clang-tidy during build of peglib_tidy_check (GCC/Clang)" OFF)
option(PEGLIB_ENABLE_SANITIZERS "Enable ASan/UBSan (GCC/Clang)" OFF)
option(PEGLIB_BUILD_YUESHI "Build yueshi, the Lua 5.4 frontend and runtime living in this repository" ${peglib_own_default})
# Defaults to PEGLIB_BUILD_TESTS so PEGLIB_BUILD_TESTS=OFF disables all tests by
# default. Only used when PEGLIB_BUILD_YUESHI is also ON.
option(YUESHI_BUILD_TESTS "Build yueshi unit tests (used when PEGLIB_BUILD_YUESHI is ON)" ${PEGLIB_BUILD_TESTS})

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

# ---------------------------------------------------------------------------
# Strict warning flags for repository-owned test targets (defined here, not in
# test/, so yueshi targets can use them when PEGLIB_BUILD_TESTS=OFF too). Never
# linked into the public peglib INTERFACE target: consumers decide their flags.
# MSVC gets /W4 /WX /utf-8 /bigobj (utf-8 keeps UTF-8 literals identical across
# machine code pages; bigobj is needed by large grammar test TUs); GCC/Clang get
# -Wall -Wextra -Wpedantic -Werror and -Wno-#warnings (libstdc++ 16's <ciso646>
# emits a #warning that -Werror would escalate; GCC ignores unknown -Wno-* and
# clang recognizes -W#warnings, so this is safe unconditionally). Clang 22+
# additionally gets -Wno-c2y-extensions for doctest's __COUNTER__ macro, which
# is version-gated because older Clang rejects that flag under -Werror.
# ---------------------------------------------------------------------------
add_library(peglib_test_warnings INTERFACE)
set(peglib_no_warning_directive "-Wno-#warnings")
target_compile_options(peglib_test_warnings INTERFACE
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:
        -Wall -Wextra -Wpedantic -Werror ${peglib_no_warning_directive}>
    $<$<CXX_COMPILER_ID:MSVC>:/W4 /WX /utf-8 /bigobj>)
if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang"
   AND CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL "22")
    target_compile_options(peglib_test_warnings INTERFACE -Wno-c2y-extensions)
endif()

if(PEGLIB_ENABLE_CLANG_TIDY)
    if(NOT CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        message(FATAL_ERROR
            "PEGLIB_ENABLE_CLANG_TIDY is supported only with GCC/Clang compilers "
            "(CMake passes -std:c++20 and /RTC1 to clang-tidy in MSVC cl mode); "
            "use a Clang toolchain or run tidy in CI")
    endif()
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
        set(peglib_clang_tidy
            "${CLANG_TIDY_EXE};--quiet;--extra-arg=-Wno-#warnings")

        # Not a test and not part of ALL: build explicitly with
        # `cmake --build <dir> --target peglib_tidy_check` (CI does this).
        add_executable(peglib_tidy_check EXCLUDE_FROM_ALL
            "${CMAKE_CURRENT_SOURCE_DIR}/test/tidy_check.cpp")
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
# ctest collects the tests of a build from its top level. Enable testing only
# when peglib is the top-level project and at least one test suite is enabled.
# YUESHI_BUILD_TESTS only adds tests when PEGLIB_BUILD_YUESHI adds yueshi/.
if(PROJECT_IS_TOP_LEVEL
   AND (PEGLIB_BUILD_TESTS OR (PEGLIB_BUILD_YUESHI AND YUESHI_BUILD_TESTS)))
    enable_testing()
endif()

if(PEGLIB_BUILD_TESTS)
    add_subdirectory(test)
endif()

# ---------------------------------------------------------------------------
# yueshi: the Lua 5.4 frontend and runtime living in this repository. Added
# after the sanitizer/coverage blocks so those directory-wide options reach
# its targets. Builds no targets unless PEGLIB_BUILD_YUESHI is ON.
# ---------------------------------------------------------------------------
if(PEGLIB_BUILD_YUESHI)
    add_subdirectory(yueshi)
endif()
