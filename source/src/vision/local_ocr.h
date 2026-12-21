#pragma once
#include "vision.h"
#include "ocr_component_api.h"

namespace ippview {
inline constexpr std::string_view ippOcrHash = "487bb2b0da055491a2fd3b908577138d2e5d91d940d51aa59407ac2b837546c8";
inline constexpr std::string_view localOcrHash = "9d7b1b9a5434ec264c993f05e8a152258488433301b85b5b5cee79d35a40b872";
std::vector<char> verifiedOcrPackage(const std::filesystem::path& path);
int runLocalOcr(const VisionRequest& request, const PixelBuffer& input, void* context, OcrEmit emit, OcrCancel cancel);
}
