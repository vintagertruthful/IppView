#pragma once

#include "preferences.h"
#include "vision.h"
#include <functional>

namespace ippview {
bool editVisionSettings(HWND owner, Preferences& prefs, bool dark, bool highContrast);
void showQrResult(HWND owner, std::span<const VisionItem> codes, bool dark, bool highContrast,
                  const std::function<void(size_t)>& activeCode);
}
