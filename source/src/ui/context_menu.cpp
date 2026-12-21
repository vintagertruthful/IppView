#include "windows_compat.h"
#include "localization.h"
#include "context_menu.h"

#include "chrome_glyph.h"
#include "chrome_theme.h"
#include "menu_diagnostics.h"
#include "shortcuts.h"
#include "ui_font.h"
#include <commctrl.h>
#include <dwmapi.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <string_view>

namespace ippview {
namespace {

thread_local StyledContextMenu* trackedMenu{};

constexpr wchar_t popupClass[] = L"#32768";
constexpr UINT_PTR firstFrameTimer = 0x4950;
constexpr UINT presentMenuFrame = WM_APP + 0x54;

std::optional<Glyph> commandIcon(UINT command, std::wstring_view label, bool modernRoot) {
    switch (command) {
    case 0:
        if (label == tr(L"识图")) return Glyph::Recognition;
        if (label == tr(L"更多")) return Glyph::Overflow;
        break;
    case LongImageReading: return Glyph::LongImageEnter;
    case WebtoonReading: return Glyph::Webtoon;
    case InspectPixel: return Glyph::Palette;
    case TogglePick: return Glyph::Bookmark;
    case ComparePin: return Glyph::Compare;
    case ScanQr: return Glyph::QrCode;
    case RecognizeText: return Glyph::OcrText;
    case RecognizeRegion: return Glyph::Crop;
    case CompressPicture: return Glyph::Compress;
    case SwitchRawJpeg: return Glyph::Swap;
    case ForgetImage: case ForgetChapter: case ClearReadingProgress: return Glyph::Delete;
    default: break;
    }
    if (!modernRoot) return {};
    switch (command) {
    case Open: return Glyph::OpenFile;
    case PastePicture: return Glyph::Clipboard;
    case ImageInfo: return Glyph::Info;
    case EditPicture: return Glyph::Pen;
    case CopyPicture: case CopyOriginal: return Glyph::Copy;
    case DeletePicture: return Glyph::Delete;
    case PrintPicture: return Glyph::Print;
    case ShareWithWindows: return Glyph::Share;
    case ToggleThumbnails: return Glyph::Thumbnails;
    case RotateLeft: return Glyph::RotateLeft;
    case RotateRight: return Glyph::RotateRight;
    case Options: return Glyph::Settings;
    case Exit: return Glyph::Close;
    default: break;
    }
    if (label == tr(L"复制")) return Glyph::Copy;
    if (label == tr(L"文件")) return Glyph::Document;
    if (label == tr(L"输出")) return Glyph::Share;
    if (label == tr(L"查看与变换")) return Glyph::Picture;
    if (label == tr(L"对比图片")) return Glyph::Compare;
    if (label == tr(L"挑图")) return Glyph::Bookmark;
    if (label == tr(L"阅读进度")) return Glyph::ReadingPosition;
    if (label == tr(L"窗口")) return Glyph::Maximize;
    if (label == tr(L"导航器")) return Glyph::Navigator;
    if (label == tr(L"主题")) return Glyph::Theme;
    if (label == tr(L"RAW 显示方式")) return Glyph::Picture;
    return {};
}

bool clientInWindow(HWND window, RECT& bounds, RECT& client) {
    POINT origin{};
    if (!GetWindowRect(window, &bounds) || !GetClientRect(window, &client) ||
        !ClientToScreen(window, &origin) || IsRectEmpty(&client)) return false;
    OffsetRect(&client, origin.x - bounds.left, origin.y - bounds.top);
    return true;
}

HRESULT suppressPopupFrame(HWND window) {
    if (!usesLegacyWindowChrome()) {
        const COLORREF border = DWMWA_COLOR_NONE;
        DwmSetWindowAttribute(window, DWMWA_BORDER_COLOR, &border, sizeof(border));
    }
    const auto policy = DWMNCRP_DISABLED;
    const HRESULT result = DwmSetWindowAttribute(window, DWMWA_NCRENDERING_POLICY, &policy, sizeof(policy));
    menuDiagnostic("popup legacy frame hwnd=%p result=0x%08lx", static_cast<void*>(window),
                   static_cast<unsigned long>(result));
    return result;
}

void restorePopupFrame(HWND window) {
    const auto policy = DWMNCRP_USEWINDOWSTYLE;
    DwmSetWindowAttribute(window, DWMWA_NCRENDERING_POLICY, &policy, sizeof(policy));
    if (!usesLegacyWindowChrome()) {
        const COLORREF border = DWMWA_COLOR_DEFAULT;
        DwmSetWindowAttribute(window, DWMWA_BORDER_COLOR, &border, sizeof(border));
    }
}

bool paintPopupBorder(HWND window, COLORREF color) {
    RECT bounds{}, client{};
    if (!clientInWindow(window, bounds, client)) return false;
    OffsetRect(&bounds, -bounds.left, -bounds.top);
    const auto dc = GetWindowDC(window);
    if (!dc) return false;
    const auto brush = CreateSolidBrush(color);
    const bool painted = brush &&
        ExcludeClipRect(dc, client.left, client.top, client.right, client.bottom) != ERROR &&
        FillRect(dc, &bounds, brush);
    if (brush) DeleteObject(brush);
    ReleaseDC(window, dc);
    return painted;
}

unsigned roundedCoverage(int x, int y, int width, int height, int radius) {
    if (x < 0 || y < 0 || x >= width || y >= height) return 0;
    const int dx = radius - 1 - std::min(x, width - 1 - x);
    const int dy = radius - 1 - std::min(y, height - 1 - y);
    if (dx < 0 || dy < 0) return 255;
    unsigned hits = 0;
    for (int sy = 1; sy < 8; sy += 2) {
        for (int sx = 1; sx < 8; sx += 2) {
            const int px = dx * 8 + sx, py = dy * 8 + sy;
            hits += px * px + py * py <= radius * radius * 64;
        }
    }
    return (hits * 255 + 8) / 16;
}

bool roundNativePopup(HWND window, int diameter) {
    RECT bounds{}, client{};
    if (!clientInWindow(window, bounds, client)) return false;
    OffsetRect(&bounds, -bounds.left, -bounds.top);
    InflateRect(&client, 1, 1);
    IntersectRect(&client, &client, &bounds);
    const int width = client.right - client.left, height = client.bottom - client.top;
    if (width <= 0 || height <= 0) return false;
    const int radius = std::min({diameter / 2, width / 2, height / 2});
    const auto shape = CreateRectRgn(client.left, client.top + radius, client.right, client.bottom - radius);
    const auto band = CreateRectRgn(0, 0, 0, 0);
    if (!shape || !band) {
        if (shape) DeleteObject(shape);
        if (band) DeleteObject(band);
        return false;
    }
    // The independent layered shadow supplies the partially covered pixels.
    for (int y = 0; y < radius; ++y) {
        int inset = 0;
        while (inset < radius && roundedCoverage(inset, y, width, height, radius) != 255) ++inset;
        SetRectRgn(band, client.left + inset, client.top + y, client.right - inset, client.top + y + 1);
        CombineRgn(shape, shape, band, RGN_OR);
        SetRectRgn(band, client.left + inset, client.bottom - y - 1, client.right - inset, client.bottom - y);
        CombineRgn(shape, shape, band, RGN_OR);
    }
    DeleteObject(band);
    if (const auto previous = CreateRectRgn(0, 0, 0, 0)) {
        const bool unchanged = GetWindowRgn(window, previous) != ERROR && EqualRgn(shape, previous);
        DeleteObject(previous);
        if (unchanged) {
            DeleteObject(shape);
            return true;
        }
    }
    if (SetWindowRgn(window, shape, FALSE)) return true;
    DeleteObject(shape);
    return false;
}

} // namespace

StyledContextMenu::Surface::~Surface() {
    if (originalBitmap) SelectObject(surface, originalBitmap);
    if (bitmap) DeleteObject(bitmap);
    if (surface) DeleteDC(surface);
}

bool StyledContextMenu::Surface::resize(SIZE next) {
    if (bitmap && size.cx == next.cx && size.cy == next.cy) return true;
    if (next.cx <= 0 || next.cy <= 0 || static_cast<std::uint64_t>(next.cx) * next.cy > 8'000'000) return false;
    if (!surface) surface = CreateCompatibleDC(nullptr);
    if (!surface) return false;
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = next.cx;
    info.bmiHeader.biHeight = -next.cy;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    void* data{};
    const auto replacement = CreateDIBSection(surface, &info, DIB_RGB_COLORS, &data, nullptr, 0);
    if (!replacement) return false;
    const auto previous = SelectObject(surface, replacement);
    if (!bitmap) originalBitmap = previous;
    else DeleteObject(bitmap);
    bitmap = replacement;
    pixels = static_cast<std::uint32_t*>(data);
    size = next;
    return true;
}

StyledContextMenu::Shadow::~Shadow() {
    if (window) DestroyWindow(window);
}

StyledContextMenu::StyledContextMenu(HWND owner, HMENU menu, bool modern, bool dark, UINT dpi)
    : modern_(modern), dpi_(dpi ? dpi : 96), root_(menu),
      surface_(dark ? RGB(48, 48, 50) : RGB(255, 255, 255)),
      nestedSurface_(dark ? RGB(58, 58, 61) : RGB(246, 247, 250)),
      text_(dark ? RGB(250, 250, 250) : RGB(27, 27, 27)),
      muted_(dark ? RGB(192, 192, 192) : RGB(90, 90, 90)),
      disabled_(dark ? RGB(159, 159, 159) : RGB(118, 118, 118)),
      hover_(dark ? RGB(63, 63, 63) : RGB(234, 234, 234)),
      nestedHover_(dark ? RGB(76, 76, 80) : RGB(230, 233, 239)),
      divider_(dark ? RGB(69, 69, 69) : RGB(224, 224, 224)),
      border_(dark ? RGB(33, 33, 35) : RGB(202, 205, 211)) {
    const auto palette = chromePalette(dark, false);
    if (modern_) {
        surface_ = palette.chrome;
        hover_ = palette.selected;
        text_ = palette.text;
        muted_ = palette.subtle;
        divider_ = palette.border;
    }
    accent_ = palette.accent;
    danger_ = palette.danger;
    MONITORINFO monitor{sizeof(monitor)};
    if (GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &monitor))
        compact_ = monitor.rcWork.bottom - monitor.rcWork.top < dip(560);
    background_ = CreateSolidBrush(surface_);
    nestedBackground_ = CreateSolidBrush(nestedSurface_);
    if (modern_) {
        font_ = createUiFont(dip(ui::body), UiWeight::Regular, ANTIALIASED_QUALITY);
    } else {
        LOGFONTW font{};
        if (menuFontAtDpi(font, dpi_)) {
            font.lfQuality = ANTIALIASED_QUALITY;
            font_ = CreateFontIndirectW(&font);
        }
        if (!font_)
            font_ = CreateFontW(-dip(14), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    }
    LOGFONTW raster{};
    if (font_ && GetObjectW(font_, sizeof(raster), &raster)) {
        raster.lfQuality = CLEARTYPE_QUALITY;
        rasterFont_ = CreateFontIndirectW(&raster);
    }
    if (background_ && font_) {
        if (const auto dc = GetDC(owner)) {
            const auto previous = SelectObject(dc, rasterFont_ ? rasterFont_ : font_);
            style(menu, dc);
            SelectObject(dc, previous);
            ReleaseDC(owner, dc);
        }
    }
}

int StyledContextMenu::cornerDiameter() const { return dip(preferredCornerDiameter(CornerTarget::ContextMenu)); }

StyledContextMenu::~StyledContextMenu() {
    if (hook_) {
        UnhookWindowsHookEx(hook_);
        trackedMenu = nullptr;
    }
    for (const auto& submenu : submenus_) {
        RemoveWindowSubclass(submenu.window, submenuProc, 1);
        restorePopupFrame(submenu.window);
        SetWindowRgn(submenu.window, nullptr, FALSE);
    }
    submenus_.clear();
    for (const auto& popup : popups_) {
        KillTimer(popup.window, firstFrameTimer);
        RemoveWindowSubclass(popup.window, popupProc, 1);
        restorePopupFrame(popup.window);
        if (popup.layered) SetWindowLongPtrW(popup.window, GWL_EXSTYLE, popup.originalStyle);
        else SetWindowRgn(popup.window, nullptr, FALSE);
    }
    if (shadowClassWindow_) {
        if (nativeClassShadowDisabled_) {
            const auto style = GetClassLongPtrW(shadowClassWindow_, GCL_STYLE);
            SetClassLongPtrW(shadowClassWindow_, GCL_STYLE, style | CS_DROPSHADOW);
        }
        DestroyWindow(shadowClassWindow_);
    }
    if (rasterFont_) DeleteObject(rasterFont_);
    if (font_) DeleteObject(font_);
    if (background_) DeleteObject(background_);
    if (nestedBackground_) DeleteObject(nestedBackground_);
}

bool StyledContextMenu::beginTracking() {
    if (rows_.empty() || trackedMenu) return false;
    hook_ = SetWindowsHookExW(WH_CALLWNDPROC, beforePopup, nullptr, GetCurrentThreadId());
    if (!hook_) {
        menuDiagnostic("hook install failed error=%lu", GetLastError());
        return false;
    }
    trackedMenu = this;
    // USER32's class shadow is independent of the DWM border. Hold a hidden window from this
    // process's menu class so the class style can be restored even after the visible menus close.
    shadowClassWindow_ = CreateWindowExW(0, popupClass, nullptr, WS_POPUP, 0, 0, 0, 0,
                                       nullptr, nullptr, nullptr, nullptr);
    if (shadowClassWindow_) {
        const auto style = GetClassLongPtrW(shadowClassWindow_, GCL_STYLE);
        if (style & CS_DROPSHADOW)
            nativeClassShadowDisabled_ = SetClassLongPtrW(shadowClassWindow_, GCL_STYLE, style & ~CS_DROPSHADOW) != 0;
        customShadow_ = (GetClassLongPtrW(shadowClassWindow_, GCL_STYLE) & CS_DROPSHADOW) == 0;
        menuDiagnostic("menu class shadow style=0x%08lx disabled=%d",
                       static_cast<unsigned long>(style), nativeClassShadowDisabled_);
    } else menuDiagnostic("menu class shadow window creation failed error=%lu", GetLastError());
    return true;
}

LRESULT CALLBACK StyledContextMenu::beforePopup(int code, WPARAM wp, LPARAM lp) {
    if (code == HC_ACTION && trackedMenu) {
        const auto& message = *reinterpret_cast<const CWPSTRUCT*>(lp);
        if ((message.message == WM_WINDOWPOSCHANGING &&
             (reinterpret_cast<const WINDOWPOS*>(message.lParam)->flags & SWP_SHOWWINDOW)) ||
            (message.message == WM_SHOWWINDOW && message.wParam)) {
            trackedMenu->preparePopup(message.hwnd);
        }
        if (message.message == WM_WINDOWPOSCHANGED && menuDiagnosticsActive()) {
            const auto& position = *reinterpret_cast<const WINDOWPOS*>(message.lParam);
            if (position.flags & (SWP_SHOWWINDOW | SWP_HIDEWINDOW)) {
                wchar_t name[16]{};
                if (GetClassNameW(message.hwnd, name, static_cast<int>(std::size(name))) &&
                    std::wstring_view(name) == popupClass) {
                    RECT bounds{};
                    GetWindowRect(message.hwnd, &bounds);
                    MENUBARINFO info{sizeof(info)};
                    GetMenuBarInfo(message.hwnd, OBJID_CLIENT, 0, &info);
                    MONITORINFO monitor{sizeof(monitor)};
                    RECT intersection{};
                    const bool inWorkArea = GetMonitorInfoW(
                        MonitorFromRect(&bounds, MONITOR_DEFAULTTONULL), &monitor) &&
                        IntersectRect(&intersection, &bounds, &monitor.rcWork);
                    menuDiagnostic("popup position hwnd=%p menu=%p visible=%d flags=0x%x ex_style=0x%08lx "
                                   "x=%ld y=%ld width=%ld height=%ld in_work_area=%d dpi=%u",
                                   static_cast<void*>(message.hwnd), static_cast<void*>(info.hMenu),
                                   IsWindowVisible(message.hwnd), position.flags,
                                   static_cast<unsigned long>(GetWindowLongPtrW(message.hwnd, GWL_EXSTYLE)),
                                   bounds.left, bounds.top, bounds.right - bounds.left, bounds.bottom - bounds.top,
                                   inWorkArea, windowDpi(message.hwnd));
                }
            }
        }
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

void StyledContextMenu::preparePopup(HWND window) {
    wchar_t name[16]{};
    if (!GetClassNameW(window, name, static_cast<int>(std::size(name))) ||
        std::wstring_view(name) != popupClass ||
        std::ranges::find(popups_, window, &Popup::window) != popups_.end()) return;
    // Keep cascading popups on the native paint path. Their show/paint sequence can differ
    // from the root, and a layered child can stay transparent even while Windows tracks it.
    MENUBARINFO info{sizeof(info)};
    if ((rootWindow_ && rootWindow_ != window) ||
        (GetMenuBarInfo(window, OBJID_CLIENT, 0, &info) && info.hMenu && info.hMenu != root_)) {
        if (std::ranges::find(submenus_, window, &Submenu::window) != submenus_.end()) return;
        auto& submenu = submenus_.emplace_back();
        submenu.window = window;
        const bool themedBorder = SetWindowSubclass(window, submenuProc, 1, reinterpret_cast<DWORD_PTR>(this));
        bool rounded = false;
        if (themedBorder) {
            const HRESULT frame = suppressPopupFrame(window);
            if (FAILED(frame)) customShadow_ = false;
            rounded = roundNativePopup(window, cornerDiameter());
        } else submenus_.pop_back();
        menuDiagnostic("submenu native hwnd=%p themed_border=%d rounded_before_show=%d",
                       static_cast<void*>(window), themedBorder, rounded);
        return;
    }
    rootWindow_ = window;
    auto& popup = popups_.emplace_back();
    popup.window = window;
    popup.originalStyle = GetWindowLongPtrW(window, GWL_EXSTYLE);
    if (!SetWindowSubclass(window, popupProc, 1, reinterpret_cast<DWORD_PTR>(this))) {
        menuDiagnostic("root subclass failed error=%lu", GetLastError());
        popups_.pop_back();
        return;
    }
    const auto nativeBorder = suppressPopupFrame(window);
    if (FAILED(nativeBorder)) customShadow_ = false;
    if (!customShadow_) {
        menuDiagnostic("root path=clipped system_frame=1");
        clipFallback(popup);
        return;
    }
    // Leave the popup transparent until a complete client frame is ready.
    SetLastError(ERROR_SUCCESS);
    popup.layered = SetWindowLongPtrW(window, GWL_EXSTYLE, popup.originalStyle | WS_EX_LAYERED) ||
        GetLastError() == ERROR_SUCCESS;
    const DWORD styleError = popup.layered ? 0 : GetLastError();
    menuDiagnostic("root hwnd=%p layered=%d error=%lu dwm_border_result=0x%08lx",
                   static_cast<void*>(window), popup.layered, styleError, static_cast<unsigned long>(nativeBorder));
    if (popup.layered) {
        const bool queued = PostMessageW(window, presentMenuFrame, 0, 0) != FALSE;
        const bool timer = SetTimer(window, firstFrameTimer, 100, nullptr) != 0;
        if (!queued && !timer) {
            menuDiagnostic("root first-frame scheduling failed");
            clipFallback(popup);
        }
    } else clipFallback(popup);
}

void StyledContextMenu::showNativeShadow(Shadow& shadow, HWND popup, COLORREF color) {
    RECT panel{}, bounds{};
    if (GetWindowRgnBox(popup, &panel) == ERROR || IsRectEmpty(&panel) || !GetWindowRect(popup, &bounds)) {
        if (shadow.window) ShowWindow(shadow.window, SW_HIDE);
        return;
    }
    OffsetRect(&panel, bounds.left, bounds.top);
    showShadow(shadow, popup, panel, color);
}

void StyledContextMenu::showShadow(Shadow& shadow, HWND popup, const RECT& panel, std::optional<COLORREF> fringe) {
    if (!customShadow_) {
        if (shadow.window) ShowWindow(shadow.window, SW_HIDE);
        return;
    }
    if (shadow.window && IsWindowVisible(shadow.window) && EqualRect(&panel, &shadow.panel) &&
        shadow.fringe == fringe.has_value()) return;

    const int spread = std::max(1, dip(7));
    const int drop = dip(2);
    const int width = panel.right - panel.left;
    const int height = panel.bottom - panel.top;
    const int radius = std::min({cornerDiameter() / 2, width / 2, height / 2});
    Surface bitmap;
    if (!bitmap.resize({width + 2 * spread, height + 2 * spread + drop})) {
        if (shadow.window) ShowWindow(shadow.window, SW_HIDE);
        return;
    }
    for (LONG y = 0; y < bitmap.size.cy; ++y) {
        auto* row = bitmap.pixels + static_cast<size_t>(y) * bitmap.size.cx;
        const float panelY = y + 0.5f - spread - drop;
        const float dy = std::max({radius - panelY, panelY - (height - radius), 0.0f});
        for (LONG x = 0; x < bitmap.size.cx; ++x) {
            const unsigned edge = roundedCoverage(x - spread, y - spread, width, height, radius);
            if (edge == 255) { row[x] = 0; continue; }
            const float panelX = x + 0.5f - spread;
            const float dx = std::max({radius - panelX, panelX - (width - radius), 0.0f});
            const float coverage = std::clamp(1.0f - (std::hypot(dx, dy) - radius) / spread, 0.0f, 1.0f);
            const auto shade = static_cast<unsigned>(std::lround(41 * coverage * coverage));
            const unsigned alpha = fringe ? edge : 0;
            const auto opacity = alpha + (shade * (255 - alpha) + 127) / 255;
            const auto channel = [alpha](unsigned value) { return (value * alpha + 127) / 255; };
            row[x] = (opacity << 24) | (alpha ? (channel(GetRValue(*fringe)) << 16) |
                (channel(GetGValue(*fringe)) << 8) | channel(GetBValue(*fringe)) : 0);
        }
    }
    if (!shadow.window)
        shadow.window = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
                                         L"Static", L"IppView.MenuShadow", WS_POPUP, 0, 0, 0, 0,
                                         nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!shadow.window) return;
    POINT target{panel.left - spread, panel.top - spread}, source{};
    BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    const bool shown = UpdateLayeredWindow(shadow.window, nullptr, &target, &bitmap.size, bitmap.surface, &source,
                                          0, &blend, ULW_ALPHA) &&
        SetWindowPos(shadow.window, popup, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    if (shown) { shadow.panel = panel; shadow.fringe = fringe.has_value(); }
    else ShowWindow(shadow.window, SW_HIDE);
    menuDiagnostic("menu shadow hwnd=%p shown=%d", static_cast<void*>(popup), shown);
}

LRESULT CALLBACK StyledContextMenu::submenuProc(HWND window, UINT message, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data) {
    auto* self = reinterpret_cast<StyledContextMenu*>(data);
    if (message == WM_NCPAINT && paintPopupBorder(window, self->nestedSurface_)) return 0;
    const auto flags = message == WM_WINDOWPOSCHANGED ? reinterpret_cast<const WINDOWPOS*>(lp)->flags
                                                     : SWP_NOMOVE | SWP_NOSIZE;
    if (message == WM_NCDESTROY || (flags & SWP_HIDEWINDOW)) {
        RemoveWindowSubclass(window, submenuProc, id);
        self->submenus_.remove_if([window](const auto& entry) { return entry.window == window; });
        if (message != WM_NCDESTROY) {
            restorePopupFrame(window);
            SetWindowRgn(window, nullptr, FALSE);
        }
    } else if (message == WM_WINDOWPOSCHANGED && IsWindowVisible(window) &&
               ((flags & SWP_SHOWWINDOW) || !(flags & SWP_NOMOVE) || !(flags & SWP_NOSIZE))) {
        if ((flags & SWP_SHOWWINDOW) || !(flags & SWP_NOSIZE)) roundNativePopup(window, self->cornerDiameter());
        const auto submenu = std::ranges::find(self->submenus_, window, &Submenu::window);
        if (submenu != self->submenus_.end()) self->showNativeShadow(submenu->shadow, window, self->nestedSurface_);
    }
    return DefSubclassProc(window, message, wp, lp);
}

void StyledContextMenu::clipFallback(Popup& popup) {
    menuDiagnostic("root repaint fallback hwnd=%p", static_cast<void*>(popup.window));
    KillTimer(popup.window, firstFrameTimer);
    roundNativePopup(popup.window, cornerDiameter());
    if (popup.layered) {
        popup.layered = false;
        SetWindowLongPtrW(popup.window, GWL_EXSTYLE, popup.originalStyle & ~static_cast<LONG_PTR>(WS_EX_LAYERED));
    }
    RedrawWindow(popup.window, nullptr, nullptr, RDW_INVALIDATE | RDW_FRAME | RDW_UPDATENOW);
    if (IsWindowVisible(popup.window)) showNativeShadow(popup.shadow, popup.window, surface_);
}

void StyledContextMenu::updatePopups() {
    if (presenting_) return;
    for (auto& popup : popups_) {
        if (!popup.dirty || !IsWindowVisible(popup.window)) continue;
        popup.dirty = false;
        if (popup.layered) presentPopup(popup);
    }
}

void StyledContextMenu::presentPopup(Popup& popup) {
    RECT bounds{}, client{};
    MENUBARINFO native{sizeof(native)};
    if (!clientInWindow(popup.window, bounds, client)) {
        menuDiagnostic("root geometry unavailable");
        clipFallback(popup);
        return;
    }
    if (!GetMenuBarInfo(popup.window, OBJID_CLIENT, 0, &native) || !native.hMenu) {
        menuDiagnostic("root menu info unavailable");
        clipFallback(popup);
        return;
    }
    SIZE size{bounds.right - bounds.left, bounds.bottom - bounds.top};
    if (!popup.resize(size)) {
        menuDiagnostic("root bitmap allocation failed width=%ld height=%ld", size.cx, size.cy);
        clipFallback(popup);
        return;
    }
    presenting_ = true;
    printedRows_ = 0;
    std::memset(popup.pixels, 0, static_cast<size_t>(size.cx) * size.cy * sizeof(*popup.pixels));
    FillRect(popup.surface, &client, native.hMenu != root_ && nestedBackground_ ? nestedBackground_ : background_);
    SetViewportOrgEx(popup.surface, client.left, client.top, nullptr);
    SendMessageW(popup.window, WM_PRINT, reinterpret_cast<WPARAM>(popup.surface), PRF_CLIENT | PRF_ERASEBKGND);
    SetViewportOrgEx(popup.surface, 0, 0, nullptr);
    if (!printedRows_) {
        menuDiagnostic("root WM_PRINT produced no rows");
        presenting_ = false;
        clipFallback(popup);
        return;
    }
    paintArrows(popup.surface, popup.window, native.hMenu, bounds);
    // Keep native menu painting inside the themed panel perimeter before compositing.
    FrameRect(popup.surface, &client, background_);
    GdiFlush();

    const int width = client.right - client.left, height = client.bottom - client.top;
    const int radius = std::min({cornerDiameter() / 2, width / 2, height / 2});
    for (LONG y = 0; y < size.cy; ++y) {
        auto* row = popup.pixels + static_cast<size_t>(y) * size.cx;
        for (LONG x = 0; x < size.cx; ++x) {
            const unsigned alpha = roundedCoverage(x - client.left, y - client.top, width, height, radius);
            if (alpha == 255) { row[x] |= 0xff000000u; continue; }
            const auto channel = [pixel = row[x], alpha](unsigned shift) {
                return ((((pixel >> shift) & 255) * alpha + 127) / 255) << shift;
            };
            row[x] = (alpha << 24) | channel(16) | channel(8) | channel(0);
        }
    }
    POINT source{};
    BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    const BOOL updated = UpdateLayeredWindow(popup.window, nullptr, nullptr, &size, popup.surface, &source,
                                             0, &blend, ULW_ALPHA);
    if (!updated) menuDiagnostic("root UpdateLayeredWindow failed error=%lu", GetLastError());
    presenting_ = false;
    if (updated) {
        if (!popup.presented) menuDiagnostic("root first frame shown rows=%u", printedRows_);
        popup.presented = true;
        KillTimer(popup.window, firstFrameTimer);
        OffsetRect(&client, bounds.left, bounds.top);
        showShadow(popup.shadow, popup.window, client, {});
    } else clipFallback(popup);
}

void StyledContextMenu::paintArrows(HDC dc, HWND popup, HMENU menu, const RECT& bounds) const {
    const LONG height = bounds.bottom - bounds.top;
    for (int i = 0, count = GetMenuItemCount(menu); i < count; ++i) {
        MENUITEMINFOW info{sizeof(info), MIIM_SUBMENU | MIIM_STATE};
        RECT item{};
        if (!GetMenuItemInfoW(menu, i, TRUE, &info) || !info.hSubMenu ||
            !GetMenuItemRect(popup, menu, i, &item)) continue;
        OffsetRect(&item, -bounds.left, -bounds.top);
        if (item.top < 0 || item.bottom > height) continue;
        const bool disabled = (info.fState & MFS_DISABLED) != 0;
        const bool hot = !disabled && (info.fState & MFS_HILITE);
        const LONG center = (item.top + item.bottom) / 2;
        const RECT arrow{item.right - dip(19), center - dip(7), item.right - dip(5), center + dip(7)};
        const bool nested = menu != root_;
        const COLORREF surface = hot ? (nested ? nestedHover_ : hover_) : (nested ? nestedSurface_ : surface_);
        const auto previous = SetDCBrushColor(dc, surface);
        FillRect(dc, &arrow, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        SetDCBrushColor(dc, previous);
        drawChromeGlyph(dc, arrow, Glyph::ChevronRight, dpi_ / 96.0f, disabled ? disabled_ : muted_, surface);
    }
}

LRESULT CALLBACK StyledContextMenu::popupProc(HWND popup, UINT message, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data) {
    auto* self = reinterpret_cast<StyledContextMenu*>(data);
    if (message == WM_NCPAINT && paintPopupBorder(popup, self->border_)) return 0;
    if (message == presentMenuFrame || (message == WM_TIMER && wp == firstFrameTimer)) {
        self->updatePopups();
        return 0;
    }
    if (message == WM_NCDESTROY) {
        RemoveWindowSubclass(popup, popupProc, id);
        self->popups_.remove_if([popup](const auto& entry) { return entry.window == popup; });
    } else if ((message == WM_PAINT || message == WM_WINDOWPOSCHANGED) && !self->presenting_) {
        if (const auto entry = std::ranges::find(self->popups_, popup, &Popup::window); entry != self->popups_.end()) {
            entry->dirty = true;
            if (message == WM_WINDOWPOSCHANGED) {
                const auto flags = reinterpret_cast<const WINDOWPOS*>(lp)->flags;
                if (flags & SWP_HIDEWINDOW && entry->shadow.window) ShowWindow(entry->shadow.window, SW_HIDE);
                if (!entry->layered && (flags & SWP_SHOWWINDOW)) {
                    roundNativePopup(popup, self->cornerDiameter());
                    self->showNativeShadow(entry->shadow, popup, self->surface_);
                }
            }
        }
    }
    return DefSubclassProc(popup, message, wp, lp);
}

void StyledContextMenu::style(HMENU menu, HDC dc) {
    MENUINFO background{sizeof(background), MIM_BACKGROUND};
    background.hbrBack = menu != root_ && nestedBackground_ ? nestedBackground_ : background_;
    SetMenuInfo(menu, &background);
    const auto width = [dc](const std::wstring& value) {
        SIZE size{};
        if (!value.empty()) GetTextExtentPoint32W(dc, value.c_str(), static_cast<int>(value.size()), &size);
        return static_cast<int>(size.cx);
    };
    const auto first = rows_.size();
    int labelWidth = 0, shortcutWidth = 0;
    const int count = GetMenuItemCount(menu);
    for (int i = 0; i < count; ++i) {
        MENUITEMINFOW info{sizeof(info), MIIM_FTYPE | MIIM_ID | MIIM_SUBMENU | MIIM_STRING};
        if (!GetMenuItemInfoW(menu, i, TRUE, &info)) continue;
        std::wstring label(info.cch + 1, L'\0');
        info.dwTypeData = label.data();
        info.cch = static_cast<UINT>(label.size());
        if (!GetMenuItemInfoW(menu, i, TRUE, &info)) continue;
        label.resize(info.cch);
        auto& row = rows_.emplace_back();
        const auto tab = label.find(L'\t');
        row.label = label.substr(0, tab);
        if (tab != std::wstring::npos) row.shortcut = label.substr(tab + 1);
        row.separator = (info.fType & MFT_SEPARATOR) != 0;
        row.submenu = info.hSubMenu != nullptr;
        row.nested = menu != root_;
        row.radio = (info.fType & MFT_RADIOCHECK) != 0 ||
            info.wID == Fit || info.wID == FitWidth || info.wID == Actual ||
            info.wID == RawEmbedded || info.wID == RawFull ||
            (info.wID >= NavigatorChoice && info.wID < NavigatorChoice + navigatorOptions.size());
        row.danger = info.wID == DeletePicture;
        if (!row.separator) row.chromeIcon = commandIcon(row.submenu ? 0 : info.wID, row.label, modern_ && !row.nested);
        row.accessible = {MSAA_MENU_SIG, static_cast<DWORD>(row.label.size()), row.label.data()};
        labelWidth = std::max(labelWidth, width(row.label));
        shortcutWidth = std::max(shortcutWidth, width(row.shortcut));
        info.fMask = MIIM_FTYPE | MIIM_DATA;
        info.fType |= MFT_OWNERDRAW;
        info.dwItemData = reinterpret_cast<ULONG_PTR>(&row);
        SetMenuItemInfoW(menu, i, TRUE, &info);
    }
    const int menuWidth = std::max(dip(modern_ ? ui::menuWidth : ui::menuClassicWidth), dip(modern_ ? 64 : 52) + labelWidth +
                                   (shortcutWidth ? dip(24) + shortcutWidth : 0));
    auto row = std::next(rows_.begin(), first);
    for (; row != rows_.end(); ++row) row->width = menuWidth;
    for (int i = 0; i < count; ++i) {
        if (const auto child = GetSubMenu(menu, i)) style(child, dc);
    }
}

const StyledContextMenu::Row* StyledContextMenu::find(ULONG_PTR data) const {
    const auto row = std::ranges::find_if(rows_, [data](const auto& candidate) {
        return reinterpret_cast<ULONG_PTR>(&candidate) == data;
    });
    return row == rows_.end() ? nullptr : &*row;
}

bool StyledContextMenu::measure(MEASUREITEMSTRUCT& item) const {
    if (item.CtlType != ODT_MENU) return false;
    const auto* row = find(item.itemData);
    if (!row) return false;
    item.itemWidth = row->width;
    item.itemHeight = dip(row->separator ? (modern_ && compact_ ? 7 : ui::menuSeparator) :
                          modern_ ? (compact_ ? ui::menuCompactRow : ui::menuRow) : ui::menuClassicRow);
    return true;
}

bool StyledContextMenu::draw(const DRAWITEMSTRUCT& item) {
    if (item.CtlType != ODT_MENU) return false;
    const auto* row = find(item.itemData);
    if (!row) return false;
    paintBuffered(item.hDC, item.rcItem, [&](HDC dc) { paintRow(dc, item, *row); });
    if (presenting_) ++printedRows_;
    else {
        for (auto& popup : popups_) popup.dirty = true;
    }
    return true;
}

void StyledContextMenu::paintText(HDC dc, RECT box, const std::wstring& text, COLORREF ink,
                                  COLORREF background, UINT align) {
    if (text.empty() || IsRectEmpty(&box)) return;
    const LONG width = box.right - box.left, height = box.bottom - box.top;
    const UINT flags = align | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS;
    if (rasterFont_ && textRaster_.resize({std::max(width, textRaster_.size.cx), std::max(height, textRaster_.size.cy)})) {
        const HDC raster = textRaster_.surface;
        PatBlt(raster, 0, 0, width, height, WHITENESS);
        SetBkColor(raster, RGB(255, 255, 255));
        SetBkMode(raster, OPAQUE);
        SetTextColor(raster, RGB(0, 0, 0));
        const auto previous = SelectObject(raster, rasterFont_);
        RECT area{0, 0, width, height};
        DrawTextW(raster, text.c_str(), static_cast<int>(text.size()), &area, flags);
        SelectObject(raster, previous);
        GdiFlush();

        // Keep the hinted ClearType strokes on an opaque surface. Composite one
        // coverage value per pixel so the popup carries no colored subpixel fringes.
        for (LONG y = 0; y < height; ++y) {
            auto* row = textRaster_.pixels + static_cast<size_t>(y) * textRaster_.size.cx;
            for (LONG x = 0; x < width; ++x) {
                const auto pixel = row[x];
                const unsigned red = (pixel >> 16) & 255, green = (pixel >> 8) & 255, blue = pixel & 255;
                const unsigned alpha = 255 - (green + std::min({red, green, blue}) + 1) / 2;
                const auto blend = [alpha](BYTE base, BYTE foreground) {
                    return (base * (255 - alpha) + foreground * alpha + 127) / 255;
                };
                row[x] = (blend(GetRValue(background), GetRValue(ink)) << 16) |
                         (blend(GetGValue(background), GetGValue(ink)) << 8) |
                         blend(GetBValue(background), GetBValue(ink));
            }
        }
        if (BitBlt(dc, box.left, box.top, width, height, raster, 0, 0, SRCCOPY)) return;
    }
    const auto previous = SelectObject(dc, font_);
    SetTextColor(dc, ink);
    DrawTextW(dc, text.c_str(), static_cast<int>(text.size()), &box, flags);
    SelectObject(dc, previous);
}

void StyledContextMenu::paintRow(HDC dc, const DRAWITEMSTRUCT& item, const Row& row) {
    const auto bounds = item.rcItem;
    FillRect(dc, &bounds, row.nested && nestedBackground_ ? nestedBackground_ : background_);
    if (row.separator) {
        const LONG middle = (bounds.top + bounds.bottom) / 2;
        const RECT line{bounds.left + dip(10), middle, bounds.right - dip(10), middle + dip(1)};
        if (const auto brush = CreateSolidBrush(divider_)) {
            FillRect(dc, &line, brush);
            DeleteObject(brush);
        }
        return;
    }
    const bool disabled = (item.itemState & (ODS_DISABLED | ODS_GRAYED)) != 0;
    const int saved = SaveDC(dc);
    if (!saved) return;
    SetBkMode(dc, TRANSPARENT);
    const bool hot = !disabled && (item.itemState & ODS_SELECTED);
    const COLORREF background = hot ? (row.nested ? nestedHover_ : hover_) : (row.nested ? nestedSurface_ : surface_);
    const int inset = hot ? dip(modern_ ? 2 : 1) : 0;
    if (hot) {
        RECT highlight = bounds;
        InflateRect(&highlight, -dip(modern_ ? 4 : 3), -inset);
        if (modern_) roundChrome(dc, highlight, dip(ui::buttonDiameter), background, background);
        else fillChrome(dc, highlight, background);
    }
    const bool checked = (item.itemState & ODS_CHECKED) != 0;
    const auto glyph = checked ? std::optional{row.radio && modern_ ? Glyph::Radio : Glyph::Check} : row.chromeIcon;
    if (glyph) {
        const RECT box{bounds.left + dip(8), bounds.top, bounds.left + dip(34), bounds.bottom};
        const COLORREF ink = disabled ? disabled_ : row.danger ? danger_ : checked || (modern_ && hot) ? accent_ : text_;
        drawChromeGlyph(dc, box, *glyph, dpi_ / 96.0f, ink, background);
    }
    SelectObject(dc, rasterFont_ ? rasterFont_ : font_);
    const LONG end = bounds.right - dip(row.submenu ? 18 : 12);
    RECT label{bounds.left + dip(modern_ ? 40 : 36), bounds.top + inset, end, bounds.bottom - inset};
    if (!row.shortcut.empty()) {
        SIZE size{};
        GetTextExtentPoint32W(dc, row.shortcut.c_str(), static_cast<int>(row.shortcut.size()), &size);
        RECT chord{end - size.cx - dip(4), label.top, end, label.bottom};
        paintText(dc, chord, row.shortcut, disabled ? disabled_ : muted_, background, DT_RIGHT);
        label.right = chord.left - dip(24);
    }
    paintText(dc, label, row.label, disabled ? disabled_ : row.danger ? danger_ : modern_ && hot ? accent_ : text_, background, DT_LEFT);
    RestoreDC(dc, saved);
}

} // namespace ippview
