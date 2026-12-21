#pragma once

#include "preferences.h"
#include <algorithm>
#include <dwmapi.h>
#include <functional>
#include <span>
#include <utility>

namespace ippview {

inline constexpr int chromeCornerDiameter = 8;
inline constexpr auto chromeWindowCorner = DWMWCP_ROUND;
namespace ui {
inline constexpr int body = 13, meta = 12, heading = 14, emptyTitle = 18, pageTitle = 18;
inline constexpr int button = 32, buttonDiameter = 12, panelDiameter = 16, dividerHeight = 16;
inline constexpr int windowCornerDiameter = 16;
inline constexpr COLORREF lightWindowOutline = RGB(200, 200, 200), darkWindowOutline = RGB(83, 86, 93);
inline constexpr int groupGap = 12, buttonGap = 2;
inline constexpr int bottomBarHeight = 48, bottomMargin = 14, barButton = 34, barGap = 3;
inline constexpr int barGroupGap = 13, barDivider = 17, barButtonDiameter = 14;
inline constexpr int captionMin = 32, captionControl = 46, captionAction = 40;
inline constexpr int sliderWidth = 126, percentWidth = 64;
inline constexpr int wide = 920, medium = 720, compact = 600;
inline constexpr int stripHeight = 111, navigatorWidth = 196, navigatorHeight = 160;
inline constexpr int menuRow = 32, menuCompactRow = 28, menuClassicRow = 22, menuSeparator = 9;
inline constexpr int menuWidth = 214, menuClassicWidth = 186;
inline constexpr int previewTileWidth = 96, previewTileHeight = 64, previewTileGap = 8;
inline constexpr int overlayOpacity = 222, overlayReveal = 60, overlayShift = 6, overlayDuration = 160;
inline constexpr unsigned overlayIdle = 1800, feedbackTime = 1200, editorFeedbackTime = 3000;
inline constexpr COLORREF closeHover = RGB(196, 43, 28), closePressed = RGB(173, 38, 24);
inline constexpr COLORREF white = RGB(255, 255, 255);
inline constexpr int evenPixels(int dip, UINT dpi) { return 2 * ((dip * dpi + 96) / 192); }
}

int preferredCornerDiameter(CornerTarget target);
void selectWindowCorners(const CornerPreferences& choices);
void initializeWindowChrome(HWND mainWindow, bool forceLegacy);
bool usesLegacyWindowChrome();
void setChromeWindowCorners(HWND window, bool rounded, CornerTarget target);
void setCompactChromeCorners(HWND window, bool rounded, COLORREF outline, COLORREF face);
void setChromeNonClientRendering(HWND window, bool native);
void compactChromeClient(RECT& client, int captionHeight = 0);
LRESULT compactChromeResizeHit(HWND window, POINT screen);
void paintChromeClientCorners(HWND window, HWND surface, HDC dc);
void paintChromeFrame(HWND window, COLORREF color, COLORREF outline);

struct ChromeSurface {
    HDC dc{};
    HBITMAP bitmap{};
    HGDIOBJ original{};
    int width{}, height{};
    BYTE* pixels{};

    ~ChromeSurface() { clear(); }

    void clear() {
        if (original) SelectObject(dc, original);
        if (bitmap) DeleteObject(bitmap);
        if (dc) DeleteDC(dc);
        dc = nullptr;
        bitmap = nullptr;
        original = nullptr;
        pixels = nullptr;
        width = height = 0;
    }

