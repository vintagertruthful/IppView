#pragma once

#include "image.h"

namespace ippview {

inline constexpr bool isJpeg2000Extension(std::wstring_view ext) {
    return ext == L".jp2" || ext == L".jpf" || ext == L".j2k" || ext == L".j2c" || ext == L".jpc";
}

std::span<const std::wstring_view> compatibleImageExtensions();
bool readCompatiblePicture(std::wstring_view extension, const DecodeRequest& request,
                           const std::atomic<std::uint64_t>& latest, DecodeResult& result,
                           std::span<const std::uint8_t> memory, std::optional<PixelAlpha> full = {});

} // namespace ippview
