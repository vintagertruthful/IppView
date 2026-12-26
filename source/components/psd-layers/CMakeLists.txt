cmake_minimum_required(VERSION 3.20)

# Build independently with just static zlib, or as an explicit target in
# the viewer build. Keep the viewer's default install and update set intact.
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(IppViewLayers LANGUAGES CXX RC)
    set(IPPVIEW_ZLIB_ROOT "" CACHE PATH "Prefix containing zlib.h and zlibstatic.lib")
    find_path(layers_zlib_include zlib.h PATHS "${IPPVIEW_ZLIB_ROOT}/include" NO_DEFAULT_PATH REQUIRED)
    find_library(IPPVIEW_ZLIB_LINK zlibstatic PATHS "${IPPVIEW_ZLIB_ROOT}/lib" NO_DEFAULT_PATH REQUIRED)
else()
    get_filename_component(layers_zlib_include "${ippview_zlib_header}" DIRECTORY)
    set(layers_optional EXCLUDE_FROM_ALL)
endif()

set(src "${CMAKE_CURRENT_SOURCE_DIR}/../../src")
add_executable(ippview-layers WIN32 ${layers_optional}
    main.cpp layers.rc "${src}/imaging/photoshop.cpp" "${src}/windows/windows_compat.cpp")
target_include_directories(ippview-layers PRIVATE
    "${src}/app" "${src}/archive" "${src}/imaging" "${src}/resources" "${src}/ui"
    "${src}/windows" "${layers_zlib_include}")
target_compile_features(ippview-layers PRIVATE cxx_std_20)
target_compile_definitions(ippview-layers PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN
    IPPVIEW_STREAM_CODECS IPPVIEW_LAYER_TOOL)
if(IPPVIEW_EDITION STREQUAL "Win10")
    target_compile_definitions(ippview-layers PRIVATE IPPVIEW_WIN10_EDITION)
endif()
target_compile_options(ippview-layers PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:/utf-8;/W4>")
target_link_options(ippview-layers PRIVATE "/MANIFEST:NO")
target_link_libraries(ippview-layers PRIVATE "${IPPVIEW_ZLIB_LINK}" comctl32 comdlg32 gdi32 msimg32
    ole32 shell32 shlwapi shcore user32 uuid uxtheme windowscodecs)
set_target_properties(ippview-layers PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/codecs")
install(TARGETS ippview-layers RUNTIME DESTINATION codecs COMPONENT PhotoshopLayers ${layers_optional})
