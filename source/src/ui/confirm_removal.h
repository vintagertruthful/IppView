#pragma once

#include <windows.h>

namespace ippview {

// All three labels are localized by the caller. Only an explicit action confirms.
bool confirmRemoval(HWND owner, bool dark, bool highContrast,
                    const wchar_t* title, const wchar_t* prompt, const wchar_t* action);

bool confirmUpdate(HWND owner, bool dark, bool highContrast, bool portable);

} // namespace ippview
