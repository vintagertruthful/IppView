#pragma once

#include <windows.h>

namespace ippview {

void forceWindows10Baseline();
bool windows10BaselineForced();
bool usesLegacyDpi();

UINT systemDpi();
UINT windowDpi(HWND window);
int systemMetricAtDpi(int index, UINT dpi);
bool adjustWindowForDpi(RECT& rect, DWORD style, DWORD exStyle, UINT dpi);
bool menuFontAtDpi(LOGFONTW& font, UINT dpi);

} // namespace ippview
