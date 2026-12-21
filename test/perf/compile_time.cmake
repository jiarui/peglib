# compile_time.cmake: how long peglib's grammars take to compile.
#
#   cmake -DBUILD_DIR=<dir> -P test/perf/compile_time.cmake
#   cmake -DBUILD_DIR=<dir> -DBUILD_TYPE=Debug -DSAMPLES=5 -P test/perf/compile_time.cmake
#
# A grammar is C++: its cost at compile time is part of what a grammar costs,
# so it is measured like parse time (perf/BASELINE.md). BUILD_DIR may be any
# directory; a scratch project is written under it and configured there with
# the machine's default generator, the given build type (Release by default)
# and the strict warning flags of the tests. Each translation unit below is a
# target of its own, built SAMPLES times (3 by default) from scratch, one
# compile at a time; the best wall time of each is reported.
#
#   empty           int main() {} - what the build tool and the compiler cost
#                   by themselves. Reported next to every other line.
#   headers         an empty translation unit that includes <peglib.h>
#   core_headers    the same, with <peglib/core.h>
#   bench           test/perf/bench.cpp: four grammars over char, no actions
#   json            the JSON example test: a DOM through typed actions, a skipper
#   lua             the Lua example test: a Token grammar, and a grammar with
#                   left recursion
#   yueshi_lex      yueshi/src/lua/lex.cpp: yueshi's lexer grammar, 13 rules
#   yueshi_parser_{tree,capture}_{full,single}
#                   yueshi's token grammar, one executor and diagnostic policy
#                   per translation unit
#
# Nothing runs here, so MSVC's small default stack does not matter. The other
# figure to watch on MSVC is C1202 (docs/DESIGN.md 4.5): a limit on how much
# grammar fits in ONE translation unit, not on time.
#
# Every sample is appended to ${BUILD_DIR}/compile_time_samples.txt as it is
# measured, and the table goes there too at the end.

if(NOT DEFINED BUILD_DIR)
    message(FATAL_ERROR "pass -DBUILD_DIR=<dir>: where the scratch project goes")
endif()
if(NOT BUILD_TYPE)
    set(BUILD_TYPE "Release")
endif()
if(NOT SAMPLES)
    set(SAMPLES 3)
endif()

get_filename_component(peglib_root "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
if(NOT EXISTS "${peglib_root}/include/peglib.h")
    message(FATAL_ERROR "run from a checkout: ${peglib_root} holds no include/peglib.h")
endif()

set(scratch "${BUILD_DIR}/peglib-compile-time")
file(REMOVE_RECURSE "${scratch}")
file(MAKE_DIRECTORY "${scratch}")
file(WRITE "${scratch}/empty.cpp" "int main() { return 0; }\n")
file(WRITE "${scratch}/headers.cpp" "#include \"peglib.h\"\nint main() { return 0; }\n")
file(WRITE "${scratch}/core_headers.cpp" "#include \"peglib/core.h\"\nint main() { return 0; }\n")

# The scratch project. Every target is an OBJECT library: a compile and
# nothing else.
file(WRITE "${scratch}/CMakeLists.txt" [=[
cmake_minimum_required(VERSION 3.22)
project(peglib_compile_time CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(root "@PEGlib_ROOT@")

# The flags of peglib's own test targets (test/CMakeLists.txt).
add_library(warnings INTERFACE)
set(peglib_no_warning_directive "-Wno-#warnings")
target_compile_options(warnings INTERFACE
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:
        -Wall -Wextra -Wpedantic -Werror ${peglib_no_warning_directive}>
    $<$<CXX_COMPILER_ID:MSVC>:/W4 /WX /utf-8>)
if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang"
   AND CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL "22")
    target_compile_options(warnings INTERFACE -Wno-c2y-extensions)
endif()

function(tu name)
    add_library(${name} OBJECT ${ARGN})
    target_link_libraries(${name} PRIVATE warnings)
endfunction()

tu(empty empty.cpp)
tu(headers headers.cpp)
target_include_directories(headers PRIVATE ${root}/include)
tu(core_headers core_headers.cpp)
target_include_directories(core_headers PRIVATE ${root}/include)
tu(bench ${root}/test/perf/bench.cpp)
target_include_directories(bench PRIVATE ${root}/include ${root}/test/perf)
foreach(example json lua)
    tu(${example} ${root}/test/${example}_test.cpp)
    target_include_directories(${example} PRIVATE ${root}/include ${root}/test)
    target_include_directories(${example} SYSTEM PRIVATE ${root}/third_party)
    target_compile_definitions(${example} PRIVATE
        PEGLIB_TEST_DATA_DIR="${root}/test" PEGLIB_PROJECT_ROOT="${root}")
endforeach()
tu(yueshi_lex ${root}/yueshi/src/lua/lex.cpp)
target_include_directories(yueshi_lex PRIVATE ${root}/include ${root}/yueshi/include)
foreach(part IN ITEMS tree_full tree_single capture_full capture_single)
    tu(yueshi_parser_${part} ${root}/yueshi/src/lua/parser_${part}.cpp)
    target_include_directories(yueshi_parser_${part} PRIVATE ${root}/include ${root}/yueshi/include)
endforeach()

message(STATUS "compile_time: ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}, "
               "${CMAKE_GENERATOR}, ${CMAKE_BUILD_TYPE}")
]=])
file(READ "${scratch}/CMakeLists.txt" scratch_lists)
string(REPLACE "@PEGlib_ROOT@" "${peglib_root}" scratch_lists "${scratch_lists}")
file(WRITE "${scratch}/CMakeLists.txt" "${scratch_lists}")

# TARGETS=<subset> is for trying the script itself.
if(NOT TARGETS)
    set(targets empty headers core_headers bench json lua yueshi_lex
        yueshi_parser_tree_full yueshi_parser_tree_single
        yueshi_parser_capture_full yueshi_parser_capture_single)
else()
    set(targets empty ${TARGETS})
endif()
set(records "${BUILD_DIR}/compile_time_samples.txt")
file(WRITE "${records}" "compiler: pending\nsamples: ${SAMPLES}\n")

# Wall time of building one target, in seconds.
function(time_target dir target out)
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E time "${CMAKE_COMMAND}" --build "${dir}" --config "${BUILD_TYPE}" --target ${target}
        RESULT_VARIABLE rc OUTPUT_VARIABLE out_var ERROR_VARIABLE err_var)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "building ${target} failed:\n${out_var}${err_var}")
    endif()
    # `cmake -E time` prints "Elapsed time (seconds): 1.23" when it is done.
    if("${out_var}${err_var}" MATCHES "Elapsed time \\(seconds\\): ([0-9.e+-]+)")
        set(${out} "${CMAKE_MATCH_1}" PARENT_SCOPE)
    else()
        message(FATAL_ERROR "no elapsed time in:\n${out_var}${err_var}")
    endif()
