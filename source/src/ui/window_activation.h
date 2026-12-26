#pragma once

#include <windows.h>

namespace ippview {

// During an activation transition Windows can report no foreground window.
// Only in that gap use this UI thread's active window. Never override another app.
inline HWND foregroundOrActiveWindow() {
    const auto foreground = GetForegroundWindow();
    return foreground ? foreground : GetActiveWindow();
}

} // namespace ippview
