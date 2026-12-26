cmake_minimum_required(VERSION 3.20)
project(IppViewLibRaw LANGUAGES CXX)
if(NOT CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "x64" OR NOT MSVC)
    message(FATAL_ERROR "Use the x64 MSVC toolchain.")
endif()

# Keep the localized /showIncludes prefix in its original encoding for Ninja.
file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/raw_probe.h" CONTENT "\n")
file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/raw_probe.cpp" CONTENT "#include \"raw_probe.h\"\n")
execute_process(COMMAND "${CMAKE_CXX_COMPILER}" /nologo /showIncludes /Zs raw_probe.cpp
    WORKING_DIRECTORY "${CMAKE_BINARY_DIR}" OUTPUT_VARIABLE probe ERROR_VARIABLE probe
    ENCODING NONE COMMAND_ERROR_IS_FATAL ANY)
if(NOT probe MATCHES "(^|\n)([^\r\n]+[ \t])[A-Za-z]:[^\r\n]*raw_probe[.]h")
    message(FATAL_ERROR "Unable to determine the MSVC /showIncludes prefix.")
endif()
set(CMAKE_CL_SHOWINCLUDES_PREFIX "${CMAKE_MATCH_2}")

include("${CMAKE_CURRENT_LIST_DIR}/../../source/cmake/LibRawVersion.cmake")
set(root "${ippview_libraw_source}")
set(deps "${IPPVIEW_LIBRAW_ROOT}/../inputs/dependencies/sdk/x64")
if(NOT EXISTS "${ippview_libraw_archive}")
    file(DOWNLOAD "https://codeload.github.com/LibRaw/LibRaw/tar.gz/${ippview_libraw_commit}" "${root}.download"
         EXPECTED_HASH "SHA256=${ippview_libraw_sha256}" TLS_VERIFY ON)
    file(RENAME "${root}.download" "${ippview_libraw_archive}")
endif()
file(SHA256 "${ippview_libraw_archive}" actual)
if(NOT actual STREQUAL ippview_libraw_sha256)
    message(FATAL_ERROR "Unexpected LibRaw archive.")
endif()
if(NOT EXISTS "${CMAKE_BINARY_DIR}/.extracted-${actual}" OR NOT EXISTS "${root}/Makefile.am")
    file(ARCHIVE_EXTRACT INPUT "${ippview_libraw_archive}" DESTINATION "${IPPVIEW_LIBRAW_ROOT}")
    file(TOUCH "${CMAKE_BINARY_DIR}/.extracted-${actual}")
endif()

# Compile only the upstream library manifest, without optional integrations.
file(READ "${root}/Makefile.am" manifest)
string(REGEX MATCHALL "src/[a-z0-9_/]+[.]cpp" sources "${manifest}")
list(FILTER sources EXCLUDE REGEX "^src/(x3f|integration)/")
list(TRANSFORM sources PREPEND "${root}/")
add_library(ippview-raw SHARED ${sources})
set_target_properties(ippview-raw PROPERTIES MSVC_RUNTIME_LIBRARY MultiThreaded)
target_compile_options(ippview-raw PRIVATE /utf-8)
target_compile_definitions(ippview-raw PRIVATE LIBRAW_BUILDLIB USE_JPEG USE_ZLIB
    _WIN32_WINNT=0x0A00 WINVER=0x0A00 NTDDI_VERSION=0x0A000000 _CRT_SECURE_NO_WARNINGS)
target_include_directories(ippview-raw PRIVATE "${root}" "${deps}/zlib/include" "${deps}/codec/include")
target_link_libraries(ippview-raw PRIVATE "${deps}/zlib/lib/zlibstatic.lib" "${deps}/codec/lib/jpeg-static.lib")