    bool resize(HDC screen, int w, int h) {
        if (w <= 0 || h <= 0) return false;
        // Reuse the allocated surface for nearby dimensions during live layout.
        constexpr int block = 128;
        w = (w + block - 1) / block * block;
        h = (h + block - 1) / block * block;
        if (bitmap && width == w && height == h) return true;
        clear();
        dc = CreateCompatibleDC(screen);
        BITMAPINFO format{};
        format.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        format.bmiHeader.biWidth = w;
        format.bmiHeader.biHeight = -h;
        format.bmiHeader.biPlanes = 1;
        format.bmiHeader.biBitCount = 32;
        void* bits{};
        bitmap = dc ? CreateDIBSection(screen, &format, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr;
        if (bitmap) original = SelectObject(dc, bitmap);
        if (!original || original == HGDI_ERROR) { original = nullptr; clear(); return false; }
        width = w;
        height = h;
        pixels = static_cast<BYTE*>(bits);
        return true;
    }

    void swap(ChromeSurface& other) {
        std::swap(dc, other.dc);
        std::swap(bitmap, other.bitmap);
        std::swap(original, other.original);
        std::swap(width, other.width);
        std::swap(height, other.height);
        std::swap(pixels, other.pixels);
    }
};

struct ChromeControlPlacement {
    HWND control{};
    RECT box{};
    bool visible{};
};
void placeChromeControls(HWND parent, std::span<const ChromeControlPlacement> controls, bool separatePaint);

enum class ChromeResize { Default, PrepareClip, ComposeFrame, PaintViewerFrame };
void showPreparedToolWindow(HWND window, bool highContrast, HWND initialFocus = nullptr);
void styleChromeWindow(HWND window, COLORREF chrome, bool dark, bool highContrast,
                       CornerTarget target, ChromeResize resize = ChromeResize::Default);
bool composingChromeResize(HWND window);
bool composeChromeResize(HWND window, HDC buffer, SIZE extent, const std::function<void(HDC, RECT)>& paintClient);
bool presentChromeResize(HWND window, HDC buffer, SIZE extent);
// Finish an opaque GDI surface with premultiplied antialiased corners. Stride is in pixels.
void prepareLayeredFrame(BYTE* pixels, int stride, SIZE size, int diameter, COLORREF outline);
bool presentLayeredChromeResize(HWND window, HDC buffer, BYTE* pixels, int stride, const RECT& bounds);
void endLayeredChromeResize(HWND window);
void styleUtilityDialog(HWND dialog, bool dark, bool highContrast, CornerTarget target);
void styleUtilityControls(HWND dialog, std::span<const int> darkEdits, std::span<const int> buttons);
void paintUtilityButton(const DRAWITEMSTRUCT& button, bool primary, bool dark);
INT_PTR utilityDialogColors(UINT message, WPARAM dc, bool dark, bool highContrast, bool error = false);

inline void centerChromeWindow(HWND window, HWND owner, int width, int height) {
    RECT anchor{};
    if (!GetWindowRect(owner, &anchor)) return;
    MONITORINFO monitor{sizeof(monitor)};
    if (!GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &monitor)) return;
    const auto& work = monitor.rcWork;
    const LONG w = std::min<LONG>(width, work.right - work.left);
    const LONG h = std::min<LONG>(height, work.bottom - work.top);
    SetWindowPos(window, nullptr, std::clamp((anchor.left + anchor.right - w) / 2, work.left, work.right - w),
                 std::clamp((anchor.top + anchor.bottom - h) / 2, work.top, work.bottom - h), w, h,
                 SWP_NOZORDER | SWP_NOACTIVATE);
}

struct ChromePalette {
    COLORREF chrome, canvas, text, subtle, border, hover, selected, accent, disabled, pressed, accentText, danger;
};

inline constexpr ChromePalette lightChrome{ui::white, themeCanvasColor(false), RGB(38, 48, 55),
    RGB(83, 101, 119), RGB(225, 231, 236), RGB(239, 242, 244), RGB(229, 241, 251), RGB(0, 106, 196),
    RGB(145, 145, 145), RGB(223, 226, 231), ui::white, RGB(162, 51, 51)};
inline constexpr ChromePalette darkChrome{RGB(34, 39, 43), themeCanvasColor(true), RGB(230, 233, 237),
    RGB(182, 195, 205), RGB(67, 74, 80), RGB(52, 60, 68), RGB(37, 62, 88), RGB(134, 200, 255),
    RGB(137, 137, 137), RGB(62, 62, 62), RGB(11, 37, 64), RGB(255, 170, 166)};

struct SettingsPalette {
    COLORREF surface, card, border, text, muted, hover, active, accent, sidebar;
};
inline constexpr SettingsPalette darkSettings{RGB(31,32,34), RGB(40,41,44), RGB(56,58,63), RGB(246,246,248),
    RGB(184,186,192), darkChrome.hover, darkChrome.selected, darkChrome.accent, RGB(27,28,30)};
inline constexpr SettingsPalette lightSettings{RGB(243,245,248), RGB(255,255,255), RGB(220,225,233), RGB(30,35,43),
    RGB(80,88,99), lightChrome.hover, lightChrome.selected, lightChrome.accent, RGB(235,238,243)};

inline ChromePalette chromePalette(bool dark, bool highContrast) {
    if (!highContrast) return dark ? darkChrome : lightChrome;
    return {GetSysColor(COLOR_WINDOW), GetSysColor(COLOR_WINDOW), GetSysColor(COLOR_WINDOWTEXT),
            GetSysColor(COLOR_GRAYTEXT), GetSysColor(COLOR_WINDOWTEXT), GetSysColor(COLOR_BTNFACE),
            GetSysColor(COLOR_HIGHLIGHT), GetSysColor(COLOR_HIGHLIGHTTEXT), GetSysColor(COLOR_GRAYTEXT),
            GetSysColor(COLOR_HIGHLIGHT), GetSysColor(COLOR_HIGHLIGHTTEXT), GetSysColor(COLOR_WINDOWTEXT)};
}

inline void fillChrome(HDC dc, const RECT& rect, COLORREF color) {
    SetDCBrushColor(dc, color);
    FillRect(dc, &rect, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}

inline constexpr unsigned roundedCoverageSamples = 16;
unsigned roundedCoverage(RECT rect, float radius, int x, int y);
void roundChrome(HDC dc, const RECT& rect, int diameter, COLORREF color, COLORREF outline);
inline bool hasKeyboardFocus(HWND control) {
    return GetFocus() == control && !(SendMessageW(control, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS);
}
inline COLORREF primaryButtonFace(HWND button, const ChromePalette& theme, bool highContrast) {
    if (highContrast) return theme.selected;
    const auto accent = theme.accent;
    if (!hasKeyboardFocus(button)) return accent;
    return RGB(GetRValue(accent) * 3 / 4, GetGValue(accent) * 3 / 4, GetBValue(accent) * 3 / 4);
}

inline void drawKeyboardFocus(HWND control, HDC dc, RECT box, COLORREF ink) {
    if (!hasKeyboardFocus(control) || !IsWindowEnabled(control)) return;
    // A short baseline stays inside rounded controls, including compact tool buttons.
    const LONG center = (box.left + box.right) / 2;
    const LONG span = std::min<LONG>((box.right - box.left) / 3, (box.bottom - box.top) / 4);
    fillChrome(dc, {center - span, box.bottom - 3, center + span, box.bottom - 1}, ink);
}

inline void drawSelectionMark(HDC dc, RECT box, int unit, COLORREF ink) {
    const LONG x = (box.left + box.right) / 2;
    fillChrome(dc, {x - 4 * unit, box.bottom - 4 * unit, x + 4 * unit, box.bottom - 2 * unit}, ink);
}

void drawLoadingRing(HDC dc, const RECT& rect, COLORREF color, float phase, float width);

} // namespace ippview
