cmake_minimum_required(VERSION 3.16)

# The version is defined in one place, the public header (see the
# comment at EXIFLITE_VERSION_MAJOR there).
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/src/exiflite.h" _exiflite_version_lines
     REGEX "^#define EXIFLITE_VERSION_(MAJOR|MINOR|PATCH) +[0-9]+$")
foreach(_part MAJOR MINOR PATCH)
    string(REGEX REPLACE ".*#define EXIFLITE_VERSION_${_part} +([0-9]+).*" "\\1"
           _exiflite_version_${_part} "${_exiflite_version_lines}")
endforeach()

project(exiflite
    VERSION ${_exiflite_version_MAJOR}.${_exiflite_version_MINOR}.${_exiflite_version_PATCH}
    LANGUAGES C)

# The soname: the part of the version that changes with an incompatible
# change, MAJOR, and while MAJOR is 0, 0.MINOR.
if(PROJECT_VERSION_MAJOR EQUAL 0)
    set(EXIFLITE_SOVERSION "0.${PROJECT_VERSION_MINOR}")
else()
    set(EXIFLITE_SOVERSION "${PROJECT_VERSION_MAJOR}")
endif()

include(GNUInstallDirs)

if(CMAKE_SOURCE_DIR STREQUAL PROJECT_SOURCE_DIR)
    set(EXIFLITE_TOP_LEVEL ON)
else()
    set(EXIFLITE_TOP_LEVEL OFF)
endif()

option(EXIFLITE_BUILD_TESTS  "Build the unit tests"                              ${EXIFLITE_TOP_LEVEL})
option(EXIFLITE_BUILD_CLI    "Build the exiflite command-line tool"              ${EXIFLITE_TOP_LEVEL})
option(EXIFLITE_BUILD_EXAMPLES "Build the examples (ffmpeg_xmp only where FFmpeg's libavformat is found)" ${EXIFLITE_TOP_LEVEL})
option(EXIFLITE_INSTALL      "Install the library, header and package files"     ${EXIFLITE_TOP_LEVEL})
option(EXIFLITE_SANITIZE     "Build with AddressSanitizer and UBSan (GCC/Clang)" OFF)

if(NOT DEFINED CMAKE_C_STANDARD)
    set(CMAKE_C_STANDARD 99)
    set(CMAKE_C_STANDARD_REQUIRED ON)
endif()

# Build identity: a git describe of the source tree (version tags v*),
# "Unknown" without git. The last version tag must not be newer than the
# header's version, and a tagged commit must carry exactly the tag's
# version (CONTRIBUTING.md, "Versions").
set(EXIFLITE_VERSION_STRING "Unknown")
find_package(Git QUIET)
if(GIT_FOUND AND EXISTS "${PROJECT_SOURCE_DIR}/.git")
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" describe --tags --always --long --dirty --match "v*"
        WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
        OUTPUT_VARIABLE _exiflite_describe
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET)
    if(_exiflite_describe)
        set(EXIFLITE_VERSION_STRING "${_exiflite_describe}")
    endif()
    if(_exiflite_describe MATCHES "^v([0-9]+\\.[0-9]+\\.[0-9]+)-([0-9]+)-g")
        set(_exiflite_tag "${CMAKE_MATCH_1}")
        set(_exiflite_distance "${CMAKE_MATCH_2}")
        if(_exiflite_tag VERSION_GREATER PROJECT_VERSION OR
           (_exiflite_distance EQUAL 0 AND NOT _exiflite_tag VERSION_EQUAL PROJECT_VERSION))
            message(WARNING "version tag v${_exiflite_tag} does not match the version "
                            "${PROJECT_VERSION} in src/exiflite.h")
        endif()
    endif()
endif()

set(EXIFLITE_INCLUDE_DIR "${PROJECT_SOURCE_DIR}/src")
set(EXIFLITE_SOURCES
    src/core.c
    src/file.c
    src/hdrp.c
    src/iptc.c
    src/jpeg.c
    src/num.c
    src/qt.c
    src/tiff.c
    src/xmp.c)

