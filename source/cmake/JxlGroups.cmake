# Rebuild just the frame scheduler against the pinned x64 SDK. Never edit
# shared upstream sources. The library supplies all remaining object files.
set(IPPVIEW_JXL_SOURCE "" CACHE PATH "libjxl 0.11.2 source with its matching Highway checkout")
set(frame "${IPPVIEW_JXL_SOURCE}/lib/jxl/dec_frame.cc")
if(NOT EXISTS "${frame}")
    message(FATAL_ERROR "Set IPPVIEW_JXL_SOURCE to the libjxl 0.11.2 source used to build the SDK.")
endif()
# The private scheduler shares C++ layouts and allocation rules with
# jxl_dec.lib. Verify the SDK and match its language mode (/MT is inherited).
file(SHA256 "${IPPVIEW_jxl_dec_LIBRARY}" sdk_hash)
file(SHA256 "${frame}" frame_hash)
file(SHA256 "${IPPVIEW_JXL_SOURCE}/third_party/highway/hwy/base.h" highway_hash)
if(NOT sdk_hash STREQUAL "64b0e44bfe74eca6e7a6831259ec9a587b61348d202d9bd2afa476d014132e80" OR
   NOT frame_hash STREQUAL "38162b804fa92b372461a5bc8b32b3a7c3bfcb3bf58c3c5aae11e0c32b9d7e63" OR
   NOT highway_hash STREQUAL "fc909799e316141e9c7ab7c4ae51803234c3d31fd313be42608401bba8e416de")
    message(FATAL_ERROR "Check the JPEG XL group optimization against this source revision.")
endif()

# At the first AC global section no previous AC pass has run. When all
# sections are present and there are no progressive stops, every group
# draws immediately. libjxl's single-pass scratch buffer is then sufficient.
file(READ "${frame}" source)
string(REPLACE "bool store = frame_header_.passes.num_passes > 1;" [=[
    const bool complete = frame_dim_.xsize_upsampled * frame_dim_.ysize_upsampled > 90000000ull &&
        progressive_detail_ == JxlProgressiveDetail::kFrames &&
        std::all_of(processed_section_.begin(), processed_section_.end(),
                    [](uint8_t ready) { return ready == JXL_TRUE; });
    const bool store = frame_header_.passes.num_passes > 1 && !complete;]=] source "${source}")
# Run complete, independent VarDCT groups in bounded row batches. Only
# activate when all passes will be processed in this very call.
string(REPLACE "if (!HasDcGroupToDecode() && !finalized_dc_) {" [=[
  const bool bands = !finalized_dc_ && !HasDcGroupToDecode() &&
      frame_dim_.xsize_upsampled * frame_dim_.ysize_upsampled > 90000000ull &&
      frame_dim_.ysize_groups > ippview_bands::retained &&
      frame_header_.encoding == FrameEncoding::kVarDCT &&
      frame_header_.upsampling == 1 && frame_header_.chroma_subsampling.Is444() &&
      !decoded_->IsJPEG() && !decoded_->metadata()->have_animation &&
      decoded_->metadata()->extra_channel_info.empty() &&
      progressive_detail_ == JxlProgressiveDetail::kFrames &&
      ac_global_sec != num && std::all_of(desired_num_ac_passes.begin(),
          desired_num_ac_passes.end(), [&](size_t n) { return n == frame_header_.passes.num_passes; });
  if (!HasDcGroupToDecode() && !finalized_dc_) {
    ippview_bands::Scope scope(bands);]=] source "${source}")
string(REPLACE [=[JXL_RETURN_IF_ERROR(RunOnPool(pool_, 0, ac_group_sec.size(),
                                  prepare_storage, process_group,
                                  "DecodeGroup"));]=] [=[
    const size_t step = bands ? frame_dim_.xsize_groups * ippview_bands::batch : ac_group_sec.size();
    size_t prepared = 0;
    const auto prepare = [&](size_t threads) -> Status {
      if (threads <= prepared) return true;
      prepared = threads;
      return prepare_storage(threads);
    };
    for (size_t g = 0; g < ac_group_sec.size(); g += step) {
      JXL_RETURN_IF_ERROR(RunOnPool(pool_, g, std::min(g + step, ac_group_sec.size()),
                                    prepare, process_group, "DecodeGroup"));
    }]=] source "${source}")

set(borders "${IPPVIEW_JXL_SOURCE}/lib/jxl/render_pipeline/low_memory_render_pipeline.cc")
file(SHA256 "${borders}" border_hash)
if(NOT border_hash STREQUAL "fe2442b46f2d91ecb21c23f713316f11fd2c7e33bf58080c472d22ee7f98e227")
    message(FATAL_ERROR "Review JPEG XL border storage against the updated pipeline.")
endif()
file(READ "${borders}" pipeline)
string(REPLACE "CopyImageTo(" "ippview_bands::copy(" pipeline "${pipeline}")
string(REPLACE "Rect horizontal = Rect(" [=[
    if (ippview_bands::rolling) {
      num_yborders = 2 * ippview_bands::retained;
      downsampled_ysize = GroupInputYSize(c) * ippview_bands::retained;
    }
    Rect horizontal = Rect(]=] pipeline "${pipeline}")
set(extra "${CMAKE_CURRENT_BINARY_DIR}/ippview_dec_borders.cc")
file(GENERATE OUTPUT "${extra}" CONTENT "${pipeline}")
set(generated "${CMAKE_CURRENT_BINARY_DIR}/ippview_dec_frame.cc")
file(GENERATE OUTPUT "${generated}" CONTENT "${source}")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${frame}" "${borders}")
set_source_files_properties("${generated}" "${extra}" PROPERTIES
    COMPILE_OPTIONS "/std:c++17;/FI${CMAKE_CURRENT_SOURCE_DIR}/src/imaging/jxl_bands.h"
    INCLUDE_DIRECTORIES "${IPPVIEW_JXL_SOURCE};${IPPVIEW_JXL_SOURCE}/third_party/highway;${IPPVIEW_JXL_SOURCE}/third_party/brotli/c/include"
    COMPILE_DEFINITIONS "JXL_INTERNAL_LIBRARY_BUILD;FJXL_ENABLE_AVX512=0;JPEGXL_ENABLE_SKCMS=1;JPEGXL_ENABLE_TRANSCODE_JPEG=1;JPEGXL_ENABLE_BOXES=1;_CRT_SECURE_NO_WARNINGS")
target_sources(ippview_codecs PRIVATE "${generated}" "${extra}")
