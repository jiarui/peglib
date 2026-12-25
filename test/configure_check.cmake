# The repository configured as the top-level project, with the generator and
# the compiler of the outer build, into a scratch tree: the configure step
# must succeed and must not warn.
#
#   cmake -DPEGLIB_DIR=<this repository> -DBINARY_DIR=<scratch dir>
#         -DGENERATOR=<generator> [-DGENERATOR_PLATFORM=<platform>]
#         [-DCXX_COMPILER=<compiler>] [-DBUILD_TYPE=<build type>]
#         -P configure_check.cmake
#
# A warning here is one CMake addresses to the author of the build files (it
# says so, and prints the line). CMake shows those only while this repository
# is the top-level project: a project that adds it from elsewhere is not told.
# So this is the place where a malformed generator expression, under whichever
# compiler the outer build uses, comes out. PEGLIB_BUILD_BENCHMARKS=ON is passed
# to verify that the reserved R4 placeholder configures cleanly. BUILD_TYPE is
# given by a single-configuration build only: a multi-configuration generator
# warns about a CMAKE_BUILD_TYPE it is handed.
foreach(_var IN ITEMS PEGLIB_DIR BINARY_DIR GENERATOR)
    if(NOT DEFINED ${_var})
        message(FATAL_ERROR "pass -D${_var}=<...>")
    endif()
endforeach()

set(_build "${BINARY_DIR}/configure-check")
file(REMOVE_RECURSE "${_build}")
set(_args -S "${PEGLIB_DIR}" -B "${_build}" -G "${GENERATOR}"
    -DPEGLIB_BUILD_BENCHMARKS=ON)
if(GENERATOR_PLATFORM)
    list(APPEND _args -A "${GENERATOR_PLATFORM}")
endif()
if(CXX_COMPILER)
    list(APPEND _args "-DCMAKE_CXX_COMPILER:FILEPATH=${CXX_COMPILER}")
endif()
if(BUILD_TYPE)
    list(APPEND _args "-DCMAKE_BUILD_TYPE=${BUILD_TYPE}")
endif()

execute_process(COMMAND "${CMAKE_COMMAND}" ${_args}
    RESULT_VARIABLE _result OUTPUT_VARIABLE _out ERROR_VARIABLE _err)
set(_log "${_out}${_err}")
if(NOT _result EQUAL 0)
    message(FATAL_ERROR "the configure step failed:\n${_log}")
endif()
if(_log MATCHES "CMake Warning")
    message(FATAL_ERROR "the configure step warned:\n${_log}")
endif()
