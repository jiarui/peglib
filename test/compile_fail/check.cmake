# Builds one "must not compile" target and checks that it failed for the
# reason its source names (the `// expect:` line of compile_fail/<case>.cpp).
#
#   cmake -DTARGET=<target> -DEXPECT=<text> -DBINARY_DIR=<dir>
#         [-DCONFIG=<configuration>] -P check.cmake
#
# A case that compiles is a lost check; a case that fails for another reason
# (a typo, a missing include) would pass for nothing, so the diagnostic is
# required in the compiler's output.
set(_args --build "${BINARY_DIR}" --target "${TARGET}")
if(CONFIG)
    list(APPEND _args --config "${CONFIG}")
endif()
execute_process(COMMAND "${CMAKE_COMMAND}" ${_args}
    RESULT_VARIABLE _result OUTPUT_VARIABLE _out ERROR_VARIABLE _err)
set(_log "${_out}${_err}")

if(_result EQUAL 0)
    message(FATAL_ERROR "${TARGET} compiled; it must not.\n\nBuild output:\n${_log}")
endif()

string(FIND "${_log}" "${EXPECT}" _pos)
if(_pos EQUAL -1)
    message(FATAL_ERROR
        "${TARGET} did not compile, but not the way it must: the build output does not "
        "contain\n  ${EXPECT}\n\nBuild output:\n${_log}")
endif()