# zlib inflates Google's HDR+ maker notes (hdrp.c), as IO::Uncompress::Gunzip
# does for ExifTool. A user of the static library links it too: CMake's
# find_package(exiflite) finds it (find_dependency), pkg-config --static
# adds it (Libs.private).
# (on Windows zlib's own static build, as vcpkg installs it, names the
# library zs.lib, which FindZLIB looks for only with ZLIB_USE_STATIC_LIBS;
# its list still ends in zlib, so an import library is found as well)
if(WIN32 AND NOT DEFINED ZLIB_USE_STATIC_LIBS)
    set(ZLIB_USE_STATIC_LIBS ON)
endif()
find_package(ZLIB REQUIRED)

add_library(exiflite ${EXIFLITE_SOURCES})
add_library(exiflite::exiflite ALIAS exiflite)
target_link_libraries(exiflite PRIVATE ZLIB::ZLIB)
target_include_directories(exiflite PUBLIC
    $<BUILD_INTERFACE:${EXIFLITE_INCLUDE_DIR}>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
target_compile_definitions(exiflite PRIVATE
    EXIFLITE_VERSION_STRING="${EXIFLITE_VERSION_STRING}")
if(BUILD_SHARED_LIBS)
    target_compile_definitions(exiflite PRIVATE EXIFLITE_BUILD_DLL)
else()
    target_compile_definitions(exiflite PUBLIC EXIFLITE_STATIC)
endif()
set_target_properties(exiflite PROPERTIES
    C_VISIBILITY_PRESET hidden
    POSITION_INDEPENDENT_CODE ON
    VERSION ${PROJECT_VERSION}
    SOVERSION ${EXIFLITE_SOVERSION})

if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    set(EXIFLITE_WARNINGS -Wall -Wextra -Wshadow -Wstrict-prototypes)
elseif(MSVC)
    set(EXIFLITE_WARNINGS /W4)
endif()
target_compile_options(exiflite PRIVATE ${EXIFLITE_WARNINGS})

if(EXIFLITE_SANITIZE AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    set(EXIFLITE_SAN -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all)
    target_compile_options(exiflite PUBLIC ${EXIFLITE_SAN})
    target_link_options(exiflite PUBLIC ${EXIFLITE_SAN})
endif()

if(EXIFLITE_BUILD_CLI)
    add_executable(exiflite_cli src/exiflite_cli.c)
    set_target_properties(exiflite_cli PROPERTIES OUTPUT_NAME exiflite)
    target_link_libraries(exiflite_cli PRIVATE exiflite)
    target_compile_options(exiflite_cli PRIVATE ${EXIFLITE_WARNINGS})
endif()

if(EXIFLITE_BUILD_EXAMPLES)
    add_executable(exiflite_read_tags examples/read_tags.c)
    target_link_libraries(exiflite_read_tags PRIVATE exiflite)
    target_compile_options(exiflite_read_tags PRIVATE ${EXIFLITE_WARNINGS})
    # The FFmpeg example only where pkg-config finds libavformat.
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(FFMPEG QUIET IMPORTED_TARGET libavformat libavutil)
    endif()
    if(FFMPEG_FOUND)
        add_executable(exiflite_ffmpeg_xmp examples/ffmpeg_xmp.c)
        target_link_libraries(exiflite_ffmpeg_xmp PRIVATE exiflite PkgConfig::FFMPEG)
        target_compile_options(exiflite_ffmpeg_xmp PRIVATE ${EXIFLITE_WARNINGS})
    endif()
endif()

if(EXIFLITE_BUILD_TESTS)
    enable_testing()
    add_executable(exiflite_test test/test_api.c)
    target_link_libraries(exiflite_test PRIVATE exiflite)
    target_compile_options(exiflite_test PRIVATE ${EXIFLITE_WARNINGS})
    add_test(NAME api COMMAND exiflite_test)
    if(EXISTS "${PROJECT_SOURCE_DIR}/vendor/exiftool/t/images")
        add_test(NAME api-images
                 COMMAND exiflite_test "${PROJECT_SOURCE_DIR}/vendor/exiftool/t/images")
    endif()
    if(EXIFLITE_BUILD_EXAMPLES AND EXISTS "${PROJECT_SOURCE_DIR}/vendor/exiftool/t/images/Canon.jpg")
        # the example program on a file with all three tags it prints
        add_test(NAME example-read-tags
                 COMMAND exiflite_read_tags "${PROJECT_SOURCE_DIR}/vendor/exiftool/t/images/Canon.jpg")
        set_tests_properties(example-read-tags PROPERTIES
            PASS_REGULAR_EXPRESSION "complete.*DateTimeOriginal \\[2003:12:04 06:46:52\\].*Orientation")
    endif()
    if(TARGET exiflite_ffmpeg_xmp AND EXISTS "${PROJECT_SOURCE_DIR}/vendor/exiftool/exiftool")
        find_program(EXIFLITE_FFMPEG ffmpeg)
        find_program(EXIFLITE_PERL perl)
        if(EXIFLITE_FFMPEG AND EXIFLITE_PERL)
            # a generated video with user tags written by Perl ExifTool;
            # the example must report what ExifTool reports
            add_test(NAME example-ffmpeg-xmp
                     COMMAND sh "${PROJECT_SOURCE_DIR}/test/example_ffmpeg_xmp.sh"
                             "$<TARGET_FILE:exiflite_ffmpeg_xmp>" "${EXIFLITE_FFMPEG}" "${EXIFLITE_PERL}"
                             "${PROJECT_SOURCE_DIR}/vendor/exiftool" "${PROJECT_BINARY_DIR}/example-ffmpeg-xmp")
        endif()
    endif()
endif()

if(EXIFLITE_INSTALL)
    # The man pages in man/ are generated from doc/ and committed (make man).
    if(EXIFLITE_BUILD_CLI)
        install(TARGETS exiflite_cli RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
        install(FILES man/exiflite.1 DESTINATION ${CMAKE_INSTALL_MANDIR}/man1)
    endif()
    install(TARGETS exiflite EXPORT exifliteTargets
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
    install(FILES "${EXIFLITE_INCLUDE_DIR}/exiflite.h" DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
    install(EXPORT exifliteTargets NAMESPACE exiflite::
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/exiflite)
    # zlib for the static library: the one next to exiflite when the
    # package carries one (the Windows zip), else wherever CMake finds it
    file(WRITE "${PROJECT_BINARY_DIR}/exiflite-config.cmake"
        "include(CMakeFindDependencyMacro)\n"
        "get_filename_component(_exiflite_prefix \"\${CMAKE_CURRENT_LIST_DIR}/../../..\" ABSOLUTE)\n"
        "if(NOT ZLIB_ROOT AND EXISTS \"\${_exiflite_prefix}/include/zlib.h\")\n"
        "    set(ZLIB_ROOT \"\${_exiflite_prefix}\")\n"
        "endif()\n"
        "find_dependency(ZLIB)\n"
        "include(\"\${CMAKE_CURRENT_LIST_DIR}/exifliteTargets.cmake\")\n")
    # find_package(exiflite X.Y) accepts what the soname accepts
    include(CMakePackageConfigHelpers)
    if(PROJECT_VERSION_MAJOR EQUAL 0)
        set(_exiflite_compat SameMinorVersion)
    else()
        set(_exiflite_compat SameMajorVersion)
    endif()
    write_basic_package_version_file("${PROJECT_BINARY_DIR}/exiflite-config-version.cmake"
        COMPATIBILITY ${_exiflite_compat})
    install(FILES "${PROJECT_BINARY_DIR}/exiflite-config.cmake"
                  "${PROJECT_BINARY_DIR}/exiflite-config-version.cmake"
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/exiflite)
    if(BUILD_SHARED_LIBS)
        set(EXIFLITE_PC_CFLAGS "")
    else()
        set(EXIFLITE_PC_CFLAGS "-DEXIFLITE_STATIC")
    endif()
    configure_file(exiflite.pc.in "${PROJECT_BINARY_DIR}/exiflite.pc" @ONLY)
    install(FILES "${PROJECT_BINARY_DIR}/exiflite.pc"
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/pkgconfig)
    install(FILES man/exiflite.3 DESTINATION ${CMAKE_INSTALL_MANDIR}/man3)
endif()