endfunction()

# Seconds as `cmake -E time` prints them ("1", "0.707245"): whole milliseconds.
# (math() has no float arithmetic to speak of.)
function(milliseconds out s)
    set(frac 0)
    if(s MATCHES "^([0-9]+)\\.([0-9]*)$")
        string(SUBSTRING "${CMAKE_MATCH_2}000" 0 3 frac)
        set(whole "${CMAKE_MATCH_1}")
    elseif(s MATCHES "^([0-9]+)$")
        set(whole "${CMAKE_MATCH_1}")
    else()
        message(FATAL_ERROR "not a number of seconds: ${s}")
    endif()
    math(EXPR m "${whole} * 1000 + ${frac}")
    set(${out} "${m}" PARENT_SCOPE)
endfunction()

foreach(i RANGE 1 ${SAMPLES})
    set(dir "${scratch}/build-${i}")
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -S "${scratch}" -B "${dir}" "-DCMAKE_BUILD_TYPE=${BUILD_TYPE}"
        RESULT_VARIABLE rc OUTPUT_VARIABLE cfg_out ERROR_VARIABLE cfg_err)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "configure failed:\n${cfg_out}${cfg_err}")
    endif()
    if(i EQUAL 1)
        # The scratch project reports its compiler while it is configured.
        if("${cfg_out}${cfg_err}" MATCHES "compile_time: ([^\n\r]+)")
            set(compiler "${CMAKE_MATCH_1}")
        else()
            set(compiler "unknown compiler")
        endif()
    endif()
    message(STATUS "sample ${i}/${SAMPLES}")
    set(line "sample ${i}")
    foreach(target IN LISTS targets)
        time_target("${dir}" "${target}" seconds)
        milliseconds(ms "${seconds}")
        list(APPEND ms_${target} "${ms}")
        string(APPEND line "  ${target} ${ms}")
    endforeach()
    # Written as it is measured: a failure in the table below keeps the data.
    file(APPEND "${records}" "${line}\n")
endforeach()

# The smallest of a list of integers.
function(best var)
    set(min "")
    foreach(t ${ARGN})
        if(min STREQUAL "" OR t LESS min)
            set(min "${t}")
        endif()
    endforeach()
    set(${var} "${min}" PARENT_SCOPE)
endfunction()

# Right-aligned in a field (string(SUBSTRING) takes no negative index).
function(pad out text width)
    set(s "${text}")
    string(LENGTH "${s}" len)
    while(len LESS width)
        string(PREPEND s " ")
        math(EXPR len "${len} + 1")
    endwhile()
    set(${out} "${s}" PARENT_SCOPE)
endfunction()

best(empty_ms ${ms_empty})
file(APPEND "${records}" "compiler: ${compiler}\n")
if(SAMPLES EQUAL 1)
    set(title "compile time, the one cold compile (${compiler})")
else()
    set(title "compile time, best of ${SAMPLES} cold compiles (${compiler})")
endif()
set(report "")
set(lines
    "${title}"
    "  the build tool alone: ${empty_ms} ms, subtracted below"
    ""
    "  translation unit        compile   without the build tool")
foreach(target IN LISTS targets)
    best(m ${ms_${target}})
    math(EXPR clean "${m} - ${empty_ms}")
    string(SUBSTRING "${target}                  " 0 16 name)
    pad(m_out "${m} ms" 10)
    pad(clean_out "${clean} ms" 12)
    list(APPEND lines "  ${name} ${m_out}  ${clean_out}")
endforeach()
list(APPEND lines "" "records of these numbers: perf/BASELINE.md")
foreach(line IN LISTS lines)
    message(STATUS "${line}")
    string(APPEND report "${line}\n")
endforeach()
file(APPEND "${records}" "\n${report}")
