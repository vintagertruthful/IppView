#pragma once

#include <cstdint>

namespace ippview {
struct OcrWordView {
    const char* text;
    int left, top, right, bottom;
    bool newLine;
};
using OcrEmit = bool (*)(void*, const OcrWordView&);
using OcrCancel = bool (*)(void*);
// Caller owns input, results and context. The component never returns allocated memory.
using RunOfflineOcr = int (*)(const std::uint8_t*, int, int, bool, void*, OcrEmit, OcrCancel);
inline constexpr char offlineOcrExport[] = "IppViewRecognizeTextV1";
} // namespace ippview
