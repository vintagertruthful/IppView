#pragma once

#include "image.h"
#include <functional>

namespace ippview {

using FillRows = std::function<bool(unsigned first, unsigned count, std::uint8_t* output)>;
std::shared_ptr<const NativeRows> makeRawRows(unsigned width, unsigned height, unsigned orientation,
                                             FileRevision revision, const FillRows& fill);
std::shared_ptr<const NativeRows> makeJxlRows(unsigned width, unsigned height, bool autoExif,
                                             FileRevision revision);

PixelBuffer readNativeRegion(const RegionRequest& request, const std::atomic<std::uint64_t>& latest,
                             PixelAlpha alpha = PixelAlpha::Premultiplied);

#ifdef IPPVIEW_JXL
// Only during the initial decode, before the snapshot is published.
HANDLE beginJxlCache(const NativeRows& rows) noexcept;
void finishJxlCache(const NativeRows& rows, bool complete, std::vector<std::uint8_t> profile);

bool storeJxlRows(const RegionRequest& request, const std::atomic<std::uint64_t>& latest,
                  bool autoExif, HANDLE file, std::vector<std::uint8_t>& profile);
#endif

} // namespace ippview
