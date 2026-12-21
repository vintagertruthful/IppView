#pragma once

#include "ocr_component_api.h"
#include <windows.h>
#include <filesystem>

namespace ippview {

// Borrow the verified module and tightly packed grayscale pixels until return.
// Returns 0 on success, 1 on failure and 2 on cancellation.
int runTesseract(HMODULE module, const std::filesystem::path& directory, const std::uint8_t* pixels,
                 int width, int height, bool chinese, void* context, OcrEmit emit, OcrCancel cancel);

} // namespace ippview
