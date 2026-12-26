cmake_minimum_required(VERSION 3.20)
project(IppView VERSION 0.5.14 LANGUAGES C CXX RC)
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8 OR NOT CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "x64")
    message(FATAL_ERROR "IppView development builds require the x64 MSVC toolchain.")
endif()

set(IPPVIEW_SYSTEM_CODECS ON CACHE BOOL "Use system fallback codecs" FORCE)

set(ippview_ippstill_default "${CMAKE_CURRENT_SOURCE_DIR}/../../new-decoder")
if(NOT EXISTS "${ippview_ippstill_default}/heif_view.cpp")
    set(ippview_ippstill_default "")
endif()
set(IPPVIEW_IPPSTILL_SOURCE "${ippview_ippstill_default}" CACHE PATH
    "IppStill source directory (empty disables the built-in HEIF decoder)")

# Ninja compares raw /showIncludes output. CMake's automatic detection can
# transcode a localized prefix and leave header dependencies untracked.
if(CMAKE_GENERATOR MATCHES "^Ninja" AND CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
    set(ippview_include_probe_dir "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/ippview-include-probe")
    file(CONFIGURE OUTPUT "${ippview_include_probe_dir}/ippview_header_probe.h" CONTENT "\n")
    file(CONFIGURE OUTPUT "${ippview_include_probe_dir}/probe.cpp"
        CONTENT "#include \"ippview_header_probe.h\"\n")
    execute_process(
        COMMAND "${CMAKE_CXX_COMPILER}" /nologo /showIncludes /Zs probe.cpp
        WORKING_DIRECTORY "${ippview_include_probe_dir}"
        OUTPUT_VARIABLE ippview_include_probe_output
        ERROR_VARIABLE ippview_include_probe_output
        RESULT_VARIABLE ippview_include_probe_result
        ENCODING NONE
    )
    if(NOT ippview_include_probe_result STREQUAL "0" OR
       NOT ippview_include_probe_output MATCHES "(^|\n)([^\r\n]+[ \t])[A-Za-z]:[\\\\/][^\r\n]*[\\\\/]ippview_header_probe[.]h")
        message(FATAL_ERROR "Could not detect the MSVC /showIncludes prefix required by Ninja.")
    endif()
    set(CMAKE_CL_SHOWINCLUDES_PREFIX "${CMAKE_MATCH_2}")
endif()

set(IPPVIEW_EDITION "Win11" CACHE STRING "Windows UI edition (Win10 or Win11)")
set_property(CACHE IPPVIEW_EDITION PROPERTY STRINGS Win10 Win11)
if(IPPVIEW_EDITION STREQUAL "Win10")
    set_property(SOURCE src/app/preferences.cpp src/windows/windows_compat.cpp APPEND PROPERTY
        COMPILE_DEFINITIONS IPPVIEW_WIN10_EDITION)
elseif(NOT IPPVIEW_EDITION STREQUAL "Win11")
    message(FATAL_ERROR "IPPVIEW_EDITION must be Win10 or Win11")
endif()

set_property(SOURCE src/windows/file_associations.cpp src/windows/github_update.cpp src/windows/portable_update.cpp
    APPEND PROPERTY
    COMPILE_DEFINITIONS "IPPVIEW_EDITION_NAME=L\"${IPPVIEW_EDITION}\"")

set_property(SOURCE src/app/updates.cpp APPEND PROPERTY
    COMPILE_DEFINITIONS "IPPVIEW_VERSION_STRING=L\"${PROJECT_VERSION}\"")
set_property(SOURCE src/resources/ippview.rc APPEND PROPERTY
    COMPILE_DEFINITIONS "IPPVIEW_EDITION_NAME=\"${IPPVIEW_EDITION}\"")

add_executable(ippview WIN32
    src/app/main.cpp
    src/app/app_appearance.cpp
    src/app/app_browse.cpp
    src/app/preview_cache.cpp
    src/app/app_commands.cpp
    src/app/app_detail.cpp
    src/app/app_diagnostics.cpp
    src/app/app_files.cpp
    src/app/app_frame.cpp
    src/app/app_open.cpp
    src/app/app_paint.cpp
    src/app/app_playback.cpp
    src/app/app_reading_tools.cpp
    src/app/app_reading.cpp
    src/app/app_progress.cpp
    src/app/app_compare.cpp
    src/app/app_picks.cpp
    src/app/app_inspect.cpp
    src/app/reading_progress.cpp
    src/app/app_startup.cpp
    src/app/app_viewport.cpp
    src/app/app_vision.cpp
    src/app/updates.cpp
    src/app/app_updates.cpp
    src/ui/update_bubble.cpp
    src/windows/github_update.cpp
    src/windows/portable_update.cpp
    src/app/app_window.cpp
    src/app/launch.cpp
    src/app/probe.cpp
    src/windows/file_interaction.cpp
    src/windows/live_photo.cpp
    src/archive/archive.cpp
    src/archive/archive_7z.cpp
    src/archive/archive_password.cpp
    src/archive/archive_stream.cpp
    src/archive/archive_libarchive.cpp
    src/imaging/animation.cpp
    src/ui/animation_bar.cpp
    src/imaging/apng.cpp
    src/ui/chrome_glyph.cpp
    src/ui/chrome_theme.cpp
    src/ui/context_menu.cpp
    src/ui/editor_color.cpp
    src/ui/editor_exit.cpp
    src/ui/editor_exit.rc
    src/imaging/codec_loader.cpp
    src/imaging/compatible_image.cpp
    src/imaging/photoshop.cpp
    src/windows/file_associations.cpp
    src/imaging/gif.cpp
    src/imaging/icc_linear.cpp
    src/imaging/image.cpp
    src/imaging/disk_cache.cpp
    src/ui/image_actions.cpp
    src/ui/image_editor.cpp
    src/ui/image_info_window.cpp
    src/imaging/linear_color.cpp
    src/ui/localization.cpp
    src/ui/menu_diagnostics.cpp
    src/imaging/tiff.cpp
    src/imaging/renderer.cpp
    src/ui/navigator_window.cpp
    src/windows/network_image.cpp
    src/app/preferences.cpp
    src/ui/settings_window.cpp
    src/imaging/sdr_color.cpp
    src/app/shortcuts.cpp
    src/ui/thumbnail_strip.cpp
    src/vision/ocr_side_pane.cpp
    src/vision/vision.cpp
    src/vision/local_ocr.cpp
    src/vision/ocr_install.cpp
    src/vision/vision_http.cpp
    src/vision/vision_dialogs.cpp
    src/ui/ui_font.cpp
    src/imaging/webp.cpp
    src/ui/webtoon.cpp
    src/windows/windows_compat.cpp
    src/resources/ippview.rc
)
target_include_directories(ippview PRIVATE
    src/app src/archive src/imaging src/resources src/ui src/vision src/windows
)
target_include_directories(ippview SYSTEM PRIVATE "${IPPVIEW_LIBARCHIVE_HEADERS}")
target_compile_definitions(ippview PRIVATE LIBARCHIVE_STATIC)
target_link_libraries(ippview PRIVATE "${IPPVIEW_LIBARCHIVE_STATIC}" "${IPPVIEW_LIBARCHIVE_LZMA}")
target_compile_features(ippview PRIVATE cxx_std_20)
target_compile_definitions(ippview PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(ippview PRIVATE "$<$<COMPILE_LANGUAGE:C,CXX>:/utf-8;/W4>")
target_link_options(ippview PRIVATE "/MANIFEST:NO" "/LARGEADDRESSAWARE")

# Prefer smaller code for infrequent dialogs and commands. Keep the normal
# speed optimizations for decoding, raster operations, navigation and rendering.
if(MSVC)
    set_property(SOURCE
        src/app/app_files.cpp src/app/app_commands.cpp src/app/preferences.cpp
        src/app/shortcuts.cpp src/windows/file_associations.cpp
        src/ui/settings_window.cpp src/ui/context_menu.cpp src/ui/image_info_window.cpp
        src/ui/localization.cpp src/ui/menu_diagnostics.cpp src/vision/vision_dialogs.cpp
        src/archive/archive_password.cpp
        APPEND PROPERTY COMPILE_OPTIONS "$<$<CONFIG:Release>:/Os;/Gw>")
endif()
target_link_libraries(ippview PRIVATE
    advapi32 comctl32 comdlg32 d2d1 d3d11 dcomp dwrite dwmapi dxgi gdi32 imm32 ole32
    bcrypt winhttp gdiplus msimg32 propsys psapi runtimeobject shell32 shcore shlwapi user32 uxtheme uuid version windowscodecs
)
set_property(TARGET ippview PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

if(IPPVIEW_IPPSTILL_SOURCE)
    target_sources(ippview PRIVATE
        "${IPPVIEW_IPPSTILL_SOURCE}/heif_view.cpp"
        "${IPPVIEW_IPPSTILL_SOURCE}/heif_input.cpp"
        "${IPPVIEW_IPPSTILL_SOURCE}/heif_picture.cpp"
        "${IPPVIEW_IPPSTILL_SOURCE}/hevc_cabac.cpp"
        "${IPPVIEW_IPPSTILL_SOURCE}/hevc_coefficients.cpp"
        "${IPPVIEW_IPPSTILL_SOURCE}/hevc_deblock.cpp"
        "${IPPVIEW_IPPSTILL_SOURCE}/hevc_headers.cpp"
        "${IPPVIEW_IPPSTILL_SOURCE}/hevc_intra.cpp"
        "${IPPVIEW_IPPSTILL_SOURCE}/hevc_picture.cpp"
        "${IPPVIEW_IPPSTILL_SOURCE}/hevc_sao.cpp"
        "${IPPVIEW_IPPSTILL_SOURCE}/hevc_transform.cpp"
    )
    if(EXISTS "${IPPVIEW_IPPSTILL_SOURCE}/av1_tiles.cpp")
        target_sources(ippview PRIVATE
            "${IPPVIEW_IPPSTILL_SOURCE}/av1_headers.cpp"
            "${IPPVIEW_IPPSTILL_SOURCE}/av1_tiles.cpp"
            "${IPPVIEW_IPPSTILL_SOURCE}/av1_recon.cpp"
            "${IPPVIEW_IPPSTILL_SOURCE}/av1_transform.cpp"
            "${IPPVIEW_IPPSTILL_SOURCE}/av1_filter.cpp"
            "${IPPVIEW_IPPSTILL_SOURCE}/av1_grain.cpp"
        )
        target_compile_definitions(ippview PRIVATE IPPVIEW_IPPSTILL_AV1)
    endif()
    if(EXISTS "${IPPVIEW_IPPSTILL_SOURCE}/hevc_motion.cpp")
        target_sources(ippview PRIVATE "${IPPVIEW_IPPSTILL_SOURCE}/hevc_motion.cpp")
    endif()
    if(EXISTS "${IPPVIEW_IPPSTILL_SOURCE}/heif_sequence.cpp")
        target_sources(ippview PRIVATE
            src/imaging/ippstill_animation.cpp
            "${IPPVIEW_IPPSTILL_SOURCE}/heif_tracks.cpp"
            "${IPPVIEW_IPPSTILL_SOURCE}/heif_sequence.cpp"
            "${IPPVIEW_IPPSTILL_SOURCE}/hevc_dpb.cpp"
            "${IPPVIEW_IPPSTILL_SOURCE}/hevc_stream.cpp"
        )
        target_compile_definitions(ippview PRIVATE IPPVIEW_IPPSTILL_SEQUENCE IPPVIEW_IPPSTILL_HDR)
    endif()
    target_include_directories(ippview PRIVATE "${IPPVIEW_IPPSTILL_SOURCE}")
    target_compile_definitions(ippview PRIVATE IPPVIEW_IPPSTILL)
endif()


option(IPPVIEW_ENABLE_QR "Build the offline QR reader" ON)
if(IPPVIEW_ENABLE_QR)
    include(FetchContent)
    if(POLICY CMP0135)
        cmake_policy(SET CMP0135 NEW)
    endif()
    set(ippview_zxing_url "https://github.com/zxing-cpp/zxing-cpp/releases/download/v3.2.2/zxing-cpp-3.2.2.zip")
    if(IPPVIEW_ZXING_ARCHIVE)
        set(ippview_zxing_url "${IPPVIEW_ZXING_ARCHIVE}")
    endif()
    # Use the upstream QR-only configuration without patching the reader dispatch.
    set(ZXING_READERS ON)
    set(ZXING_WRITERS OFF CACHE STRING "" FORCE)
    set(ZXING_C_API OFF)
    set(ZXING_EXAMPLES OFF)
    set(ZXING_LINK_CPP_STATICALLY ON)
    set(ZXING_ENABLE_UNICODE ON)
    set(ZXING_ENABLE_QRCODE ON)
    foreach(format IN ITEMS 1D AZTEC DATAMATRIX MAXICODE PDF417)
        set(ZXING_ENABLE_${format} OFF)
    endforeach()
    FetchContent_Declare(ippview_zxing
        URL "${ippview_zxing_url}"
        URL_HASH SHA256=80cb8047215a34187f1db4e1c83cc70932c0b9d53a61a78f46662cdff86dbc70)
    FetchContent_MakeAvailable(ippview_zxing)
    set_property(DIRECTORY "${ippview_zxing_SOURCE_DIR}" PROPERTY EXCLUDE_FROM_ALL TRUE)
    target_link_libraries(ippview PRIVATE ZXing::ZXing)
    target_compile_definitions(ippview PRIVATE IPPVIEW_ZXING)
endif()

set(IPPVIEW_WEBP_ROOT "${IPP_WEBP_ROOT}" CACHE PATH "Prefix containing static libwebp for this build architecture")
if(IPPVIEW_WEBP_ROOT)
    find_path(IPPVIEW_WEBP_INCLUDE webp/demux.h PATHS "${IPPVIEW_WEBP_ROOT}/include" NO_DEFAULT_PATH REQUIRED)
    find_library(IPPVIEW_WEBP_DEMUX NAMES webpdemux libwebpdemux PATHS "${IPPVIEW_WEBP_ROOT}/lib" NO_DEFAULT_PATH REQUIRED)
    find_library(IPPVIEW_WEBP NAMES webp libwebp PATHS "${IPPVIEW_WEBP_ROOT}/lib" NO_DEFAULT_PATH REQUIRED)
    find_library(IPPVIEW_WEBP_SHARPYUV NAMES sharpyuv libsharpyuv PATHS "${IPPVIEW_WEBP_ROOT}/lib" NO_DEFAULT_PATH REQUIRED)
    target_compile_definitions(ippview PRIVATE IPPVIEW_WEBP)
    target_include_directories(ippview PRIVATE "${IPPVIEW_WEBP_INCLUDE}")
    target_link_libraries(ippview PRIVATE "${IPPVIEW_WEBP_DEMUX}" "${IPPVIEW_WEBP}" "${IPPVIEW_WEBP_SHARPYUV}")
    set_property(TARGET ippview PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded")
endif()

if(NOT DEFINED IPP_CODEC_ROOT)
    set(IPP_CODEC_ROOT "${LPP_CODEC_ROOT}")
endif()
if(NOT DEFINED IPP_TIFF_BLOCKS)
    set(IPP_TIFF_BLOCKS "${LPP_TIFF_BLOCKS}")
endif()
set(IPPVIEW_CODEC_ROOT "${IPP_CODEC_ROOT}" CACHE PATH "Prefix containing static libjpeg-turbo, libpng and zlib for this build architecture")
option(IPPVIEW_BUILD_TESTS "Build the viewer cache and decoder regression tests" OFF)
if(IPPVIEW_BUILD_TESTS AND NOT IPPVIEW_CODEC_ROOT)
    message(FATAL_ERROR "IPPVIEW_BUILD_TESTS requires IPPVIEW_CODEC_ROOT")
endif()
set(IPPVIEW_PNG_ROOT "" CACHE PATH "Optional prefix containing a tuned static libpng for this build architecture")
set(IPPVIEW_ZLIB_ROOT "" CACHE PATH "Optional prefix containing a static zlib-compatible library for this build architecture")
option(IPPVIEW_TIFF_BLOCKS "Enable bounded libtiff strip and tile decoding" "${IPP_TIFF_BLOCKS}")
if(IPPVIEW_TIFF_BLOCKS AND NOT IPPVIEW_CODEC_ROOT)
    message(FATAL_ERROR "IPPVIEW_TIFF_BLOCKS requires IPPVIEW_CODEC_ROOT with static libtiff and zlib")
endif()
if(IPPVIEW_CODEC_ROOT)
    find_path(IPPVIEW_CODEC_INCLUDE jpeglib.h PATHS "${IPPVIEW_CODEC_ROOT}/include" NO_DEFAULT_PATH REQUIRED)
    find_library(IPPVIEW_JPEG jpeg-static PATHS "${IPPVIEW_CODEC_ROOT}/lib" NO_DEFAULT_PATH REQUIRED)
    if(IPPVIEW_PNG_ROOT)
        find_path(IPPVIEW_PNG_OVERRIDE_INCLUDE png.h PATHS "${IPPVIEW_PNG_ROOT}/include" NO_DEFAULT_PATH NO_CACHE REQUIRED)
        find_library(IPPVIEW_PNG_OVERRIDE NAMES libpng16_static libpng16 PATHS "${IPPVIEW_PNG_ROOT}/lib" NO_DEFAULT_PATH NO_CACHE REQUIRED)
        target_include_directories(ippview PRIVATE "${IPPVIEW_PNG_OVERRIDE_INCLUDE}")
        set(ippview_png_link "${IPPVIEW_PNG_OVERRIDE}")
    else()
        find_library(IPPVIEW_PNG libpng16_static PATHS "${IPPVIEW_CODEC_ROOT}/lib" NO_DEFAULT_PATH REQUIRED)
        set(ippview_png_link "${IPPVIEW_PNG}")
    endif()
    if(IPPVIEW_ZLIB_ROOT)
        unset(IPPVIEW_ZLIB_OVERRIDE_INCLUDE CACHE)
        unset(IPPVIEW_ZLIB_OVERRIDE CACHE)
        find_path(IPPVIEW_ZLIB_OVERRIDE_INCLUDE zlib.h PATHS "${IPPVIEW_ZLIB_ROOT}/include" NO_DEFAULT_PATH REQUIRED)
        find_library(IPPVIEW_ZLIB_OVERRIDE zlibstatic PATHS "${IPPVIEW_ZLIB_ROOT}/lib" NO_DEFAULT_PATH REQUIRED)
        target_include_directories(ippview PRIVATE "${IPPVIEW_ZLIB_OVERRIDE_INCLUDE}")
        set(IPPVIEW_ZLIB_LINK "${IPPVIEW_ZLIB_OVERRIDE}")
        set(ippview_zlib_header "${IPPVIEW_ZLIB_OVERRIDE_INCLUDE}/zlib.h")
    else()
        find_library(IPPVIEW_ZLIB zlibstatic PATHS "${IPPVIEW_CODEC_ROOT}/lib" NO_DEFAULT_PATH REQUIRED)
        set(IPPVIEW_ZLIB_LINK "${IPPVIEW_ZLIB}")
        set(ippview_zlib_header "${IPPVIEW_CODEC_INCLUDE}/zlib.h")
    endif()
    include(cmake/IppViewZip.cmake)
    ippview_add_zip_reader()
    target_sources(ippview PRIVATE src/imaging/stream_decode.c src/imaging/png_scanlines.c)
    target_compile_definitions(ippview PRIVATE IPPVIEW_STREAM_CODECS)
    target_include_directories(ippview PRIVATE "${IPPVIEW_CODEC_INCLUDE}")
    if(IPPVIEW_TIFF_BLOCKS)
        find_path(IPPVIEW_TIFF_INCLUDE tiffio.h PATHS "${IPPVIEW_CODEC_ROOT}/include" NO_DEFAULT_PATH REQUIRED)
        find_library(IPPVIEW_TIFF tiff PATHS "${IPPVIEW_CODEC_ROOT}/lib" NO_DEFAULT_PATH REQUIRED)
        target_sources(ippview PRIVATE src/imaging/tiff_blocks.cpp)
        target_compile_definitions(ippview PRIVATE IPPVIEW_TIFF_BLOCKS)
        target_include_directories(ippview PRIVATE "${IPPVIEW_TIFF_INCLUDE}")
        target_link_libraries(ippview PRIVATE "${IPPVIEW_TIFF}")
    endif()
    target_link_libraries(ippview PRIVATE "${IPPVIEW_JPEG}" "${ippview_png_link}" "${IPPVIEW_ZLIB_LINK}" cabinet)
    add_subdirectory(components/psd-layers)
    if(IPPVIEW_BUILD_TESTS)
        enable_testing()
        add_subdirectory(tests)
    endif()
    set_property(TARGET ippview PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded")
endif()

set(IPPVIEW_EXTENDED_ROOT "" CACHE PATH "Architecture-specific prefix for the extended image decoders")

set(IPPVIEW_EXTRA_CODEC_ROOT "" CACHE PATH "Architecture-specific OpenJPEG prefix with TinyEXR and stb_image headers")
if(IPPVIEW_EXTRA_CODEC_ROOT)
    if(NOT IPPVIEW_CODEC_ROOT)
        message(FATAL_ERROR "IPPVIEW_EXTRA_CODEC_ROOT requires IPPVIEW_CODEC_ROOT for EXR zlib support")
    endif()
    find_path(IPPVIEW_OPENJPEG_INCLUDE openjpeg.h PATHS "${IPPVIEW_EXTRA_CODEC_ROOT}/include"
              PATH_SUFFIXES openjpeg-2.5 NO_DEFAULT_PATH REQUIRED)
    find_path(IPPVIEW_TINYEXR_INCLUDE tinyexr.h PATHS "${IPPVIEW_EXTRA_CODEC_ROOT}/include" NO_DEFAULT_PATH REQUIRED)
    find_path(IPPVIEW_STB_INCLUDE stb_image.h PATHS "${IPPVIEW_EXTRA_CODEC_ROOT}/include" NO_DEFAULT_PATH REQUIRED)
    find_library(IPPVIEW_OPENJPEG openjp2 PATHS "${IPPVIEW_EXTRA_CODEC_ROOT}/lib" NO_DEFAULT_PATH REQUIRED)
    target_sources(ippview PRIVATE src/imaging/extra_codecs.cpp)
    target_compile_definitions(ippview PRIVATE IPPVIEW_EXTRA_CODECS OPJ_STATIC)
    target_include_directories(ippview SYSTEM PRIVATE "${IPPVIEW_OPENJPEG_INCLUDE}" "${IPPVIEW_TINYEXR_INCLUDE}"
                               "${IPPVIEW_STB_INCLUDE}")
    if(NOT IPPVIEW_EXTENDED_ROOT)
        target_link_libraries(ippview PRIVATE "${IPPVIEW_OPENJPEG}")
    endif()
    list(APPEND ippview_licenses OpenJPEG-LICENSE.txt TinyEXR-LICENSE.txt stb-image-LICENSE.txt)
endif()

if(IPPVIEW_EXTENDED_ROOT)
    if(NOT IPPVIEW_CODEC_ROOT)
        message(FATAL_ERROR "IPPVIEW_EXTENDED_ROOT requires IPPVIEW_CODEC_ROOT for JPEG and gzip support")
    endif()
    include(cmake/ExtendedCodecs.cmake)
    include(cmake/LibRaw.cmake)
    target_sources(ippview PRIVATE src/imaging/raw_decode.cpp src/imaging/native_rows.cpp)
endif()

set(IPPVIEW_LCMS_ROOT "" CACHE PATH "Architecture-specific prefix for static Little CMS")
if(IPPVIEW_LCMS_ROOT)
    find_path(IPPVIEW_LCMS_INCLUDE lcms2.h PATHS "${IPPVIEW_LCMS_ROOT}/include" NO_DEFAULT_PATH REQUIRED)
    find_library(IPPVIEW_LCMS_LIBRARY lcms2 PATHS "${IPPVIEW_LCMS_ROOT}/lib" NO_DEFAULT_PATH REQUIRED)
    target_compile_definitions(ippview PRIVATE IPPVIEW_LCMS)
    target_include_directories(ippview SYSTEM PRIVATE "${IPPVIEW_LCMS_INCLUDE}")
    target_link_libraries(ippview PRIVATE "${IPPVIEW_LCMS_LIBRARY}")
    list(APPEND ippview_licenses Little-CMS-LICENSE.txt)
endif()

target_sources(ippview PRIVATE src/imaging/heif_collection.cpp)
target_compile_definitions(ippview PRIVATE IPPVIEW_SYSTEM_CODECS)
install(TARGETS ippview RUNTIME DESTINATION .)
install(FILES THIRD-PARTY-NOTICES.md DESTINATION .)
install(DIRECTORY licenses/ DESTINATION licenses)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE")
    install(FILES LICENSE DESTINATION .)
endif()

if(IPPVIEW_CODEC_ROOT)
    list(APPEND ippview_licenses libjpeg-turbo-LICENSE.md libjpeg-turbo-README.ijg libpng-LICENSE.txt)
    file(STRINGS "${ippview_zlib_header}" ippview_zlib_ng_version REGEX "^#[ \t]*define[ \t]+ZLIBNG_VERSION[ \t]")
    if(ippview_zlib_ng_version)
        list(APPEND ippview_licenses zlib-ng-LICENSE.md)
    else()
        list(APPEND ippview_licenses zlib-LICENSE.txt)
    endif()
endif()
if(IPPVIEW_TIFF_BLOCKS)
    list(APPEND ippview_licenses libtiff-LICENSE.md)
endif()
if(IPPVIEW_WEBP_ROOT)
    list(APPEND ippview_licenses libwebp-LICENSE.txt libwebp-PATENTS.txt)
endif()
if(ippview_licenses)
    list(TRANSFORM ippview_licenses PREPEND "licenses/")
    install(FILES ${ippview_licenses} DESTINATION licenses)
endif()

set(ippview_package_arch x64)
set(CPACK_GENERATOR ZIP)
set(CPACK_SOURCE_GENERATOR "")
set(CPACK_INCLUDE_TOPLEVEL_DIRECTORY OFF)
set(CPACK_PACKAGE_FILE_NAME "${PROJECT_NAME}-${PROJECT_VERSION}-${ippview_package_arch}")
set(CPACK_PACKAGE_DIRECTORY "${CMAKE_BINARY_DIR}/packages")
include(CPack)
