set(IPPVIEW_EXTENDED_INCLUDE "${IPPVIEW_EXTENDED_ROOT}/include")
find_path(IPPVIEW_TEXTURE_INCLUDE DirectXTex.h PATHS "${IPPVIEW_EXTENDED_ROOT}/include"
    PATH_SUFFIXES directxtex NO_DEFAULT_PATH REQUIRED)
find_library(IPPVIEW_TEXTURE DirectXTex PATHS "${IPPVIEW_EXTENDED_ROOT}/lib" NO_DEFAULT_PATH REQUIRED)
find_library(IPPVIEW_LUNASVG lunasvg PATHS "${IPPVIEW_EXTENDED_ROOT}/lib" NO_DEFAULT_PATH REQUIRED)
find_library(IPPVIEW_PLUTOVG plutovg PATHS "${IPPVIEW_EXTENDED_ROOT}/lib" NO_DEFAULT_PATH REQUIRED)

set(IPPVIEW_M1_CORE "${CMAKE_CURRENT_SOURCE_DIR}/../../../new-decoder2/core" CACHE PATH
    "Read-only IppView M1 JPEG sources")
target_sources(ippview PRIVATE src/imaging/extended_image.cpp
    src/imaging/raw_preview.cpp src/imaging/raw_camera.cpp src/imaging/raw_tiff.cpp
    "${IPPVIEW_M1_CORE}/input.cpp" "${IPPVIEW_M1_CORE}/pixel.cpp" "${IPPVIEW_M1_CORE}/scan.cpp")
set_property(SOURCE src/imaging/raw_preview.cpp src/imaging/photoshop.cpp APPEND PROPERTY INCLUDE_DIRECTORIES "${IPPVIEW_M1_CORE}")
target_include_directories(ippview PRIVATE "${IPPVIEW_EXTENDED_INCLUDE}" "${IPPVIEW_TEXTURE_INCLUDE}")
target_compile_definitions(ippview PRIVATE IPPVIEW_EXTENDED_CODECS)
target_link_libraries(ippview PRIVATE "${IPPVIEW_TEXTURE}" gdiplus)
list(APPEND ippview_licenses DirectXTex-LICENSE.txt
    LunaSVG-LICENSE.txt PlutoVG-LICENSE.txt stb-LICENSE.txt)

set(codec_libraries "${IPPVIEW_JPEG}" "${IPPVIEW_ZLIB_LINK}"
    "${IPPVIEW_LUNASVG}" "${IPPVIEW_PLUTOVG}" ws2_32)
set(codec_abi IppViewCodecsV1_SvgViewport)
set(codec_exports ippview_svg_open ippview_svg_render ippview_svg_close)
string(APPEND codec_abi _System)

if(IPPVIEW_EXTRA_CODEC_ROOT)
    list(APPEND codec_libraries "${IPPVIEW_OPENJPEG}")
    string(APPEND codec_abi _OpenJpeg)
    list(APPEND codec_exports opj_create_decompress opj_destroy_codec opj_stream_default_create opj_stream_destroy
        opj_set_default_decoder_parameters opj_setup_decoder opj_decoder_set_strict_mode opj_stream_set_user_data
        opj_stream_set_user_data_length opj_stream_set_read_function opj_stream_set_seek_function
        opj_stream_set_skip_function opj_read_header opj_image_destroy opj_decode opj_end_decompress)
    target_compile_definitions(ippview PRIVATE IPPVIEW_SIDECAR_OPENJPEG)
endif()

option(IPPVIEW_JXL "Enable JPEG XL decoding" ON)
if(IPPVIEW_JXL)
    foreach(component jxl_dec jxl_cms hwy brotlidec brotlicommon)
        find_library(IPPVIEW_${component}_LIBRARY NAMES "${component}" "${component}-static"
            PATHS "${IPPVIEW_EXTENDED_ROOT}/lib" NO_DEFAULT_PATH REQUIRED)
        list(APPEND codec_libraries "${IPPVIEW_${component}_LIBRARY}")
    endforeach()
    target_sources(ippview PRIVATE src/imaging/jxl_image.cpp src/imaging/png_bands.c)
    target_compile_definitions(ippview PRIVATE IPPVIEW_JXL JXL_STATIC_DEFINE)
    string(APPEND codec_abi _JxlGroups)
    list(APPEND codec_exports JxlDecoderCreate JxlDecoderDestroy JxlDecoderSetParallelRunner JxlDecoderSubscribeEvents JxlDecoderSetKeepOrientation
        JxlDecoderSetUnpremultiplyAlpha JxlDecoderProcessInput JxlDecoderReleaseInput JxlDecoderSetInput JxlDecoderCloseInput
        JxlDecoderGetBasicInfo JxlDecoderSetPreferredColorProfile JxlDecoderGetICCProfileSize
        JxlDecoderGetColorAsICCProfile JxlDecoderGetColorAsEncodedProfile JxlDecoderImageOutBufferSize
        JxlDecoderSetImageOutBuffer JxlDecoderSetImageOutCallback JxlDecoderGetFrameHeader)
    list(APPEND ippview_licenses libjxl-LICENSE.txt libjxl-PATENTS.txt Highway-LICENSE.txt
        skcms-LICENSE.txt Brotli-LICENSE.txt)
endif()

list(JOIN codec_exports "\n" codec_exports_def)
set(codec_def "${CMAKE_CURRENT_BINARY_DIR}/ippview-codecs.def")
file(GENERATE OUTPUT "${codec_def}"
    CONTENT "EXPORTS\n${codec_abi}=ippview_codec_module_abi\n${codec_exports_def}\n")
add_library(ippview_codecs SHARED src/imaging/codec_exports.cpp "${codec_def}")
if(IPPVIEW_JXL)
    include("${CMAKE_CURRENT_LIST_DIR}/JxlGroups.cmake")
endif()
target_include_directories(ippview_codecs PRIVATE "${IPPVIEW_EXTENDED_INCLUDE}")
target_compile_definitions(ippview_codecs PRIVATE LUNASVG_BUILD_STATIC)
set(IPPVIEW_RESVG_LIBRARY "" CACHE FILEPATH "Path to the optional IppView resvg static library")
if(IPPVIEW_RESVG_LIBRARY)
    target_compile_definitions(ippview_codecs PRIVATE IPPVIEW_RESVG)
    target_link_libraries(ippview_codecs PRIVATE "${IPPVIEW_RESVG_LIBRARY}" advapi32 ntdll userenv ws2_32 dbghelp synchronization)
endif()
set_target_properties(ippview_codecs PROPERTIES OUTPUT_NAME ippview-codecs MSVC_RUNTIME_LIBRARY MultiThreaded
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/components"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/components")
target_link_libraries(ippview_codecs PRIVATE ${codec_libraries})
target_compile_definitions(ippview PRIVATE "IPPVIEW_CODEC_ABI=\"${codec_abi}\"")
target_link_options(ippview PRIVATE /DELAYLOAD:ippview-codecs.dll)
target_link_libraries(ippview PRIVATE ippview_codecs delayimp)

add_custom_target(ippview_stage_codecs ALL
    COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:ippview>/codecs"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:ippview_codecs>"
        "$<TARGET_FILE_DIR:ippview>/codecs"
    DEPENDS ippview_codecs VERBATIM)
add_dependencies(ippview ippview_stage_codecs)
install(TARGETS ippview_codecs RUNTIME DESTINATION codecs)
list(REMOVE_DUPLICATES ippview_licenses)
