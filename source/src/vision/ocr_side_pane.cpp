#include "ocr_side_pane.h"
#include "chrome_glyph.h"
#include "image_actions.h"
#include "localization.h"
#include "vision.h"

#include <commctrl.h>
#include <uxtheme.h>
#include <array>
#include <utility>

namespace ippview {
namespace {
constexpr wchar_t className[] = L"IppView.OcrSidePane";
constexpr UINT_PTR copiedTimer = 1;

HWND control(HWND parent, const wchar_t* type, const wchar_t* text, DWORD style, int id = -1) {
    return CreateWindowExW(0, type, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 1, 1,
        parent, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
}
}

OcrSidePane::~OcrSidePane() { destroy(); }

void OcrSidePane::show(std::span<const VisionItem> words) {
    text_ = visionText(words);
    joined_.clear();
    if (std::ranges::any_of(words, &VisionItem::continuesPrevious)) joined_ = visionText(words, true);
    refreshText();
}

void OcrSidePane::refreshText() {
    copied_ = false;
    if (!edit_) return;
    SetWindowTextW(edit_, displayedText().c_str());
    SendMessageW(edit_, EM_SETSEL, 0, 0);
    SetWindowTextW(copy_, tr(L"复制全部"));
    KillTimer(window_, copiedTimer);
}

bool OcrSidePane::hide() {
    if (!active()) return false;
    text_.clear();
    joined_.clear();
    joinLines_ = false;
    if (edit_) SetWindowTextW(edit_, L"");
    destroy();
    return true;
}

bool OcrSidePane::owns(HWND child) const { return window_ && (child == window_ || IsChild(window_, child)); }

bool OcrSidePane::handlePopup(MSG& message) const {
    return floating_ && owns(message.hwnd) && IsDialogMessageW(window_, &message) != FALSE;
}

void OcrSidePane::destroy() {
    if (window_) DestroyWindow(window_);
    copied_ = false;
    if (background_) DeleteObject(std::exchange(background_, nullptr));
    if (paper_) DeleteObject(std::exchange(paper_, nullptr));
}

void OcrSidePane::layout(HWND owner, RECT box, bool floating, UINT closeMessage, UINT dpi, HFONT body, HFONT heading,
                       bool dark, bool highContrast) {
    if (!active()) return;
    if (IsRectEmpty(&box)) {
        if (window_) ShowWindow(window_, SW_HIDE);
        return;
    }
    if (window_ && (floating_ != floating || dark_ != dark || highContrast_ != highContrast)) {
        const bool hadFocus = owns(GetFocus());
        destroy();
        if (hadFocus) SetFocus(owner);
    }
    owner_ = owner;
    floating_ = floating;
    dark_ = dark;
    highContrast_ = highContrast;
    closeMessage_ = closeMessage;
    dpi_ = dpi;
    body_ = body;
    heading_ = heading;
    colors_ = chromePalette(dark, highContrast);
    if (!window_) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = className;
        if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return;
        const DWORD style = WS_CLIPCHILDREN | WS_CLIPSIBLINGS | (floating ? WS_POPUP : WS_CHILD);
        const DWORD extended = WS_EX_CONTROLPARENT | (floating ? WS_EX_TOOLWINDOW : 0);
        if (!CreateWindowExW(extended, className, L"", style, box.left, box.top, box.right - box.left, box.bottom - box.top,
                            owner, nullptr, wc.hInstance, this)) {
            destroy();
            return;
        }
    }
    if (floating) setChromeWindowCorners(window_, true, CornerTarget::OcrPane);
    SetWindowTextW(label_, tr(L"识别文字"));
    SetWindowTextW(copy_, tr(copied_ ? L"已复制" : L"复制全部"));
    SetWindowTextW(close_, tr(L"关闭文字栏"));
    SetWindowTextW(join_, tr(L"移除换行"));
    SendMessageW(join_, WM_SETFONT, reinterpret_cast<WPARAM>(body_), TRUE);
    SendMessageW(label_, WM_SETFONT, reinterpret_cast<WPARAM>(heading_), TRUE);
    SendMessageW(edit_, WM_SETFONT, reinterpret_cast<WPARAM>(body_), TRUE);
    SendMessageW(edit_, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(dip(7), dip(7)));
    SetWindowPos(window_, HWND_TOP, box.left, box.top, box.right - box.left, box.bottom - box.top,
                 SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_SHOWWINDOW);
    placeControls();
    RedrawWindow(window_, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
}

void OcrSidePane::placeControls() {
    if (!edit_) return;
    RECT box{};
    GetClientRect(window_, &box);
    const int edge = dip(13), width = std::max(0L, box.right - 2 * edge);
    const int button = dip(28), header = dip(43), footer = footerHeight(box.right);
    MoveWindow(label_, edge, dip(13), std::max(0, width - button - dip(5)), dip(22), TRUE);
    MoveWindow(close_, std::max(edge, static_cast<int>(box.right) - edge - button), dip(7), button, button, TRUE);
    MoveWindow(edit_, edge, header, width, std::max(0L, box.bottom - header - footer), TRUE);
    const int copyWidth = std::min(width, dip(125));
    const int joinWidth = footer > dip(44) ? width : width - copyWidth - dip(6);
    MoveWindow(join_, edge, std::max(0L, box.bottom - footer + dip(8)), joinWidth, button, TRUE);
    MoveWindow(copy_, std::max(edge, static_cast<int>(box.right) - edge - copyWidth),
               std::max(0L, box.bottom - dip(36)), copyWidth, button, TRUE);
}

void OcrSidePane::paintButton(const DRAWITEMSTRUCT& item) const {
    auto rect = item.rcItem;
    const auto dc = item.hDC;
    const bool close = item.CtlID == closeId;
    POINT cursor{};
    GetCursorPos(&cursor);
    const bool hover = WindowFromPoint(cursor) == item.hwndItem;
    const bool focused = hasKeyboardFocus(item.hwndItem);
    const bool pressed = item.itemState & ODS_SELECTED;
    const auto face = pressed ? colors_.pressed : hover ? colors_.hover : close ? colors_.chrome : colors_.selected;
    const auto ink = highContrast_ && face == colors_.selected ? colors_.accentText : colors_.text;
    fillChrome(dc, rect, colors_.chrome);
    roundChrome(dc, rect, dip(8), face, focused ? colors_.accent : close ? face : colors_.border);
    if (close) {
        drawChromeGlyph(dc, rect, Glyph::Close, dpi_ / 96.0f, ink, face);
        return;
    }
    const auto previous = SelectObject(dc, body_);
    SetTextColor(dc, ink);
    SetBkMode(dc, TRANSPARENT);
    RECT icon{rect.left + dip(8), rect.top, rect.left + dip(32), rect.bottom};
    drawChromeGlyph(dc, icon, Glyph::Copy, dpi_ / 96.0f, ink, face);
    rect.left = icon.right + dip(2);
    rect.right -= dip(5);
    wchar_t text[80]{};
    GetWindowTextW(item.hwndItem, text, static_cast<int>(std::size(text)));
    DrawTextW(dc, text, -1, &rect, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
    SelectObject(dc, previous);
}

LRESULT CALLBACK OcrSidePane::proc(HWND hwnd, UINT message, WPARAM wp, LPARAM lp) {
    if (message == WM_NCCREATE) {
        auto* pane = static_cast<OcrSidePane*>(reinterpret_cast<const CREATESTRUCTW*>(lp)->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(pane));
        pane->window_ = hwnd;
    }
    auto* pane = reinterpret_cast<OcrSidePane*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    return pane ? pane->message(hwnd, message, wp, lp) : DefWindowProcW(hwnd, message, wp, lp);
}

LRESULT OcrSidePane::message(HWND hwnd, UINT message, WPARAM wp, LPARAM lp) {
    switch (message) {
    case WM_CREATE:
        background_ = CreateSolidBrush(colors_.chrome);
        paper_ = CreateSolidBrush(colors_.canvas);
        label_ = control(hwnd, L"STATIC", tr(L"识别文字"), SS_ENDELLIPSIS);
        edit_ = control(hwnd, L"EDIT", displayedText().c_str(),
                        WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY | ES_NOHIDESEL, textId);
        close_ = control(hwnd, L"BUTTON", tr(L"关闭文字栏"), WS_TABSTOP | BS_OWNERDRAW, closeId);
        join_ = control(hwnd, L"BUTTON", tr(L"移除换行"), WS_TABSTOP | BS_AUTOCHECKBOX, joinId);
        copy_ = control(hwnd, L"BUTTON", tr(L"复制全部"), WS_TABSTOP | BS_OWNERDRAW, copyId);
        if (!label_ || !edit_ || !close_ || !join_ || !copy_) return -1;
        SendMessageW(join_, BM_SETCHECK, joinLines_ ? BST_CHECKED : BST_UNCHECKED, 0);
        if (dark_ && !highContrast_) {
            styleUtilityControls(hwnd, std::array{textId}, {});
            SetWindowTheme(join_, L"", L"");
        }
        return 0;
    case WM_NCHITTEST:
        if (!floating_) {
            const auto edge = SendMessageW(owner_, WM_NCHITTEST, wp, lp);
            if (edge >= HTLEFT && edge <= HTBOTTOMRIGHT) return HTTRANSPARENT;
        }
        break;
    case WM_SIZE: placeControls(); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        const auto dc = BeginPaint(hwnd, &paint);
        RECT box{};
        GetClientRect(hwnd, &box);
        fillChrome(dc, box, colors_.chrome);
        fillChrome(dc, {0, 0, 1, box.bottom}, colors_.border);
        const int rule = std::max(0L, box.bottom - footerHeight(box.right) + 1);
        fillChrome(dc, {dip(13), rule, box.right - dip(13), rule + 1}, colors_.border);
        EndPaint(hwnd, &paint);
        return 0;
    }
    case WM_CTLCOLORSTATIC: case WM_CTLCOLOREDIT:
        SetTextColor(reinterpret_cast<HDC>(wp), colors_.text);
        SetBkColor(reinterpret_cast<HDC>(wp), reinterpret_cast<HWND>(lp) == edit_ ? colors_.canvas : colors_.chrome);
        return reinterpret_cast<LRESULT>(reinterpret_cast<HWND>(lp) == edit_ ? paper_ : background_);
    case WM_DRAWITEM:
        paintButton(*reinterpret_cast<const DRAWITEMSTRUCT*>(lp));
        return TRUE;
    case WM_COMMAND:
        if (HIWORD(wp) != BN_CLICKED) break;
        if (LOWORD(wp) == closeId) {
            PostMessageW(owner_, closeMessage_, 0, 0);
            return 0;
        }
        if (LOWORD(wp) == joinId) {
            joinLines_ = SendMessageW(join_, BM_GETCHECK, 0, 0) == BST_CHECKED;
            refreshText();
            return 0;
        }
        if (LOWORD(wp) == copyId) {
            if (copyText(owner_, displayedText())) {
                copied_ = true;
                SetWindowTextW(copy_, tr(L"已复制"));
                SetTimer(hwnd, copiedTimer, 1200, nullptr);
            }
            return 0;
        }
        break;
    case WM_TIMER:
        if (wp == copiedTimer) {
            KillTimer(hwnd, copiedTimer);
            copied_ = false;
            SetWindowTextW(copy_, tr(L"复制全部"));
            return 0;
        }
        break;
    case WM_CLOSE:
        PostMessageW(owner_, closeMessage_, 0, 0);
        return 0;
    case WM_NCDESTROY:
        window_ = label_ = edit_ = close_ = join_ = copy_ = nullptr;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        break;
    }
    return DefWindowProcW(hwnd, message, wp, lp);
}
} // namespace ippview
