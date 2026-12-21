#pragma once
#include <windows.h>
#include <optional>

namespace ippview {
std::optional<COLORREF> pickEditorColor(HWND owner, COLORREF current, bool dark, bool highContrast);
}
