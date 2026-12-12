# peglib as a subproject, the way a project embeds it: a consumer adds this
# repository with add_subdirectory and links one program against
# peglib::peglib (the consumer is CMakeLists.txt next to this script).
#
#   cmake -DPEGLIB_DIR=<this repository> -DBINARY_DIR=<scratch dir>
#         -DGENERATOR=<generator> [-DGENERATOR_PLATFORM=<platform>]
#         [-DCXX_COMPILER=<compiler>] [-DCONFIG=<configuration>]
#         [-DBUILD_TYPE=<build type>] -DEXE_SUFFIX=<suffix> -P check.cmake
#
# Four things are wanted. The consumer's configure step does not warn.
# PEGLIB_BUILD_TESTS and PEGLIB_BUILD_YUESHI are off unless the consumer sets
# them. The program builds from peglib::peglib. And it runs: a parse through
# the headers, with nothing of this repository's tests linked. CONFIG is the
# configuration a multi-configuration generator builds; BUILD_TYPE is what a
# single-configuration one is told to build, since the other kind warns
# about a CMAKE_BUILD_TYPE it is handed.
foreach(_var IN ITEMS PEGLIB_DIR BINARY_DIR GENERATOR EXE_SUFFIX)
    if(NOT DEFINED ${_var})
        message(FATAL_ERROR "pass -D${_var}=<...>")
    endif()
endforeach()

set(_src "${BINARY_DIR}/consumer")
set(_build "${BINARY_DIR}/consumer-build")
file(REMOVE_RECURSE "${_src}" "${_build}")
file(MAKE_DIRECTORY "${_src}")
file(COPY "${CMAKE_CURRENT_LIST_DIR}/CMakeLists.txt"
          "${CMAKE_CURRENT_LIST_DIR}/main.cpp"
     DESTINATION "${_src}")

set(_args -S "${_src}" -B "${_build}" -G "${GENERATOR}"
    "-DPEGLIB_DIR:PATH=${PEGLIB_DIR}")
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
    message(FATAL_ERROR "the consumer's configure step failed:\n${_log}")
endif()
if(_log MATCHES "CMake Warning")
    message(FATAL_ERROR "the consumer's configure step warned:\n${_log}")
endif()

foreach(_option IN ITEMS PEGLIB_BUILD_TESTS PEGLIB_BUILD_YUESHI)
    file(STRINGS "${_build}/CMakeCache.txt" _line REGEX "^${_option}:BOOL=")
    if(NOT _line STREQUAL "${_option}:BOOL=OFF")
        message(FATAL_ERROR
            "${_option} is not OFF in a project that adds peglib and sets nothing: "
            "'${_line}' in CMakeCache.txt")
    endif()
endforeach()

set(_args --build "${_build}" --target consumer)
if(CONFIG)
    list(APPEND _args --config "${CONFIG}")
endif()
execute_process(COMMAND "${CMAKE_COMMAND}" ${_args}
    RESULT_VARIABLE _result OUTPUT_VARIABLE _out ERROR_VARIABLE _err)
if(NOT _result EQUAL 0)
    message(FATAL_ERROR "the consumer's program did not build:\n${_out}${_err}")
endif()

execute_process(COMMAND "${_build}/consumer${EXE_SUFFIX}"
    RESULT_VARIABLE _result OUTPUT_VARIABLE _out ERROR_VARIABLE _err)
if(NOT _result EQUAL 0)
    message(FATAL_ERROR "the consumer's program failed (${_result}):\n${_out}${_err}")
endif()
if(NOT _out MATCHES "consumer: ok")
    message(FATAL_ERROR "the consumer's program ran, but did not say it parsed:\n${_out}")
endif()
