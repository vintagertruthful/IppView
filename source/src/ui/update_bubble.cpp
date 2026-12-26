#include "update_bubble.h"
#include "chrome_glyph.h"
#include "localization.h"
#include <commctrl.h>
#include <cmath>

namespace ippview {
namespace {
constexpr wchar_t bubbleClass[] = L"IppView.UpdateNotice";
constexpr UINT repaint = WM_APP + 1;
constexpr int open = static_cast<int>(BubbleChoice::Open);
constexpr int later = static_cast<int>(BubbleChoice::Later);
constexpr int closeButton = static_cast<int>(BubbleChoice::Close);

void label(HDC dc, HFONT font, const wchar_t* text, RECT box, COLORREF color, UINT style = DT_LEFT) {
    const auto saved = SelectObject(dc, font);
    SetTextColor(dc, color);
    SetBkMode(dc, TRANSPARENT);
    DrawTextW(dc, text, -1, &box, DT_SINGLELINE | DT_NOPREFIX | DT_VCENTER | DT_END_ELLIPSIS | style);
    SelectObject(dc, saved);
}
} // namespace

int UpdateBubble::dip(int n) const { return static_cast<int>(std::lround(dpi_ * n)); }

void UpdateBubble::hide() {
    if (panel_) DestroyWindow(panel_);
}

bool UpdateBubble::paused() const {
    if (!panel_) return false;
    POINT cursor{};
    RECT bounds{};
    return IsChild(panel_, GetFocus()) || IsChild(panel_, GetCapture()) ||
           (GetCursorPos(&cursor) && GetWindowRect(panel_, &bounds) && PtInRect(&bounds, cursor));
}

void UpdateBubble::place(HWND parent, RECT area, float dpi, const ChromePalette& colors, HFONT body, HFONT heading,
                         bool highContrast, const UpdateView& view) {
    theme_ = colors;
    dpi_ = dpi;
    body_ = body;
    heading_ = heading;
    contrast_ = highContrast;
    failure_ = view.phase == UpdatePhase::Error;
    title_ = failure_ ? view.message : std::wstring(tr(L"发现新版本")) + L" " + view.version + L" Beta";
    note_ = view.notes.empty() ? tr(L"打开更新选项查看详情。") : view.notes;
    const int inset = dip(12);
    const int w = std::min<int>(area.right - area.left - 2 * inset, dip(326)), h = dip(120);
    if (w < dip(218) || area.bottom - area.top < h + inset) { hide(); return; }
    if (!panel_) {
        HINSTANCE instance = GetModuleHandleW(nullptr);
        static const ATOM atom = [instance] {
            WNDCLASSW wc{};
            wc.hInstance = instance;
            wc.lpszClassName = bubbleClass;
            wc.lpfnWndProc = procedure;
            wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            return RegisterClassW(&wc);
        }();
        if (!atom || !CreateWindowExW(WS_EX_LAYERED | WS_EX_CONTROLPARENT, bubbleClass, title_.c_str(), WS_CHILD,
            0, 0, w, h, parent, nullptr, instance, this)) return;
        for (int id : {open, later, closeButton}) {
            const auto b = CreateWindowExW(0, L"BUTTON", nullptr, WS_CHILD | WS_TABSTOP | BS_OWNERDRAW,
                0, 0, 1, 1, panel_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance, nullptr);
            if (!b || !SetWindowSubclass(b, buttonProc, 1, reinterpret_cast<DWORD_PTR>(this))) { hide(); return; }
        }
    }
    SetWindowPos(panel_, HWND_TOP, area.right - w - inset, area.bottom - h - inset, w, h, SWP_NOACTIVATE);
    SetWindowTextW(panel_, title_.c_str());
    const int buttonWidth = std::min(dip(116), (w - 2 * inset - dip(6)) / 2);
    const auto place = [&](int id, const wchar_t* text, int x, int y, int width, bool visible) {
        const HWND control = GetDlgItem(panel_, id);
        SetWindowTextW(control, text);
        SetWindowPos(control, nullptr, x, y, width, dip(32), SWP_NOZORDER | SWP_NOACTIVATE |
                     (visible ? SWP_SHOWWINDOW : SWP_HIDEWINDOW));
    };
    place(open, failure_ ? tr(L"重试") : tr(L"查看更新"), inset, dip(76), buttonWidth, true);
    place(later, tr(L"稍后提醒"), inset + buttonWidth + dip(6), dip(76), buttonWidth, !failure_);
    place(closeButton, tr(L"关闭"), w - dip(39), dip(4), dip(32), true);
    paint();
}

void UpdateBubble::paint(HDC print) {
    RECT client{};
    if (!panel_ || !GetClientRect(panel_, &client) || IsRectEmpty(&client)) return;
    const int w = client.right, h = client.bottom;
    ChromeSurface surface;
    if (!surface.resize(nullptr, w, h)) return;
    auto dc = surface.dc;
    SetDCBrushColor(dc, theme_.chrome);
    FillRect(dc, &client, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    if (failure_) {
        const auto saved = SelectObject(dc, heading_);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, theme_.text);
        RECT box{dip(14), 0, w - dip(40), 0};
        constexpr UINT flags = DT_NOPREFIX | DT_WORDBREAK;
        DrawTextW(dc, title_.c_str(), -1, &box, flags | DT_CALCRECT);
        box.top = std::max<LONG>(dip(4), (dip(76) - box.bottom) / 2);
        box.right = w - dip(40);
        box.bottom = dip(74);
        DrawTextW(dc, title_.c_str(), -1, &box, flags);
        SelectObject(dc, saved);
    } else {
        label(dc, heading_, title_.c_str(), {dip(14), dip(7), w - dip(40), dip(35)}, theme_.text);
        label(dc, body_, note_.c_str(), {dip(14), dip(36), w - dip(14), dip(64)}, theme_.subtle);
    }
    for (int id : {open, later, closeButton}) {
        const auto button = GetDlgItem(panel_, id);
        if (!button || !(GetWindowLongPtrW(button, GWL_STYLE) & WS_VISIBLE)) continue;
        RECT box{};
        GetWindowRect(button, &box);
        MapWindowPoints(HWND_DESKTOP, panel_, reinterpret_cast<POINT*>(&box), 2);
        const bool pressed = (SendMessageW(button, BM_GETSTATE, 0, 0) & BST_PUSHED) != 0;
        const auto fill = id == open ? primaryButtonFace(button, theme_, contrast_) :
            pressed ? theme_.pressed : hot_ == button ? theme_.hover : theme_.chrome;
        const auto text = id == open ? theme_.accentText : theme_.text;
        roundChrome(dc, box, dip(ui::buttonDiameter), fill, id == later ? theme_.border : fill);
        if (id == closeButton) drawChromeGlyph(dc, box, Glyph::Close, dpi_, text, fill);
        else {
            wchar_t caption[64]{};
            GetWindowTextW(button, caption, 64);
            label(dc, body_, caption, box, text, DT_CENTER);
        }
        drawKeyboardFocus(button, dc, box, text);
    }
    GdiFlush();
    SIZE size{w, h};
    prepareLayeredFrame(surface.pixels, surface.width, size, dip(preferredCornerDiameter(CornerTarget::Messages)),
                        contrast_ ? theme_.text : theme_.border);
    if (print) BitBlt(print, 0, 0, w, h, dc, 0, 0, SRCCOPY);
    else {
        POINT origin{};
        BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        if (UpdateLayeredWindow(panel_, nullptr, nullptr, &size, dc, &origin, 0, &blend, ULW_ALPHA) &&
            !IsWindowVisible(panel_)) ShowWindow(panel_, SW_SHOWNOACTIVATE);
    }
}

LRESULT CALLBACK UpdateBubble::buttonProc(HWND button, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data) {
    auto& bubble = *reinterpret_cast<UpdateBubble*>(data);
    // UpdateLayeredWindow supplies every pixel. Native buttons are only input
    // and accessibility targets, so their erase brush must not cover the DIB.
    if (msg == WM_ERASEBKGND) return TRUE;
    if (msg == WM_PRINT || msg == WM_PRINTCLIENT) return 0;
    if (msg == WM_PAINT) {
        ValidateRect(button, nullptr);
        return 0;
    }
    if (msg == WM_MOUSEMOVE && bubble.hot_ != button) {
        bubble.hot_ = button;
        TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, button, 0};
        TrackMouseEvent(&track);
        PostMessageW(bubble.panel_, repaint, 0, 0);
    }
    if (msg == WM_MOUSELEAVE && bubble.hot_ == button) bubble.hot_ = nullptr;
    if (msg == WM_KEYDOWN && (wp == VK_RETURN || wp == VK_ESCAPE)) {
        SendMessageW(bubble.panel_, WM_COMMAND, wp == VK_ESCAPE ? closeButton : GetDlgCtrlID(button), 0);
        return 0;
    }
    if (msg == WM_NCDESTROY) RemoveWindowSubclass(button, buttonProc, id);
    const auto result = DefSubclassProc(button, msg, wp, lp);
    if (bubble.panel_ && (msg == WM_MOUSELEAVE || msg == BM_SETSTATE || msg == WM_SETFOCUS || msg == WM_KILLFOCUS))
        PostMessageW(bubble.panel_, repaint, 0, 0);
    return result;
}

LRESULT CALLBACK UpdateBubble::procedure(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* self = static_cast<UpdateBubble*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        self->panel_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    auto* self = reinterpret_cast<UpdateBubble*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (self) switch (msg) {
    case WM_COMMAND:
        if (HIWORD(wp) == BN_CLICKED)
            PostMessageW(GetParent(hwnd), updateBubbleClick, LOWORD(wp), reinterpret_cast<LPARAM>(hwnd));
        return 0;
    // The one layered bitmap already includes all three owner-drawn controls.
    case WM_PRINT:
    case WM_PRINTCLIENT: self->paint(reinterpret_cast<HDC>(wp)); return 0;
    case WM_DRAWITEM: return TRUE;
    case repaint: self->paint(nullptr); return 0;
    case WM_NCDESTROY: self->panel_ = self->hot_ = nullptr; break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace ippview
