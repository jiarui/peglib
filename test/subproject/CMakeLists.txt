# A project that embeds peglib: it adds the repository with add_subdirectory
# and links one program against peglib::peglib. check.cmake copies this
# directory into a scratch tree, configures that with the generator and the
# compiler of the outer build, and builds the program there.
cmake_minimum_required(VERSION 3.22)
project(peglib_consumer LANGUAGES CXX)

set(PEGLIB_DIR "" CACHE PATH "The peglib repository")
if(NOT PEGLIB_DIR)
    message(FATAL_ERROR "PEGLIB_DIR names the peglib repository")
endif()
add_subdirectory("${PEGLIB_DIR}" peglib)

add_executable(consumer main.cpp)
target_link_libraries(consumer PRIVATE peglib::peglib)
# One place for every generator, where check.cmake runs it from. Left to
# itself, a multi-configuration generator puts the program in a directory
# named after the configuration, and it does the same to a plain output
# directory: written as a generator expression, the directory is taken as is.
set_target_properties(consumer PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}>")
