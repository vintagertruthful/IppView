#pragma once

#include "image.h"

namespace ippview {

bool readTiffPreview(const DecodeRequest& request, const std::atomic<std::uint64_t>& latest, Image& image);
PixelBuffer readTiffRegion(const RegionRequest& request, const std::atomic<std::uint64_t>& latest);

#ifdef IPPVIEW_TIFF_BLOCKS
bool readTiffBlockPreview(const DecodeRequest& request, const std::atomic<std::uint64_t>& latest, Image& image);
PixelBuffer readTiffBlockRegion(const RegionRequest& request, const std::atomic<std::uint64_t>& latest);
#endif

} // namespace ippview
