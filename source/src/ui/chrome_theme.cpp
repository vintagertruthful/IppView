#include "windows_compat.h"
#include "chrome_theme.h"
#include "chrome_glyph.h"
#include "ui_font.h"
#include "menu_diagnostics.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <commctrl.h>
#include <objidl.h>
#include <gdiplus.h>
#include <new>
#include <shellapi.h>
#include <uxtheme.h>
#include <windowsx.h>

namespace ippview {
namespace {
namespace gd = Gdiplus;

struct ChromeGraphics {
    ULONG_PTR token{};
    ChromeGraphics() {
        gd::GdiplusStartupInput input;
        gd::GdiplusStartup(&token, &input, nullptr);
    }
    ~ChromeGraphics() { if (token) gd::GdiplusShutdown(token); }
};

bool chromeGraphicsReady() {
    static ChromeGraphics graphics;
    return graphics.token != 0;
}

gd::Color chromeColor(COLORREF color) {
    return {255, GetRValue(color), GetGValue(color), GetBValue(color)};
}

void roundedPath(gd::GraphicsPath& path, float left, float top, float width, float height, float diameter) {
    const float arc = std::min({diameter, width, height});
    if (arc <= 1) { path.AddRectangle(gd::RectF(left, top, width, height)); return; }
    path.AddArc(left, top, arc, arc, 180, 90);
    path.AddArc(left + width - arc, top, arc, arc, 270, 90);
    path.AddArc(left + width - arc, top + height - arc, arc, arc, 0, 90);
    path.AddArc(left, top + height - arc, arc, arc, 90, 90);
    path.CloseFigure();
}
} // namespace

unsigned roundedCoverage(RECT rect, float radius, int x, int y) {
    constexpr unsigned samples = 4;
    static_assert(samples * samples == roundedCoverageSamples);
    const float left = rect.left + radius, right = rect.right - radius;
    const float top = rect.top + radius, bottom = rect.bottom - radius;
    if ((x >= left && x + 1 <= right) || (y >= top && y + 1 <= bottom)) return roundedCoverageSamples;
    unsigned coverage = 0;
    for (unsigned sy = 0; sy < samples; ++sy) for (unsigned sx = 0; sx < samples; ++sx) {
        const float px = x + (sx + 0.5f) / samples, py = y + (sy + 0.5f) / samples;
        const float dx = px - std::clamp(px, left, right), dy = py - std::clamp(py, top, bottom);
        coverage += dx * dx + dy * dy <= radius * radius;
    }
    return coverage;
}

void roundChrome(HDC dc, const RECT& rect, int diameter, COLORREF color, COLORREF outline) {
    if (IsRectEmpty(&rect)) return;
    if (!chromeGraphicsReady()) {
        const auto brush = SelectObject(dc, GetStockObject(DC_BRUSH));
        const auto pen = SelectObject(dc, GetStockObject(DC_PEN));
        SetDCBrushColor(dc, color);
        SetDCPenColor(dc, outline);
        RoundRect(dc, rect.left, rect.top, rect.right, rect.bottom, diameter, diameter);
        SelectObject(dc, pen);
        SelectObject(dc, brush);
        return;
    }
    gd::Graphics graphics(dc);
    graphics.SetSmoothingMode(gd::SmoothingModeAntiAlias);
    graphics.SetPixelOffsetMode(gd::PixelOffsetModeHalf);
    const float w = static_cast<float>(rect.right - rect.left), h = static_cast<float>(rect.bottom - rect.top);
    gd::GraphicsPath outer;
    roundedPath(outer, static_cast<float>(rect.left), static_cast<float>(rect.top), w, h, static_cast<float>(diameter));
    gd::SolidBrush brush(chromeColor(outline));
    graphics.FillPath(&brush, &outer);
    if (color == outline || w <= 2 || h <= 2) return;
    gd::GraphicsPath inner;
    roundedPath(inner, rect.left + 1.0f, rect.top + 1.0f, w - 2, h - 2, static_cast<float>(diameter - 2));
    brush.SetColor(chromeColor(color));
    graphics.FillPath(&brush, &inner);
}

namespace {
LRESULT CALLBACK hideNativeButtonFrame(HWND button, UINT message, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR) {
    if (message == WM_UPDATEUISTATE && LOWORD(wp) == UIS_CLEAR) {
        const auto flags = HIWORD(wp) & ~UISF_HIDEFOCUS;
        if (!flags) return 0;
        wp = MAKEWPARAM(UIS_CLEAR, flags);
    }
    if (message == WM_NCDESTROY) RemoveWindowSubclass(button, hideNativeButtonFrame, id);
    return DefSubclassProc(button, message, wp, lp);
}
}

void styleUtilityDialog(HWND dialog, bool dark, bool highContrast, CornerTarget target) {
    styleChromeWindow(dialog, chromePalette(dark, highContrast).chrome, dark, highContrast, target);
    EnumChildWindows(dialog, [](HWND child, LPARAM paintDark) -> BOOL {
        if (paintDark) SetWindowTheme(child, L"DarkMode_Explorer", nullptr);
        wchar_t className[16]{};
        if (GetClassNameW(child, className, static_cast<int>(std::size(className))) && _wcsicmp(className, L"Button") == 0 &&
            SetWindowSubclass(child, hideNativeButtonFrame, 1, 0))
            SendMessageW(child, WM_UPDATEUISTATE, MAKEWPARAM(UIS_SET, UISF_HIDEFOCUS), 0);
        return TRUE;
    }, dark && !highContrast);
}

namespace {
LRESULT CALLBACK utilityEditFrame(HWND edit, UINT message, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR) {
    if (message == WM_MOUSEWHEEL && (GetWindowLongPtrW(edit, GWL_STYLE) & ES_MULTILINE)) {
        SendMessageW(edit, EM_LINESCROLL, 0, -3 * GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA);
        return 0;
    }
    if (message == WM_NCPAINT) {
        if (HDC dc = GetWindowDC(edit)) {
            RECT outer{}, inside{};
            GetWindowRect(edit, &outer);
            const RECT bounds{0, 0, outer.right - outer.left, outer.bottom - outer.top};
            GetClientRect(edit, &inside);
            MapWindowPoints(edit, HWND_DESKTOP, reinterpret_cast<POINT*>(&inside), 2);
            OffsetRect(&inside, -outer.left, -outer.top);
            ExcludeClipRect(dc, inside.left, inside.top, inside.right, inside.bottom);
            fillChrome(dc, bounds, darkSettings.card);
            SetDCBrushColor(dc, GetFocus() == edit ? darkChrome.accent : darkSettings.border);
            FrameRect(dc, &bounds, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
            ReleaseDC(edit, dc);
            return 0;
        }
    }
    if (message == WM_NCDESTROY) RemoveWindowSubclass(edit, utilityEditFrame, id);
    const auto result = DefSubclassProc(edit, message, wp, lp);
    if (message == WM_SETFOCUS || message == WM_KILLFOCUS)
        RedrawWindow(edit, nullptr, nullptr, RDW_INVALIDATE | RDW_FRAME);
    return result;
}

} // namespace

void paintUtilityButton(const DRAWITEMSTRUCT& button, bool primary, bool dark) {
    const bool disabled = (button.itemState & ODS_DISABLED) != 0;
    const bool focus = hasKeyboardFocus(button.hwndItem);
    const auto palette = dark ? darkChrome : lightChrome;
    const auto surface = dark ? darkSettings : lightSettings;
    const COLORREF fill = button.itemState & ODS_SELECTED ? palette.pressed :
        primary && !disabled ? palette.selected : focus ? palette.hover : surface.card;
    const auto dc = button.hDC;
    auto bounds = button.rcItem;
    fillChrome(dc, bounds, dark ? surface.surface : palette.chrome);
    roundChrome(dc, bounds, MulDiv(8, windowDpi(button.hwndItem), 96),
                fill, focus ? palette.accent : surface.border);
    wchar_t label[64]{};
    GetWindowTextW(button.hwndItem, label, static_cast<int>(std::size(label)));
    const auto font = SelectObject(dc, reinterpret_cast<HFONT>(SendMessageW(button.hwndItem, WM_GETFONT, 0, 0)));
    SetTextColor(dc, disabled ? palette.disabled : palette.text);
    SetBkMode(dc, TRANSPARENT);
    DrawTextW(dc, label, -1, &bounds, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
    SelectObject(dc, font);
}

void styleUtilityControls(HWND dialog, std::span<const int> darkEdits, std::span<const int> buttons) {
    for (const auto id : darkEdits) {
        const HWND edit = GetDlgItem(dialog, id);
        if (!edit) continue;
        SetWindowTheme(edit, L"", L"");
        if (GetWindowLongPtrW(edit, GWL_STYLE) & ES_MULTILINE) ShowScrollBar(edit, SB_VERT, FALSE);
        SetWindowSubclass(edit, utilityEditFrame, 1, 0);
    }
    for (const auto id : buttons) {
        const HWND button = GetDlgItem(dialog, id);
        if (!button) continue;
        const auto style = GetWindowLongPtrW(button, GWL_STYLE);
        SetWindowLongPtrW(button, GWL_STYLE, (style & ~BS_TYPEMASK) | BS_OWNERDRAW);
    }
}

INT_PTR utilityDialogColors(UINT message, WPARAM handle, bool dark, bool highContrast, bool error) {
    if (highContrast || (message != WM_CTLCOLORDLG && message != WM_CTLCOLORSTATIC && message != WM_CTLCOLOREDIT))
        return FALSE;
    const auto palette = chromePalette(dark, false);
    const auto& surfaces = dark ? darkSettings : lightSettings;
    const HDC dc = reinterpret_cast<HDC>(handle);
    const COLORREF background = message == WM_CTLCOLOREDIT ? surfaces.card : surfaces.surface;
    SetTextColor(dc, error ? palette.danger : palette.text);
    SetBkColor(dc, background);
    SetDCBrushColor(dc, background);
    return reinterpret_cast<INT_PTR>(GetStockObject(DC_BRUSH));
}

namespace {

bool legacyChrome{};
CornerPreferences selectedCorners;

void paintChromeOutline(HDC dc, const RECT& frame, COLORREF outline) {
    SetDCBrushColor(dc, outline);
    FrameRect(dc, &frame, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}

bool applyRoundedRegion(HWND window, HRGN shape, bool redraw = true) {
    const auto previous = CreateRectRgn(0, 0, 0, 0);
    const bool hasRegion = previous && GetWindowRgn(window, previous) != ERROR;
    const bool same = previous && (shape ? hasRegion && EqualRgn(previous, shape) : !hasRegion);
    if (previous) DeleteObject(previous);
    const bool installed = !same && SetWindowRgn(window, shape, redraw && IsWindowVisible(window));
    if (shape && !installed) DeleteObject(shape);
    return same || installed;
}

// Sample on an eighth-pixel grid. Outer and inset arcs share the same center.
struct CornerCoverage {
    unsigned outer{}, stroke{};
};

CornerCoverage cornerCoverage(int x, int y, int diameter) {
    const int radius = diameter * 8;
    const int inset = std::max(0, radius - 16);
    CornerCoverage coverage;
    for (int py = y * 16 + 1; py < (y + 1) * 16; py += 2)
        for (int px = x * 16 + 1; px < (x + 1) * 16; px += 2) {
            const int dx = std::max(0, radius - px), dy = std::max(0, radius - py);
            const int distance = dx * dx + dy * dy;
            if (distance <= radius * radius) {
                ++coverage.outer;
                coverage.stroke += px < 16 || py < 16 || distance > inset * inset;
            }
        }
    return coverage;
}

// The silhouette belongs to the HWND. A move carries it with the window, and a resize
// replaces it using window-local coordinates. No independently composited corner sprites.
HRGN solidCornerClip(int width, int height, int diameter) {
    const int corner = (diameter + 1) / 2;
    const auto region = CreateRectRgn(0, corner, width, height - corner);
    const auto row = CreateRectRgn(0, 0, 0, 0);
    if (!region || !row) {
        if (region) DeleteObject(region);
        if (row) DeleteObject(row);
        return nullptr;
    }
    for (int y = 0; y < corner; ++y) {
        int left = 0;
        while (left < corner && cornerCoverage(left, y, diameter).outer != 64) ++left;
        SetRectRgn(row, left, y, width - left, y + 1);
        CombineRgn(region, region, row, RGN_OR);
        SetRectRgn(row, left, height - y - 1, width - left, height - y);
        CombineRgn(region, region, row, RGN_OR);
    }
    DeleteObject(row);
    return region;
}

std::uint32_t cornerPixel(CornerCoverage coverage, COLORREF line, COLORREF face, bool onSolidSurface) {
    const unsigned body = onSolidSurface ? 0 : coverage.outer - coverage.stroke;
    const unsigned alpha = coverage.stroke + body;
    const auto channel = [&](unsigned edge, unsigned fill) {
        return (edge * coverage.stroke + fill * body + 32) / 64;
    };
    return (((alpha * 255 + 32) / 64) << 24) |
        (channel(GetRValue(line), GetRValue(face)) << 16) |
        (channel(GetGValue(line), GetGValue(face)) << 8) |
        channel(GetBValue(line), GetBValue(face));
}

struct RoundedFrame {
    int diameterDip{};
    COLORREF outline{CLR_INVALID};
    bool updating{}, sizing{}, layeredResize{};
    ChromeResize resize{};
    SIZE clipSize{};
    int clipDiameter{};
    HRGN stroke{};
    COLORREF face{};
    HWND fringe{};
    ChromeSurface fringeSurface;
    SIZE fringeSize{};
    int fringeDiameter{};
    COLORREF fringeOutline{CLR_INVALID}, fringeFace{CLR_INVALID};
    POINT fringeOrigin{};

    ~RoundedFrame() {
        if (stroke) DeleteObject(stroke);
        if (fringe) DestroyWindow(fringe);
    }

    void hideFringe() {
        if (fringe && IsWindowVisible(fringe)) ShowWindow(fringe, SW_HIDE);
    }

    bool presentFringe(HWND window, const RECT& bounds, int diameter) {
        const int width = bounds.right - bounds.left, height = bounds.bottom - bounds.top;
        if (outline == CLR_INVALID || width < diameter || height < diameter ||
            static_cast<std::uint64_t>(width) * height * 4 > 72ull * 1024 * 1024) return false;
        if (!fringe) {
            fringe = CreateWindowExW(WS_EX_LAYERED | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TRANSPARENT,
                L"STATIC", L"IppView.FrameFringe", WS_POPUP, 0, 0, 0, 0,
                window, nullptr, GetModuleHandleW(nullptr), nullptr);
            if (!fringe) return false;
        }
        if (fringeSize.cx != width || fringeSize.cy != height || fringeDiameter != diameter ||
            fringeOutline != outline || fringeFace != face) {
            if (!fringeSurface.resize(nullptr, width, height)) return false;
            std::memset(fringeSurface.pixels, 0, static_cast<size_t>(fringeSurface.width) * height * 4);
            auto* pixels = reinterpret_cast<std::uint32_t*>(fringeSurface.pixels);
            const int corner = (diameter + 1) / 2;
            for (int y = 0; y < corner; ++y) {
                for (int x = 0; x < corner; ++x) {
                    const auto coverage = cornerCoverage(x, y, diameter);
                    const auto pixel = cornerPixel(coverage, outline, face, coverage.outer == 64);
                    for (const int r : {y, height - y - 1})
                        for (const int c : {x, width - x - 1})
                            pixels[static_cast<size_t>(r) * fringeSurface.width + c] = pixel;
                }
            }
            POINT origin{bounds.left, bounds.top}, source{};
            SIZE size{width, height};
            BLENDFUNCTION alpha{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
            const bool presented = UpdateLayeredWindow(fringe, nullptr, &origin, &size, fringeSurface.dc,
                                                       &source, 0, &alpha, ULW_ALPHA) != FALSE;
            fringeSurface.clear();
            if (!presented) return false;
            fringeSize = size;
            fringeDiameter = diameter;
            fringeOutline = outline;
            fringeFace = face;
            fringeOrigin = origin;
        }
        if (!IsWindowVisible(fringe) || fringeOrigin.x != bounds.left || fringeOrigin.y != bounds.top ||
            GetWindow(window, GW_HWNDPREV) != fringe) {
            const HWND previous = GetWindow(window, GW_HWNDPREV);
            const UINT flags = SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOSIZE | SWP_SHOWWINDOW |
                (previous == fringe ? SWP_NOZORDER : 0);
            if (!SetWindowPos(fringe, previous ? previous : HWND_TOP, bounds.left, bounds.top, 0, 0, flags)) return false;
            fringeOrigin = {bounds.left, bounds.top};
        }
        return true;
    }

    void updateStroke(HRGN shape, int width, int height, int diameter) {
        if (stroke) { DeleteObject(stroke); stroke = nullptr; }
        if (!shape || outline == CLR_INVALID || diameter < 2) return;
        const auto inner = CreateRoundRectRgn(1, 1, width, height, diameter - 2, diameter - 2);
        stroke = CreateRectRgn(0, 0, 0, 0);
        if (stroke && inner) {
            CombineRgn(stroke, shape, inner, RGN_DIFF);
            // Straight edges already belong to the non-client frame.
            const int radius = (diameter + 1) / 2;
            SetRectRgn(inner, radius, 0, width - radius, height);
            CombineRgn(stroke, stroke, inner, RGN_DIFF);
            SetRectRgn(inner, 0, radius, width, height - radius);
            CombineRgn(stroke, stroke, inner, RGN_DIFF);
        }
        if (inner) DeleteObject(inner);
    }

    void resizeClip(HWND window, int width, int height) {
        if (updating || layeredResize || IsIconic(window) || width <= 0 || height <= 0) return;
        const int diameter = IsZoomed(window) ? 0 :
            std::min({MulDiv(diameterDip, windowDpi(window), 96), width, height});
        updating = true;
        RECT bounds{};
        const bool show = diameter >= 2 && IsWindowVisible(window) && GetWindowRect(window, &bounds);
        const bool antialiased = show && bounds.right - bounds.left == width && bounds.bottom - bounds.top == height &&
            presentFringe(window, bounds, diameter);
        if (!antialiased) hideFringe();
        const int clip = antialiased ? -diameter : diameter;
        if (width == clipSize.cx && height == clipSize.cy && clip == clipDiameter) {
            updating = false;
            return;
        }
        const auto shape = antialiased ? solidCornerClip(width, height, diameter) :
            diameter ? CreateRoundRectRgn(0, 0, width + 1, height + 1, diameter, diameter) : nullptr;
        updateStroke(antialiased ? nullptr : shape, width, height, diameter);
        if ((!diameter || shape) && applyRoundedRegion(window, shape, !sizing)) {
            clipSize = {width, height};
            clipDiameter = clip;
        }
        updating = false;
    }

    void update(HWND window) {
        RECT bounds{};
        if (IsIconic(window)) hideFringe();
        else if (GetWindowRect(window, &bounds))
            resizeClip(window, bounds.right - bounds.left, bounds.bottom - bounds.top);
    }
};

LRESULT CALLBACK roundedWindowProc(HWND window, UINT message, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data) {
    auto* frame = reinterpret_cast<RoundedFrame*>(data);
    if (message == WM_NCDESTROY) {
        RemoveWindowSubclass(window, roundedWindowProc, id);
        delete frame;
        return DefSubclassProc(window, message, wp, lp);
    }
    if (message == WM_ENTERSIZEMOVE) frame->sizing = true;
    if (message == WM_EXITSIZEMOVE) frame->sizing = false;
    if (message == WM_WINDOWPOSCHANGING && frame->sizing && !frame->updating &&
        frame->resize != ChromeResize::Default) {
        const auto result = DefSubclassProc(window, message, wp, lp);
        auto& pos = *reinterpret_cast<WINDOWPOS*>(lp);
        if (!(pos.flags & SWP_NOSIZE)) {
            RECT current{};
            const bool anchored = (pos.flags & SWP_NOMOVE) ||
                (GetWindowRect(window, &current) && pos.x == current.left && pos.y == current.top);
            if (frame->resize == ChromeResize::ComposeFrame || anchored)
                pos.flags |= SWP_NOREDRAW;
            // The viewer's client and frame are repainted together in WM_SIZE. Bind
            // its silhouette to the committed size, including when the drag changes origin.
            if (frame->resize != ChromeResize::PaintViewerFrame)
                frame->resizeClip(window, pos.cx, pos.cy);
        }
        return result;
    }
    if (message == WM_WINDOWPOSCHANGED || message == WM_SIZE) frame->update(window);
    const auto result = DefSubclassProc(window, message, wp, lp);
    if (message == WM_DPICHANGED || message == WM_EXITSIZEMOVE ||
        message == WM_SHOWWINDOW || message == WM_NCACTIVATE) {
        DWORD_PTR active{};
        if (GetWindowSubclass(window, roundedWindowProc, id, &active) && active == data) {
            if (message == WM_SHOWWINDOW && !wp) frame->hideFringe();
            else frame->update(window);
        }
    }
    return result;
}

RoundedFrame* roundedFrame(HWND window) {
    DWORD_PTR data{};
    return GetWindowSubclass(window, roundedWindowProc, 1, &data) ? reinterpret_cast<RoundedFrame*>(data) : nullptr;
}

void setRoundedWindowRegion(HWND window, bool rounded, int diameterDip, COLORREF outline = CLR_INVALID,
                            ChromeResize resize = ChromeResize::Default, COLORREF face = CLR_INVALID) {
    auto* frame = roundedFrame(window);
    if (rounded) {
        if (!frame) {
            frame = new (std::nothrow) RoundedFrame;
            if (!frame) return;
            if (!SetWindowSubclass(window, roundedWindowProc, 1, reinterpret_cast<DWORD_PTR>(frame))) {
                delete frame;
                return;
            }
        }
        frame->diameterDip = diameterDip;
        if ((frame->outline == CLR_INVALID) != (outline == CLR_INVALID)) frame->clipSize = {};
        frame->outline = outline;
        frame->face = face;
        frame->resize = resize;
        frame->update(window);
    } else if (frame && RemoveWindowSubclass(window, roundedWindowProc, 1)) {
        if (frame->layeredResize) {
            const auto style = GetWindowLongPtrW(window, GWL_EXSTYLE);
            SetWindowLongPtrW(window, GWL_EXSTYLE, style & ~static_cast<LONG_PTR>(WS_EX_LAYERED));
        }
        delete frame;
        applyRoundedRegion(window, nullptr);
    }
}

struct CaptionButton {
    LRESULT hit;
    UINT command;
    Glyph glyph;
    RECT box;
};

struct CaptionLayout {
    RECT window{}, client{}, title{}, icon{};
    std::array<CaptionButton, 3> buttons{};
    HICON image{};
    UINT dpi{96};

    int dip(int value) const { return MulDiv(value, dpi, 96); }

    explicit CaptionLayout(HWND hwnd, SIZE proposed = {}) {
        dpi = windowDpi(hwnd);
        if (proposed.cx > 0 && proposed.cy > 0) {
            window = {0, 0, proposed.cx, proposed.cy};
            client = window;
            compactChromeClient(client, dip(ui::captionMin));
        } else {
            POINT origin{};
            if (!GetWindowRect(hwnd, &window) || !GetClientRect(hwnd, &client) || !ClientToScreen(hwnd, &origin))
                return;
            OffsetRect(&client, origin.x - window.left, origin.y - window.top);
        }
        title = {client.left, std::max(0L, client.top - dip(ui::captionMin)), client.right, client.top};
        if (IsRectEmpty(&title)) return;
        const auto style = GetWindowLongPtrW(hwnd, GWL_STYLE);
        const auto add = [&](size_t i, LRESULT hit, UINT command, Glyph glyph) {
            const LONG right = title.right - static_cast<LONG>(i) * dip(ui::captionControl);
            buttons[i] = {hit, command, glyph, {right - dip(ui::captionControl), title.top, right, title.bottom}};
        };
        if (style & WS_SYSMENU) {
            add(0, HTCLOSE, SC_CLOSE, Glyph::Close);
            if (style & (WS_MINIMIZEBOX | WS_MAXIMIZEBOX)) {
                const bool maximized = IsZoomed(hwnd);
                add(1, HTMAXBUTTON, maximized ? SC_RESTORE : SC_MAXIMIZE, maximized ? Glyph::Restore : Glyph::Maximize);
                add(2, HTMINBUTTON, SC_MINIMIZE, Glyph::Minus);
                if (!(style & WS_MAXIMIZEBOX)) buttons[1].command = 0;
                if (!(style & WS_MINIMIZEBOX)) buttons[2].command = 0;
            }
            if (!(GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_DLGMODALFRAME)) {
                image = reinterpret_cast<HICON>(SendMessageW(hwnd, WM_GETICON, ICON_SMALL, dpi));
                if (!image) image = reinterpret_cast<HICON>(GetClassLongPtrW(hwnd, GCLP_HICONSM));
                if (!image) image = reinterpret_cast<HICON>(GetClassLongPtrW(hwnd, GCLP_HICON));
                const LONG top = (title.top + title.bottom - dip(16)) / 2;
                icon = {title.left + dip(8), top, title.left + dip(24), top + dip(16)};
            }
        }
    }

    LRESULT hitTest(POINT screen) const {
        const POINT point{screen.x - window.left, screen.y - window.top};
        for (const auto& button : buttons) {
            if (PtInRect(&button.box, point)) return button.command ? button.hit : HTCAPTION;
        }
        if (image && PtInRect(&icon, point)) return HTSYSMENU;
        return PtInRect(&title, point) ? HTCAPTION : HTNOWHERE;
    }
};

struct CaptionState {
    ChromePalette palette;
    COLORREF background;
    COLORREF outline;
    LONG_PTR nativeCaption;
    LRESULT hot{}, pressed{};
    bool composeResize{}, sizing{}, minimized{};

    void paint(HWND window, HDC dc, const CaptionLayout& layout, bool active) const {
        const int saved = SaveDC(dc);
        if (!saved) return;
        const RECT frame{0, 0, layout.window.right - layout.window.left, layout.window.bottom - layout.window.top};
        const auto& client = layout.client;
        ExcludeClipRect(dc, client.left, client.top, client.right, client.bottom);
        // Prime the whole frame before compositing the title controls, including the title's last column.
        fillChrome(dc, frame, background);
        if (!IsZoomed(window)) paintChromeOutline(dc, frame, outline);
        paintBuffered(dc, layout.title, [&](HDC buffer) {
            fillChrome(buffer, layout.title, background);
            RECT label = layout.title;
            label.left += layout.dip(10);
            label.right -= layout.dip(8);
            if (layout.image) {
                DrawIconEx(buffer, layout.icon.left, layout.icon.top, layout.image, layout.dip(16), layout.dip(16),
                           0, nullptr, DI_NORMAL);
                label.left = layout.icon.right + layout.dip(8);
            }
            for (const auto& button : layout.buttons) {
                if (!button.hit) continue;
                label.right = std::min(label.right, button.box.left - layout.dip(6));
                const bool hover = button.command && hot == button.hit;
                const COLORREF face = hover ? (hot == HTCLOSE ? (pressed == hot ? ui::closePressed : ui::closeHover) :
                    pressed == hot ? palette.pressed : palette.hover) : background;
                const COLORREF glyph = hover && hot == HTCLOSE ? ui::white :
                    button.command && active ? palette.text : palette.subtle;
                if (hover) fillChrome(buffer, button.box, face);
                drawChromeGlyph(buffer, button.box, button.glyph, layout.dpi / 96.0f, glyph, face);
            }
            wchar_t title[512]{};
            const int length = GetWindowTextW(window, title, static_cast<int>(std::size(title)));
            const auto font = createUiFont(layout.dip(ui::body), UiWeight::Medium);
            drawUiTextOnSurface(buffer, font, label, {title, static_cast<size_t>(length)},
                                active ? palette.text : palette.subtle, background, DT_LEFT);
            if (font) DeleteObject(font);
        });
        RestoreDC(dc, saved);
    }

    void paint(HWND window, bool active) const {
        if (sizing || IsIconic(window) || !IsWindowVisible(window)) return;
        const CaptionLayout layout(window);
        if (IsRectEmpty(&layout.title)) return;
        if (const auto dc = GetWindowDC(window)) {
            paint(window, dc, layout, active);
            ReleaseDC(window, dc);
        }
    }
};

bool isCaptionButton(LRESULT hit) {
    return hit == HTCLOSE || hit == HTMINBUTTON || hit == HTMAXBUTTON;
}

LRESULT CALLBACK captionProc(HWND window, UINT message, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data) {
    auto& state = *reinterpret_cast<CaptionState*>(data);
    const auto paint = [&] { state.paint(window, GetActiveWindow() == window); };
    const auto setHot = [&](LRESULT hit) {
        const LRESULT button = isCaptionButton(hit) ? hit : 0;
        if (state.hot != button) { state.hot = button; paint(); }
    };
    switch (message) {
    case WM_ENTERSIZEMOVE:
        state.sizing = state.composeResize;
        break;
    case WM_EXITSIZEMOVE:
        state.sizing = false;
        break;
    case WM_WINDOWPOSCHANGING: {
        auto& pos = *reinterpret_cast<WINDOWPOS*>(lp);
        if (!IsIconic(window) && IsZoomed(window) &&
            !(pos.flags & (SWP_NOSIZE | SWP_NOMOVE | SWP_HIDEWINDOW))) {
            const RECT proposed{pos.x, pos.y, pos.x + pos.cx, pos.y + pos.cy};
            MONITORINFO monitor{sizeof(MONITORINFO)};
            if (GetMonitorInfoW(MonitorFromRect(&proposed, MONITOR_DEFAULTTONEAREST), &monitor)) {
                const RECT work = maximizedWorkArea(monitor);
                pos.x = work.left;
                pos.y = work.top;
                pos.cx = work.right - work.left;
                pos.cy = work.bottom - work.top;
            }
        }
        break;
    }
    case WM_GETMINMAXINFO: {
        const auto result = DefSubclassProc(window, message, wp, lp);
        auto& info = *reinterpret_cast<MINMAXINFO*>(lp);
        MONITORINFO monitor{sizeof(MONITORINFO)};
        if (GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor)) {
            const RECT work = maximizedWorkArea(monitor);
            info.ptMaxPosition = {work.left - monitor.rcMonitor.left, work.top - monitor.rcMonitor.top};
            info.ptMaxSize = {work.right - work.left, work.bottom - work.top};
        }
        return result;
    }
    case WM_NCCALCSIZE: {
        auto& client = wp ? reinterpret_cast<NCCALCSIZE_PARAMS*>(lp)->rgrc[0] : *reinterpret_cast<RECT*>(lp);
        const int titleHeight = MulDiv(ui::captionMin, windowDpi(window), 96);
        if (IsZoomed(window)) {
            MONITORINFO monitor{sizeof(MONITORINFO)};
            if (GetMonitorInfoW(MonitorFromRect(&client, MONITOR_DEFAULTTONEAREST), &monitor)) {
                const RECT work = maximizedWorkArea(monitor);
                client.left = std::max(client.left, work.left);
                client.top = std::max(client.top, work.top);
                client.right = std::min(client.right, work.right);
                client.bottom = std::min(client.bottom, work.bottom);
            }
            client.top = std::min(client.bottom, client.top + titleHeight);
        } else compactChromeClient(client, titleHeight);
        return 0;
    }
    case WM_NCPAINT:
        if (IsIconic(window)) break;
        paint();
        return 0;
    case WM_NCACTIVATE:
        if (IsIconic(window)) break;
        if (!wp) state.hot = 0;
        {
            const auto result = DefSubclassProc(window, message, wp, -1);
            state.paint(window, wp != 0);
            return result;
        }
    case WM_NCHITTEST: {
        const POINT screen{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        if (const auto resize = compactChromeResizeHit(window, screen); resize != HTCLIENT) return resize;
        const auto hit = CaptionLayout(window).hitTest(screen);
        return hit != HTNOWHERE ? hit : DefSubclassProc(window, message, wp, lp);
    }
    case WM_NCMOUSEMOVE:
        setHot(static_cast<LRESULT>(wp));
        if (state.hot) {
            TRACKMOUSEEVENT tracking{sizeof(tracking), TME_NONCLIENT | TME_LEAVE, window, 0};
            TrackMouseEvent(&tracking);
            return 0;
        }
        break;
    case WM_NCMOUSELEAVE: setHot(0); return 0;
    case WM_NCLBUTTONDOWN: case WM_NCLBUTTONDBLCLK:
        if (isCaptionButton(static_cast<LRESULT>(wp))) {
            SetCapture(window);
            if (GetCapture() == window) {
                state.hot = state.pressed = static_cast<LRESULT>(wp);
                paint();
            }
            return 0;
        }
        break;
    case WM_MOUSEMOVE: case WM_LBUTTONUP:
        if (state.pressed) {
            POINT point{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ClientToScreen(window, &point);
            const CaptionLayout layout(window);
            const auto hit = layout.hitTest(point);
            if (message == WM_MOUSEMOVE) { setHot(hit); return 0; }
            const auto button = std::ranges::find(layout.buttons, state.pressed, &CaptionButton::hit);
            const auto command = hit == state.pressed && button != layout.buttons.end() ? button->command : 0;
            state.pressed = state.hot = 0;
            ReleaseCapture();
            paint();
            if (command) SendMessageW(window, WM_SYSCOMMAND, command, MAKELPARAM(point.x, point.y));
            return 0;
        }
        break;
    case WM_CANCELMODE:
        if (state.pressed && GetCapture() == window) ReleaseCapture();
        break;
    case WM_CAPTURECHANGED:
        if (state.pressed) { state.pressed = state.hot = 0; paint(); }
        break;
    case WM_SIZE: {
        const bool restoring = state.minimized && wp != SIZE_MINIMIZED;
        state.minimized = wp == SIZE_MINIMIZED;
        const auto result = DefSubclassProc(window, message, wp, lp);
        if (!IsWindow(window)) return result;
        // On restore the first WM_NCCALCSIZE can still use the minimized window's monitor.
        if (restoring) {
            SetWindowPos(window, nullptr, 0, 0, 0, 0,
                         SWP_FRAMECHANGED | SWP_NOSIZE | SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        } else paint();
        return result;
    }
    case WM_SETTEXT: case WM_DPICHANGED: case WM_ENABLE: {
        const auto result = DefSubclassProc(window, message, wp, lp);
        if (IsWindow(window)) paint();
        return result;
    }
    case WM_NCDESTROY:
        RemoveWindowSubclass(window, captionProc, id);
        delete &state;
        break;
    }
    return DefSubclassProc(window, message, wp, lp);
}

CaptionState* captionState(HWND window) {
    DWORD_PTR data{};
    return GetWindowSubclass(window, captionProc, 1, &data) ? reinterpret_cast<CaptionState*>(data) : nullptr;
}

} // namespace

int preferredCornerDiameter(CornerTarget target) {
    return selectedCorners.rounded(target) ? ui::windowCornerDiameter : 0;
}

void selectWindowCorners(const CornerPreferences& choices) { selectedCorners = choices; }

// Standard message boxes and common dialogs are created by USER32 on the UI thread.
static LRESULT CALLBACK dialogCornersHook(int code, WPARAM wp, LPARAM lp) {
    if (code == HC_ACTION) {
        const auto& call = *reinterpret_cast<const CWPSTRUCT*>(lp);
        if (call.message == WM_INITDIALOG && !(GetWindowLongPtrW(call.hwnd, GWL_STYLE) & WS_CHILD))
            setChromeWindowCorners(call.hwnd, true, CornerTarget::Messages);
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

// A child can repaint the client-side part of an arc (for example the bottom toolbar).
// Draw that part on the same GDI surface after its paint, in the owner's local geometry.
static LRESULT CALLBACK paintCornerStroke(int code, WPARAM wp, LPARAM lp) {
    if (code == HC_ACTION) {
        const auto& call = *reinterpret_cast<const CWPRETSTRUCT*>(lp);
        if (call.message == WM_PAINT || call.message == WM_NCPAINT || call.message == WM_SIZE) {
            const HWND owner = GetAncestor(call.hwnd, GA_ROOT);
            const auto* frame = roundedFrame(owner);
            if (frame && frame->stroke && !frame->layeredResize &&
                !(frame->sizing && frame->resize == ChromeResize::PaintViewerFrame) &&
                IsWindowVisible(call.hwnd)) {
                RECT bounds{}, surface{};
                if (GetWindowRect(owner, &bounds) && GetWindowRect(call.hwnd, &surface)) {
                    const int x = bounds.left - surface.left, y = bounds.top - surface.top;
                    OffsetRect(&surface, -bounds.left, -bounds.top);
                    if (RectInRegion(frame->stroke, &surface)) {
                        if (const HDC dc = GetDCEx(call.hwnd, nullptr, DCX_WINDOW | DCX_CACHE)) {
                            SetViewportOrgEx(dc, x, y, nullptr);
                            SetDCBrushColor(dc, frame->outline);
                            FillRgn(dc, frame->stroke, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
                            ReleaseDC(call.hwnd, dc);
                        }
                    }
                }
            }
        }
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

void initializeWindowChrome(HWND mainWindow, bool forceLegacy) {
    legacyChrome = forceLegacy || windows10BaselineForced() ||
        FAILED(DwmSetWindowAttribute(mainWindow, DWMWA_WINDOW_CORNER_PREFERENCE,
                                     &chromeWindowCorner, sizeof(chromeWindowCorner)));
    // The viewer paints its own title. Keep the system menu and sizing
    // styles, but never toggle a second caption during a resize handoff.
    const auto style = GetWindowLongPtrW(mainWindow, GWL_STYLE);
    SetWindowLongPtrW(mainWindow, GWL_STYLE, style & ~static_cast<LONG_PTR>(WS_CAPTION));
    // Applying a window region to a system dialog can force a classic caption.
    // Only DWM may round native frames. Custom captions apply their own region below.
    if (!legacyChrome) {
        static const auto dialogHook = SetWindowsHookExW(WH_CALLWNDPROC, dialogCornersHook, nullptr, GetCurrentThreadId());
        (void)dialogHook;
        return;
    }
    static const auto strokeHook = SetWindowsHookExW(WH_CALLWNDPROCRET, paintCornerStroke, nullptr, GetCurrentThreadId());
    (void)strokeHook;
}

bool usesLegacyWindowChrome() {
    return legacyChrome;
}

RECT maximizedWorkArea(const MONITORINFO& monitor) {
    RECT work = monitor.rcWork;
    if (EqualRect(&work, &monitor.rcMonitor)) {
        APPBARDATA state{sizeof(state)};
        if ((SHAppBarMessage(ABM_GETSTATE, &state) & ABS_AUTOHIDE) != 0) {
            constexpr std::array<UINT, 4> edges{ABE_BOTTOM, ABE_TOP, ABE_LEFT, ABE_RIGHT};
            const bool primary = (monitor.dwFlags & MONITORINFOF_PRIMARY) != 0;
            for (const UINT edge : edges) {
                APPBARDATA bar{sizeof(bar)};
                bar.uEdge = edge;
                bar.rc = monitor.rcMonitor;
                UINT_PTR hwnd = 0;
#ifdef ABM_GETAUTOHIDEBAREX
                hwnd = SHAppBarMessage(ABM_GETAUTOHIDEBAREX, &bar);
#endif
                if (!hwnd && primary) hwnd = SHAppBarMessage(ABM_GETAUTOHIDEBAR, &bar);
                if (!hwnd) continue;
                constexpr LONG inset = 2;
                switch (edge) {
                case ABE_BOTTOM: work.bottom = std::max(work.top, work.bottom - inset); break;
                case ABE_TOP: work.top = std::min(work.bottom, work.top + inset); break;
                case ABE_LEFT: work.left = std::min(work.right, work.left + inset); break;
                case ABE_RIGHT: work.right = std::max(work.left, work.right - inset); break;
                }
            }
        }
    }
    return work;
}

void setChromeNonClientRendering(HWND window, bool native) {
    const auto policy = native ? DWMNCRP_USEWINDOWSTYLE : DWMNCRP_DISABLED;
    DwmSetWindowAttribute(window, DWMWA_NCRENDERING_POLICY, &policy, sizeof(policy));
}

void compactChromeClient(RECT& client, int captionHeight) {
    // The resize grip is hit-tested independently of the one physical pixel outline.
    if (client.right - client.left > 2 && client.bottom - client.top > 2) InflateRect(&client, -1, -1);
    client.top = std::min(client.bottom, client.top + captionHeight);
}

void placeChromeControls(HWND parent, std::span<const ChromeControlPlacement> controls, bool separatePaint) {
    const auto apply = [&](auto&& move) {
        for (const auto& [control, box, visible] : controls) {
            if (!control) continue;
            const bool show = separatePaint && visible;
            const bool wasVisible = (GetWindowLongPtrW(control, GWL_STYLE) & WS_VISIBLE) != 0;
            if (!visible && !wasVisible) continue;
            UINT flags = SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOREDRAW;
            if (show != wasVisible) flags |= show ? SWP_SHOWWINDOW : SWP_HIDEWINDOW;
            RECT old{};
            if (GetWindowRect(control, &old)) {
                MapWindowPoints(nullptr, parent, reinterpret_cast<POINT*>(&old), 2);
                if (EqualRect(&box, &old)) {
                    if (show == wasVisible) continue;
                    flags |= SWP_NOMOVE | SWP_NOSIZE;
                }
            }
            move(control, box, flags);
        }
    };
    auto batch = BeginDeferWindowPos(static_cast<int>(controls.size()));
    apply([&](HWND control, const RECT& box, UINT flags) {
        if (batch)
            batch = DeferWindowPos(batch, control, nullptr, box.left, box.top, box.right - box.left, box.bottom - box.top, flags);
    });
    if (!batch || !EndDeferWindowPos(batch))
        apply([](HWND control, const RECT& box, UINT flags) {
            SetWindowPos(control, nullptr, box.left, box.top, box.right - box.left, box.bottom - box.top, flags);
        });
}

LRESULT compactChromeResizeHit(HWND window, POINT screen) {
    if (IsZoomed(window) || IsIconic(window) || !(GetWindowLongPtrW(window, GWL_STYLE) & WS_THICKFRAME)) return HTCLIENT;
    RECT frame{};
    if (!GetWindowRect(window, &frame) || !PtInRect(&frame, screen)) return HTCLIENT;
    const UINT dpi = windowDpi(window);
    const int padding = systemMetricAtDpi(SM_CXPADDEDBORDER, dpi);
    const int x = systemMetricAtDpi(SM_CXSIZEFRAME, dpi) + padding;
    const int y = systemMetricAtDpi(SM_CYSIZEFRAME, dpi) + padding;
    const bool left = screen.x < frame.left + x;
    const bool right = screen.x >= frame.right - x;
    if (screen.y < frame.top + y) return left ? HTTOPLEFT : right ? HTTOPRIGHT : HTTOP;
    if (screen.y >= frame.bottom - y) return left ? HTBOTTOMLEFT : right ? HTBOTTOMRIGHT : HTBOTTOM;
    return left ? HTLEFT : right ? HTRIGHT : HTCLIENT;
}

void paintChromeClientCorners(HWND window, HWND surface, HDC dc) {
    const auto* frame = roundedFrame(window);
    if (!frame || !frame->stroke) return;
    RECT bounds{};
    POINT origin{};
    if (!GetWindowRect(window, &bounds) || !ClientToScreen(surface, &origin)) return;
    const int saved = SaveDC(dc);
    if (!saved) return;
    OffsetViewportOrgEx(dc, bounds.left - origin.x, bounds.top - origin.y, nullptr);
    SetDCBrushColor(dc, frame->outline);
    FillRgn(dc, frame->stroke, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    RestoreDC(dc, saved);
}

void paintChromeFrame(HWND window, COLORREF color, COLORREF outline) {
    if (IsIconic(window)) return;
    RECT frame{}, client{};
    POINT origin{};
    if (!GetWindowRect(window, &frame) || !GetClientRect(window, &client) || !ClientToScreen(window, &origin)) return;
    OffsetRect(&client, origin.x - frame.left, origin.y - frame.top);
    OffsetRect(&frame, -frame.left, -frame.top);
    if (const auto dc = GetWindowDC(window)) {
        ExcludeClipRect(dc, client.left, client.top, client.right, client.bottom);
        fillChrome(dc, frame, color);
        if (!IsZoomed(window)) {
            paintChromeOutline(dc, frame, outline);
            if (const auto* shape = roundedFrame(window); shape && shape->stroke) {
                SetDCBrushColor(dc, outline);
                FillRgn(dc, shape->stroke, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
            }
        }
        ReleaseDC(window, dc);
    }
}

void setChromeWindowCorners(HWND window, bool rounded, CornerTarget target) {
    if (!window) return;
    rounded = rounded && selectedCorners.rounded(target);
    if (legacyChrome) {
        setRoundedWindowRegion(window, rounded, ui::windowCornerDiameter);
        return;
    }
    const auto style = GetWindowLongPtrW(window, GWL_STYLE);
    const bool customShape = (style & WS_CHILD) ||
        ((style & WS_POPUP) && !(style & (WS_CAPTION | WS_THICKFRAME)));
    const auto preference = !customShape && rounded ? chromeWindowCorner : DWMWCP_DONOTROUND;
    DwmSetWindowAttribute(window, DWMWA_WINDOW_CORNER_PREFERENCE, &preference, sizeof(preference));
    if (customShape) setRoundedWindowRegion(window, rounded, ui::windowCornerDiameter);
}

void setCompactChromeCorners(HWND window, bool rounded, COLORREF outline, COLORREF face) {
    setRoundedWindowRegion(window, rounded && selectedCorners.rounded(CornerTarget::Viewer),
                           ui::windowCornerDiameter, outline, ChromeResize::PaintViewerFrame, face);
}

bool composingChromeResize(HWND window) {
    const auto* state = captionState(window);
    return state && state->sizing;
}

bool composeChromeResize(HWND window, HDC buffer, SIZE extent, const std::function<void(HDC, RECT)>& paintClient) {
    const auto* state = captionState(window);
    if (!state || !state->sizing) return false;
    const CaptionLayout layout(window, extent);
    if (IsRectEmpty(&layout.title) || IsRectEmpty(&layout.client)) return false;
    const int saved = SaveDC(buffer);
    if (!saved) return false;
    struct RestoreBuffer {
        HDC dc;
        int saved;
        ~RestoreBuffer() { RestoreDC(dc, saved); }
    } restore{buffer, saved};
    state->paint(window, buffer, layout, GetActiveWindow() == window);
    const auto& client = layout.client;
    IntersectClipRect(buffer, client.left, client.top, client.right, client.bottom);
    OffsetViewportOrgEx(buffer, client.left, client.top, nullptr);
    paintClient(buffer, {0, 0, client.right - client.left, client.bottom - client.top});
    return true;
}

bool presentChromeResize(HWND window, HDC buffer, SIZE extent) {
    const auto dc = GetDCEx(window, nullptr, DCX_WINDOW | DCX_CACHE | DCX_CLIPCHILDREN);
    if (!dc) return false;
    const bool presented = BitBlt(dc, 0, 0, extent.cx, extent.cy, buffer, 0, 0, SRCCOPY) != FALSE;
    GdiFlush();
    ReleaseDC(window, dc);
    return presented;
}

void prepareLayeredFrame(BYTE* pixels, int stride, SIZE size, int diameter, COLORREF outline, FrameCorners corners) {
    const int corner = (diameter + 1) / 2;
    GdiFlush();
    auto* bgra = reinterpret_cast<std::uint32_t*>(pixels);
    for (LONG y = 0; y < size.cy; ++y) {
        auto* row = bgra + static_cast<size_t>(y) * stride;
        for (LONG x = 0; x < size.cx; ++x) row[x] |= 0xff000000;
    }
    for (int y = 0; y < corner; ++y) {
        for (int x = 0; x < corner; ++x) {
            const auto [outer, stroke] = cornerCoverage(x, y, diameter);
            for (const auto row : {static_cast<LONG>(y), size.cy - y - 1}) {
                if (row != y && corners == FrameCorners::TopOnly) break;
                for (const auto col : {static_cast<LONG>(x), size.cx - x - 1}) {
                    auto& pixel = bgra[static_cast<size_t>(row) * stride + col];
                    pixel = cornerPixel({outer, outline == CLR_INVALID ? 0u : stroke}, outline,
                        RGB((pixel >> 16) & 255, (pixel >> 8) & 255, pixel & 255), false);
                }
            }
        }
    }
}

bool presentLayeredChromeResize(HWND window, HDC buffer, BYTE* pixels, int stride, const RECT& bounds,
                                COLORREF viewerOutline) {
    auto* frame = roundedFrame(window);
    const COLORREF outline = frame ? frame->outline : viewerOutline;
    if (outline == CLR_INVALID) return false;
    SIZE size{bounds.right - bounds.left, bounds.bottom - bounds.top};
    const int diameterDip = frame ? frame->diameterDip : preferredCornerDiameter(CornerTarget::Viewer);
    const int diameter = MulDiv(diameterDip, windowDpi(window), 96);
    if (size.cx < diameter + 1 || size.cy < diameter + 1) return false;
    prepareLayeredFrame(pixels, stride, size, diameter, outline);
    const auto style = GetWindowLongPtrW(window, GWL_EXSTYLE);
    if (!(style & WS_EX_LAYERED)) {
        SetLastError(ERROR_SUCCESS);
        if (!SetWindowLongPtrW(window, GWL_EXSTYLE, style | WS_EX_LAYERED) && GetLastError() != ERROR_SUCCESS)
            return false;
        if (frame) {
            frame->layeredResize = true;
            frame->hideFringe();
            frame->clipSize = {};
            applyRoundedRegion(window, nullptr, false);
        }
    }
    // Submit just after the compositor consumes the previous frame. A
    // width change in the middle of a composition pass can clip its old
    // bitmap even when UpdateLayeredWindow already has all the new pixels.
    if (viewerOutline != CLR_INVALID && (style & WS_EX_LAYERED)) DwmFlush();
    POINT target{bounds.left, bounds.top}, source{};
    BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    if (UpdateLayeredWindow(window, nullptr, &target, &size, buffer, &source, 0, &blend, ULW_ALPHA)) return true;
    endLayeredChromeResize(window);
    return false;
}

void endLayeredChromeResize(HWND window) {
    auto* frame = roundedFrame(window);
    if (frame && !frame->layeredResize) return;
    const auto style = GetWindowLongPtrW(window, GWL_EXSTYLE);
    if (style & WS_EX_LAYERED)
        SetWindowLongPtrW(window, GWL_EXSTYLE, style & ~static_cast<LONG_PTR>(WS_EX_LAYERED));
    if (frame) {
        frame->layeredResize = false;
        frame->update(window);
    }
}

void showPreparedToolWindow(HWND window, bool highContrast, HWND initialFocus, int show) {
    // WM_NCACTIVATE can paint a caption before the first queued WM_PAINT.
    // Let visible-only controls paint while DWM still holds the new surface.
    const BOOL hide = TRUE;
    const bool held = !highContrast &&
        SUCCEEDED(DwmSetWindowAttribute(window, DWMWA_CLOAK, &hide, sizeof(hide)));
    ShowWindow(window, show);
    if (initialFocus) SetFocus(initialFocus);
    RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_FRAME | RDW_ALLCHILDREN | RDW_UPDATENOW);
    if (held) {
        GdiFlush();
        const BOOL reveal = FALSE;
        const HRESULT result = DwmSetWindowAttribute(window, DWMWA_CLOAK, &reveal, sizeof(reveal));
        if (FAILED(result)) {
            // Do not retain an unreachable window on compositor failure.
            PostMessageW(window, WM_CLOSE, 0, 0);
            return;
        }
    }
    if (menuDiagnosticsActive()) {
        char kind[64]{};
        GetClassNameA(window, kind, static_cast<int>(std::size(kind)));
        menuDiagnostic("first-paint class=%s held=%d pending=%d", kind, held, GetUpdateRect(window, nullptr, FALSE));
    }
}

void styleChromeWindow(HWND window, COLORREF chrome, bool dark, bool highContrast,
                       CornerTarget target, ChromeResize resize) {
    const auto palette = chromePalette(dark, highContrast);
    const COLORREF background = highContrast ? DWMWA_COLOR_DEFAULT : chrome;
    const COLORREF foreground = highContrast ? DWMWA_COLOR_DEFAULT : palette.text;
    BOOL composition = FALSE;
    const bool themed = !highContrast && IsThemeActive() &&
        SUCCEEDED(DwmIsCompositionEnabled(&composition)) && composition;
    const BOOL darkCaption = dark && !highContrast;
    const HRESULT titleResult = themed && !legacyChrome ?
        DwmSetWindowAttribute(window, DWMWA_CAPTION_COLOR, &background, sizeof(background)) : E_NOTIMPL;
    const HRESULT darkResult = themed && !legacyChrome ?
        DwmSetWindowAttribute(window, DWMWA_USE_IMMERSIVE_DARK_MODE, &darkCaption, sizeof(darkCaption)) : E_NOTIMPL;
    const bool rounded = selectedCorners.rounded(target);
    const auto corner = rounded ? chromeWindowCorner : DWMWCP_DONOTROUND;
    const HRESULT cornerResult = themed && !legacyChrome ?
        DwmSetWindowAttribute(window, DWMWA_WINDOW_CORNER_PREFERENCE, &corner,
                              sizeof(corner)) : E_NOTIMPL;
    const bool custom = !highContrast && (legacyChrome ||
        (themed && (FAILED(titleResult) || FAILED(darkResult) || FAILED(cornerResult))));
    auto* state = captionState(window);
    if (custom) {
        if (!legacyChrome) {
            const auto preference = DWMWCP_DONOTROUND;
            DwmSetWindowAttribute(window, DWMWA_WINDOW_CORNER_PREFERENCE, &preference, sizeof(preference));
        }
        const auto outline = dark ? ui::darkWindowOutline : ui::lightWindowOutline;
        if (!state) {
            const auto style = GetWindowLongPtrW(window, GWL_STYLE);
            state = new (std::nothrow) CaptionState{palette, chrome, outline, style & WS_CAPTION};
            if (!state) return;
            if (!SetWindowSubclass(window, captionProc, 1, reinterpret_cast<DWORD_PTR>(state))) {
                delete state;
                return;
            }
            RECT previousClient{}, previousWindow{};
            const bool fixedDialog = !(style & WS_THICKFRAME) && !IsWindowVisible(window) &&
                GetClientRect(window, &previousClient) && GetWindowRect(window, &previousWindow);
            setChromeNonClientRendering(window, false);
            SetWindowLongPtrW(window, GWL_STYLE, style & ~static_cast<LONG_PTR>(WS_CAPTION));
            SetWindowPos(window, nullptr, 0, 0, 0, 0,
                         SWP_FRAMECHANGED | SWP_NOSIZE | SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
            RECT client{};
            if (fixedDialog && GetClientRect(window, &client)) {
                const LONG width = previousClient.right - client.right;
                const LONG height = previousClient.bottom - client.bottom;
                if (width || height)
                    SetWindowPos(window, nullptr, previousWindow.left - width / 2, previousWindow.top - height / 2,
                                 previousWindow.right - previousWindow.left + width,
                                 previousWindow.bottom - previousWindow.top + height, SWP_NOZORDER | SWP_NOACTIVATE);
            }
        }
        state->palette = palette;
        state->background = chrome;
        state->outline = outline;
        state->composeResize = resize == ChromeResize::ComposeFrame;
        setRoundedWindowRegion(window, rounded, ui::windowCornerDiameter, outline, resize, chrome);
    } else {
        if (state) {
            if (state->pressed && GetCapture() == window) ReleaseCapture();
            const auto nativeCaption = state->nativeCaption;
            RemoveWindowSubclass(window, captionProc, 1);
            delete state;
            const auto style = GetWindowLongPtrW(window, GWL_STYLE);
            SetWindowLongPtrW(window, GWL_STYLE, style | nativeCaption);
            setChromeNonClientRendering(window, true);
            setCompactChromeCorners(window, false, CLR_INVALID, CLR_INVALID);
            SetWindowPos(window, nullptr, 0, 0, 0, 0,
                         SWP_FRAMECHANGED | SWP_NOSIZE | SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
        if (!legacyChrome) {
            DwmSetWindowAttribute(window, DWMWA_USE_IMMERSIVE_DARK_MODE, &darkCaption, sizeof(darkCaption));
            DwmSetWindowAttribute(window, DWMWA_CAPTION_COLOR, &background, sizeof(background));
            DwmSetWindowAttribute(window, DWMWA_TEXT_COLOR, &foreground, sizeof(foreground));
            DwmSetWindowAttribute(window, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));
        }
    }
    if (menuDiagnosticsActive()) {
        char kind[64]{};
        GetClassNameA(window, kind, static_cast<int>(std::size(kind)));
        menuDiagnostic("caption class=%s tier=%d dpi=%u caption=0x%08lx dark=0x%08lx corner=0x%08lx",
                       kind, custom ? 2 : themed ? 1 : 3, windowDpi(window), static_cast<unsigned long>(titleResult),
                       static_cast<unsigned long>(darkResult), static_cast<unsigned long>(cornerResult));
    }
    RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_FRAME);
}

} // namespace ippview
