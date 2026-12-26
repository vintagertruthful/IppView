#pragma once
#include "ocr_component_api.h"
#include <span>
#include <vector>

namespace ippview {
using OcrPackage = std::vector<std::vector<char>>;
// Verified detector, recognizer and dictionary. Status 3 indicates an incompatible runtime.
int runPaddleOcr(const OcrPackage& models, std::span<const std::uint8_t> gray, int width, int height,
                 void* context, OcrEmit emit, OcrCancel cancel);
} // namespace ippview
