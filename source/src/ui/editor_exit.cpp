#include "windows_compat.h"
#include "image_editor.h"

#include "chrome_glyph.h"
#include "chrome_theme.h"
#include "confirm_removal.h"
#include "localization.h"
#include "ui_font.h"
#include <commctrl.h>

namespace ippview {
namespace {
constexpr int confirmationDialog = 4100, proceed = 4101, question = 4102;

struct Confirmation {
    bool dark, highContrast;
    CornerTarget target;
    const wchar_t *title, *prompt, *cancel, *action;
    bool destructive = true;
    ChromePalette theme{chromePalette(dark, highContrast)};
    UINT dpi{96};
    HFONT font{};
    HWND hovered{};

    ~Confirmation() { if (font) DeleteObject(font); }

    int dip(int value) const { return MulDiv(value, dpi, 96); }

    void layout(HWND hwnd, HWND owner = nullptr) {
        RECT client{}, box{};
        GetClientRect(hwnd, &client);
        GetWindowRect(hwnd, &box);
        // A 1507-compatible build can run on a per-monitor-aware desktop. Size
        // from the installed caption, whose borders may differ from system DPI.
        const int desiredWidth = dip(target == CornerTarget::Editor ? 356 : 420);
        if (client.right != desiredWidth) {
            const int width = box.right - box.left + desiredWidth - client.right;
            if (owner) centerChromeWindow(hwnd, owner, width, box.bottom - box.top);
            else SetWindowPos(hwnd, nullptr, 0, 0, width, box.bottom - box.top,
                              SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
            GetClientRect(hwnd, &client);
            GetWindowRect(hwnd, &box);
        }
        const int margin = dip(20), gap = dip(10);
        const int width = client.right - margin * 2;
        const int half = (width - gap) / 2;
        const auto previous = font;
        font = createUiFont(dip(ui::heading));
        SendDlgItemMessageW(hwnd, question, WM_SETFONT, reinterpret_cast<WPARAM>(font), FALSE);
        if (previous) DeleteObject(previous);

        // Match the static control's word breaking, including filenames without spaces.
        RECT text{0, 0, width, 0};
        const HDC dc = GetDC(hwnd);
        const auto oldFont = SelectObject(dc, font);
        DrawTextW(dc, prompt, -1, &text, DT_CALCRECT | DT_WORDBREAK | DT_EDITCONTROL | DT_NOPREFIX);
        SelectObject(dc, oldFont);
        ReleaseDC(hwnd, dc);
        const int height = std::max<int>(dip(116), text.bottom + 3 * margin + dip(ui::button));
        if (height != client.bottom) {
            const int outerHeight = box.bottom - box.top + height - client.bottom;
            if (owner) centerChromeWindow(hwnd, owner, box.right - box.left, outerHeight);
            else SetWindowPos(hwnd, nullptr, box.left, box.top, box.right - box.left, outerHeight,
                              SWP_NOZORDER | SWP_NOACTIVATE);
            GetClientRect(hwnd, &client);
        }
        const int top = client.bottom - margin - dip(ui::button);
        const int y = std::max<int>(0, (top - text.bottom) / 2);
        MoveWindow(GetDlgItem(hwnd, question), margin, y, width, top - y, FALSE);
        MoveWindow(GetDlgItem(hwnd, IDOK), margin, top, half, dip(ui::button), FALSE);
        MoveWindow(GetDlgItem(hwnd, proceed), margin + half + gap, top, width - half - gap, dip(ui::button), FALSE);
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
        const auto ink = highlight || (keep && !pressed) ? theme.accentText : keep ? theme.text : destructive ? theme.danger : theme.accent;
        auto box = item.rcItem;
        fillChrome(item.hDC, box, theme.chrome);
        roundChrome(item.hDC, box, dip(ui::buttonDiameter), face, keep && !pressed ? face : theme.border);
        InflateRect(&box, -dip(6), -dip(2));
        drawUiTextOnSurface(item.hDC, font, box, keep ? cancel : action, ink, face, DT_CENTER);
        drawKeyboardFocus(item.hwndItem, item.hDC, item.rcItem, ink);
    }
};

LRESULT CALLBACK confirmationButton(HWND button, UINT message, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data) {
    auto& state = *reinterpret_cast<Confirmation*>(data);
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
    if (message == WM_NCDESTROY) RemoveWindowSubclass(button, confirmationButton, id);
    return DefSubclassProc(button, message, wp, lp);
}

INT_PTR CALLBACK confirmationProc(HWND hwnd, UINT message, WPARAM wp, LPARAM lp) {
    if (message == WM_INITDIALOG) {
        auto& state = *reinterpret_cast<Confirmation*>(lp);
        SetWindowLongPtrW(hwnd, DWLP_USER, lp);
        SetWindowTextW(hwnd, state.title);
        SetDlgItemTextW(hwnd, question, state.prompt);
        SetDlgItemTextW(hwnd, IDOK, state.cancel);
        SetDlgItemTextW(hwnd, proceed, state.action);
        for (int id : {IDOK, proceed})
            SetWindowSubclass(GetDlgItem(hwnd, id), confirmationButton, 1, reinterpret_cast<DWORD_PTR>(&state));
        const HWND owner = GetWindow(hwnd, GW_OWNER);
        state.dpi = windowDpi(owner);
        // Put the hidden dialog on its owner's monitor before measuring the frame.
        centerChromeWindow(hwnd, owner, state.dip(356), state.dip(116));
        styleChromeWindow(hwnd, state.theme.chrome, state.dark, state.highContrast, state.target);
        state.layout(hwnd, owner);
        // Present the caption, prompt and both owner-drawn buttons together.
        showPreparedToolWindow(hwnd, state.highContrast, GetDlgItem(hwnd, IDOK));
        return FALSE;
    }
    const auto state = reinterpret_cast<Confirmation*>(GetWindowLongPtrW(hwnd, DWLP_USER));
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
        if (LOWORD(wp) == proceed && HIWORD(wp) == BN_CLICKED && lp &&
            reinterpret_cast<HWND>(lp) == GetDlgItem(hwnd, proceed)) {
            EndDialog(hwnd, proceed);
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
    case WM_CTLCOLORBTN:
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

bool ask(HWND owner, Confirmation& state) {
    if (!IsWindowEnabled(owner)) return false;
    return DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(confirmationDialog), owner, confirmationProc,
                           reinterpret_cast<LPARAM>(&state)) == proceed;
}
} // namespace

bool confirmDiscardEdits(HWND owner, bool dark, bool highContrast) {
    Confirmation state{dark, highContrast, CornerTarget::Editor, tr(L"退出编辑"),
                       tr(L"还有未保存的编辑。放弃这些更改？"), tr(L"继续编辑"), tr(L"放弃更改")};
    return ask(owner, state);
}

bool confirmRemoval(HWND owner, bool dark, bool highContrast,
                    const wchar_t* title, const wchar_t* prompt, const wchar_t* action) {
    Confirmation state{dark, highContrast, CornerTarget::Messages, title, prompt, tr(L"取消"), action};
    return ask(owner, state);
}

bool confirmUpdate(HWND owner, bool dark, bool highContrast, bool portable) {
    Confirmation state{dark, highContrast, CornerTarget::Messages, tr(L"软件更新"),
        portable ? tr(L"将关闭 IppView，更新便携版并重新启动。继续吗？") :
                   tr(L"将关闭 IppView 并打开安装器。继续吗？"),
        tr(L"取消"), portable ? tr(L"更新并重启") : tr(L"安装更新"), false};
    return ask(owner, state);
}

} // namespace ippview
