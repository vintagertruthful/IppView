#pragma once
#include "image.h"

namespace ippview {
bool readPhotoshop(const DecodeRequest& request, const std::atomic<std::uint64_t>& latest, Image& image,
                   std::span<const std::uint8_t> memory, std::optional<PixelAlpha> full);
} // namespace ippview
