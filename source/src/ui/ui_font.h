#pragma once

#include <windows.h>
#include <string_view>

namespace ippview {

enum class UiWeight { Regular, Medium, Semibold, Bold };
HFONT createUiFont(int pixelHeight, UiWeight weight = UiWeight::Regular, BYTE quality = CLEARTYPE_NATURAL_QUALITY);
void drawUiTextOnSurface(HDC dc, HFONT font, RECT box, std::wstring_view value, COLORREF ink, COLORREF background, UINT flags);

} // namespace ippview
