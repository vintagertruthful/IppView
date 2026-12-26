#pragma once
#include "image.h"

namespace ippview {
void inspectPhotoshopPage(std::span<const std::uint8_t> header, RegionRequest& page);
bool readPhotoshop(const DecodeRequest& request, const std::atomic<std::uint64_t>& latest, Image& image,
                   std::span<const std::uint8_t> memory, std::optional<PixelAlpha> full);
RegionResult readPhotoshopRegion(const RegionRequest& request, const std::atomic<std::uint64_t>& latest);
} // namespace ippview
