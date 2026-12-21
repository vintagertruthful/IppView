#include "windows_compat.h"
#include "image_editor.h"

#include "chrome_glyph.h"
#include "chrome_theme.h"
#include "localization.h"
#include "ui_font.h"
#include <commctrl.h>

namespace ippview {
namespace {
constexpr int exitDialog = 4100, discard = 4101, question = 4102;

struct ExitDialog {
    bool dark, highContrast;
    ChromePalette theme;
    UINT dpi{96};
    HFONT font{};
    HWND hovered{};

    ~ExitDialog() { if (font) DeleteObject(font); }

    int dip(int value) const { return MulDiv(value, dpi, 96); }

    void layout(HWND hwnd) {
        RECT client{};
        GetClientRect(hwnd, &client);
        const int margin = dip(20), gap = dip(10);
        const int width = client.right - margin * 2;
        const int half = (width - gap) / 2;
        const int top = client.bottom - margin - dip(ui::button);
        const auto previous = font;
        font = createUiFont(dip(ui::heading));
        SendDlgItemMessageW(hwnd, question, WM_SETFONT, reinterpret_cast<WPARAM>(font), FALSE);
        if (previous) DeleteObject(previous);
        MoveWindow(GetDlgItem(hwnd, question), margin, 0, width, top, FALSE);
        MoveWindow(GetDlgItem(hwnd, IDOK), margin, top, half, dip(ui::button), FALSE);
        MoveWindow(GetDlgItem(hwnd, discard), margin + half + gap, top, width - half - gap, dip(ui::button), FALSE);
        RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
    }

    void paint(const DRAWITEMSTRUCT& item) const {
        const bool keep = item.CtlID == IDOK;
        const bool pressed = (item.itemState & ODS_SELECTED) != 0;
        const bool hot = item.hwndItem == hovered;
        const bool highlight = highContrast && (keep || pressed || hot);
        const auto face = highlight ? theme.selected : pressed ? theme.pressed :
            keep ? primaryButtonFace(item.hwndItem, theme, highContrast) :
            hot || hasKeyboardFocus(item.hwndItem) ? theme.hover : theme.chrome;
        const auto ink = highlight || (keep && !pressed) ? theme.accentText : keep ? theme.text : theme.danger;
        auto box = item.rcItem;
        fillChrome(item.hDC, box, theme.chrome);
        roundChrome(item.hDC, box, dip(ui::buttonDiameter), face, keep && !pressed ? face : theme.border);
        InflateRect(&box, -dip(6), -dip(2));
        drawUiTextOnSurface(item.hDC, font, box, translate(keep ? L"继续编辑" : L"放弃更改"), ink, face, DT_CENTER);
        if (highContrast) drawKeyboardFocus(item.hwndItem, item.hDC, item.rcItem, ink);
    }
};

LRESULT CALLBACK exitButton(HWND button, UINT message, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data) {
    auto& state = *reinterpret_cast<ExitDialog*>(data);
    // Owner-drawn buttons do not report DLGC_DEFPUSHBUTTON. Enter follows the focused action.
    if (message == WM_GETDLGCODE && lp && wp == VK_RETURN)
        return DLGC_BUTTON | DLGC_WANTMESSAGE;
    if (message == WM_KEYDOWN && wp == VK_RETURN) {
        if (!(lp & (1L << 30))) SendMessageW(button, BM_CLICK, 0, 0);
        return 0;
    }
    if (message == WM_MOUSEMOVE && state.hovered != button) {
        TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, button, 0};
        if (TrackMouseEvent(&track)) state.hovered = button;
        InvalidateRect(button, nullptr, FALSE);
    }
    if (message == WM_MOUSELEAVE) {
        if (state.hovered == button) state.hovered = nullptr;
        InvalidateRect(button, nullptr, FALSE);
    }
    if (message == WM_NCDESTROY) RemoveWindowSubclass(button, exitButton, id);
    return DefSubclassProc(button, message, wp, lp);
}

INT_PTR CALLBACK exitProc(HWND hwnd, UINT message, WPARAM wp, LPARAM lp) {
    if (message == WM_INITDIALOG) {
        auto& state = *reinterpret_cast<ExitDialog*>(lp);
        SetWindowLongPtrW(hwnd, DWLP_USER, lp);
        SetWindowTextW(hwnd, tr(L"退出编辑"));
        SetDlgItemTextW(hwnd, question, tr(L"还有未保存的编辑。放弃这些更改？"));
        SetDlgItemTextW(hwnd, IDOK, tr(L"继续编辑"));
        SetDlgItemTextW(hwnd, discard, tr(L"放弃更改"));
        for (int id : {IDOK, discard})
            SetWindowSubclass(GetDlgItem(hwnd, id), exitButton, 1, reinterpret_cast<DWORD_PTR>(&state));
        const HWND owner = GetWindow(hwnd, GW_OWNER);
        state.dpi = windowDpi(owner);
        RECT box{0, 0, state.dip(356), state.dip(116)};
        adjustWindowForDpi(box, static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_STYLE)),
                           static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_EXSTYLE)), state.dpi);
        centerChromeWindow(hwnd, owner, box.right - box.left, box.bottom - box.top);
        styleChromeWindow(hwnd, state.theme.chrome, state.dark, state.highContrast, CornerTarget::Editor);
        state.layout(hwnd);
        SetFocus(GetDlgItem(hwnd, IDOK));
        return FALSE;
    }
    const auto state = reinterpret_cast<ExitDialog*>(GetWindowLongPtrW(hwnd, DWLP_USER));
    if (!state) return FALSE;
    switch (message) {
    case WM_CLOSE:
        EndDialog(hwnd, IDCANCEL);
        return TRUE;
    case WM_COMMAND:
        if (LOWORD(wp) == IDCANCEL || LOWORD(wp) == IDOK) {
            EndDialog(hwnd, IDCANCEL);
            return TRUE;
        }
        if (LOWORD(wp) == discard && HIWORD(wp) == BN_CLICKED && reinterpret_cast<HWND>(lp) == GetDlgItem(hwnd, discard)) {
            EndDialog(hwnd, discard);
            return TRUE;
        }
        break;
    case WM_DPICHANGED: {
        state->dpi = HIWORD(wp);
        const auto& box = *reinterpret_cast<const RECT*>(lp);
        SetWindowPos(hwnd, nullptr, box.left, box.top, box.right - box.left, box.bottom - box.top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        state->layout(hwnd);
        return TRUE;
    }
    case WM_CTLCOLORDLG:
    case WM_CTLCOLORSTATIC: {
        const auto dc = reinterpret_cast<HDC>(wp);
        SetTextColor(dc, state->theme.text);
        SetBkColor(dc, state->theme.chrome);
        SetDCBrushColor(dc, state->theme.chrome);
        return reinterpret_cast<INT_PTR>(GetStockObject(DC_BRUSH));
    }
    case WM_DRAWITEM: {
        auto item = *reinterpret_cast<const DRAWITEMSTRUCT*>(lp);
        paintBuffered(item.hDC, item.rcItem, [&](HDC dc) {
            item.hDC = dc;
            state->paint(item);
        });
        return TRUE;
    }
    }
    return FALSE;
}
} // namespace

bool confirmDiscardEdits(HWND owner, bool dark, bool highContrast) {
    if (!IsWindowEnabled(owner)) return false;
    ExitDialog state{dark, highContrast, chromePalette(dark, highContrast)};
    return DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(exitDialog), owner, exitProc,
                           reinterpret_cast<LPARAM>(&state)) == discard;
}

} // namespace ippview
