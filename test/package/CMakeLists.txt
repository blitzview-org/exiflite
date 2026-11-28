# A program using an unpacked download zip (tools/package.sh): test_api.c
# built twice, against the static library through find_package and against
# the shared library, and both run as tests.
#
#   cmake -S test/package -B BUILD -DEXIFLITE_PACKAGE_DIR=<the zip's folder>

cmake_minimum_required(VERSION 3.16)
project(exiflite_package_test LANGUAGES C)

if(NOT EXIFLITE_PACKAGE_DIR)
    message(FATAL_ERROR "EXIFLITE_PACKAGE_DIR: the folder of an unpacked exiflite zip")
endif()

set(TEST_API "${CMAKE_CURRENT_SOURCE_DIR}/../test_api.c")
enable_testing()

# static: find_package (lib/cmake/exiflite), which defines EXIFLITE_STATIC
find_package(exiflite REQUIRED CONFIG PATHS "${EXIFLITE_PACKAGE_DIR}" NO_DEFAULT_PATH)
add_executable(test_static "${TEST_API}")
target_link_libraries(test_static PRIVATE exiflite::exiflite)
add_test(NAME static COMMAND test_static)

# shared: the library file itself
add_library(exiflite_shared SHARED IMPORTED)
if(WIN32)
    set_target_properties(exiflite_shared PROPERTIES
        IMPORTED_LOCATION "${EXIFLITE_PACKAGE_DIR}/bin/exiflite.dll"
        IMPORTED_IMPLIB   "${EXIFLITE_PACKAGE_DIR}/lib/exiflite_dll.lib")
elseif(APPLE)
    # the install name carries the soname version (CMakeLists.txt), read
    # from the staged header
    file(STRINGS "${EXIFLITE_PACKAGE_DIR}/include/exiflite.h" _version_lines
         REGEX "^#define EXIFLITE_VERSION_(MAJOR|MINOR) +[0-9]+$")
    string(REGEX REPLACE ".*EXIFLITE_VERSION_MAJOR +([0-9]+).*" "\\1" _major "${_version_lines}")
    string(REGEX REPLACE ".*EXIFLITE_VERSION_MINOR +([0-9]+).*" "\\1" _minor "${_version_lines}")
    if(_major EQUAL 0)
        set(_soversion "0.${_minor}")
    else()
        set(_soversion "${_major}")
    endif()
    set_target_properties(exiflite_shared PROPERTIES
        IMPORTED_LOCATION "${EXIFLITE_PACKAGE_DIR}/lib/libexiflite.dylib"
        IMPORTED_SONAME   "@rpath/libexiflite.${_soversion}.dylib")
else()
    set_target_properties(exiflite_shared PROPERTIES
        IMPORTED_LOCATION "${EXIFLITE_PACKAGE_DIR}/lib/libexiflite.so")
endif()
set_target_properties(exiflite_shared PROPERTIES
    INTERFACE_INCLUDE_DIRECTORIES "${EXIFLITE_PACKAGE_DIR}/include")
add_executable(test_shared "${TEST_API}")
target_link_libraries(test_shared PRIVATE exiflite_shared)
if(APPLE)
    set_target_properties(test_shared PROPERTIES BUILD_RPATH "${EXIFLITE_PACKAGE_DIR}/lib")
endif()
add_test(NAME shared COMMAND test_shared)
if(WIN32)
    # the DLL is found on PATH
    set_tests_properties(shared PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${EXIFLITE_PACKAGE_DIR}/bin")
endif()
