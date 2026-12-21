#pragma once
#include "ocr_component_api.h"
#include "vision_http.h"

namespace ippview {
// Verified detector, recognizer and dictionary. Status 3 indicates an incompatible runtime.
int runPaddleOcr(const OcrPackage& models, std::span<const std::uint8_t> gray, int width, int height,
                 void* context, OcrEmit emit, OcrCancel cancel);
} // namespace ippview
