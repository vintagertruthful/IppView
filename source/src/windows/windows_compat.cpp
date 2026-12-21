#include "windows_compat.h"

#include <shellscalingapi.h>

namespace ippview {
namespace {

#ifdef IPPVIEW_WIN10_EDITION
constexpr bool win10Edition = true;
#else
constexpr bool win10Edition = false;
#endif
bool forceBaseline = win10Edition;

struct DpiFunctions {
    decltype(&GetDpiForSystem) system{};
    decltype(&GetDpiForWindow) window{};
    decltype(&GetSystemMetricsForDpi) metric{};
    decltype(&AdjustWindowRectExForDpi) adjust{};
    decltype(&SystemParametersInfoForDpi) info{};
};

const DpiFunctions& modernDpi() {
    static const DpiFunctions functions = []() -> DpiFunctions {
        if (forceBaseline) return {};
        const auto user = GetModuleHandleW(L"user32.dll");
        if (!user) return {};
        return {
            reinterpret_cast<decltype(DpiFunctions::system)>(GetProcAddress(user, "GetDpiForSystem")),
            reinterpret_cast<decltype(DpiFunctions::window)>(GetProcAddress(user, "GetDpiForWindow")),
            reinterpret_cast<decltype(DpiFunctions::metric)>(GetProcAddress(user, "GetSystemMetricsForDpi")),
            reinterpret_cast<decltype(DpiFunctions::adjust)>(GetProcAddress(user, "AdjustWindowRectExForDpi")),
            reinterpret_cast<decltype(DpiFunctions::info)>(GetProcAddress(user, "SystemParametersInfoForDpi"))
        };
    }();
    return functions;
}

} // namespace

void forceWindows10Baseline() { forceBaseline = true; }
bool windows10BaselineForced() { return forceBaseline; }
bool usesLegacyDpi() { return !modernDpi().window; }

UINT systemDpi() {
    if (const auto read = modernDpi().system) return read();
    const HDC screen = GetDC(nullptr);
    if (!screen) return USER_DEFAULT_SCREEN_DPI;
    const int dpi = GetDeviceCaps(screen, LOGPIXELSX);
    ReleaseDC(nullptr, screen);
    return dpi > 0 ? static_cast<UINT>(dpi) : USER_DEFAULT_SCREEN_DPI;
}

UINT windowDpi(HWND window) {
    if (const auto read = modernDpi().window) {
        if (const UINT dpi = read(window)) return dpi;
    }
    const HMONITOR monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONULL);
    UINT x{}, y{};
    if (monitor && SUCCEEDED(GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &x, &y)) && x) return x;
    return systemDpi();
}

int systemMetricAtDpi(int index, UINT dpi) {
    if (const auto read = modernDpi().metric) return read(index, dpi);
    return MulDiv(GetSystemMetrics(index), dpi, systemDpi());
}

bool adjustWindowForDpi(RECT& rect, DWORD style, DWORD exStyle, UINT dpi) {
    if (const auto adjust = modernDpi().adjust) return adjust(&rect, style, FALSE, exStyle, dpi);
    // Before 1607 the system draws an owned window's non-client frame at system DPI.
    return AdjustWindowRectEx(&rect, style, FALSE, exStyle) != FALSE;
}

bool menuFontAtDpi(LOGFONTW& font, UINT dpi) {
    NONCLIENTMETRICSW metrics{sizeof(metrics)};
    if (const auto read = modernDpi().info;
        read && read(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0, dpi)) {
        font = metrics.lfMenuFont;
        return true;
    }
    if (!SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0)) return false;
    font = metrics.lfMenuFont;
    const UINT base = systemDpi();
    font.lfHeight = MulDiv(font.lfHeight, dpi, base);
    font.lfWidth = MulDiv(font.lfWidth, dpi, base);
    return true;
}

} // namespace ippview
