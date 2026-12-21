#include "localization.h"
#include "animation_bar.h"
#include "chrome_glyph.h"
#include "chrome_theme.h"
#include "ui_font.h"

#include <commctrl.h>
#include <shellapi.h>
#include <windowsx.h>
#include <cstdint>
#include <string>
#include <utility>

namespace ippview {
namespace {

constexpr wchar_t className[] = L"IppView.AnimationBar";
constexpr UINT_PTR fadeTimer = 1;
constexpr UINT redrawMessage = WM_APP + 1;
constexpr ULONGLONG hideAfter = ui::overlayIdle;
constexpr int buttonBase = 201, sliderId = 205;
constexpr int countFontSize = 14;
constexpr std::array names{L"上一帧", L"暂停", L"下一帧", L"保存当前帧"};
constexpr std::array actions{AnimationAction::Back, AnimationAction::Toggle, AnimationAction::Next, AnimationAction::Save};

void fill(HDC dc, const RECT& rect, COLORREF color) {
    const HBRUSH brush = CreateSolidBrush(color);
    FillRect(dc, &rect, brush);
    DeleteObject(brush);
}

constexpr unsigned sampleCount = roundedCoverageSamples;

} // namespace

AnimationBar::AnimationBar(HWND owner, HWND canvas, std::function<void(AnimationAction, unsigned)> action,
                           std::function<void(NavigatorPosition)> moved)
    : owner_(owner), canvas_(canvas), action_(std::move(action)), moved_(std::move(moved)) {}

AnimationBar::~AnimationBar() {
    if (IsWindow(window_)) DestroyWindow(window_);
    releaseSurface();
    if (font_) DeleteObject(font_);
}

int AnimationBar::dip(int value) const { return static_cast<int>(std::lround(value * dpi_)); }

bool AnimationBar::create() {
    const auto instance = GetModuleHandleW(nullptr);
    WNDCLASSW wc{};
    wc.lpfnWndProc = windowProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = className;
    if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    window_ = CreateWindowExW(WS_EX_CONTROLPARENT | WS_EX_LAYERED, className, tr(L"动画播放控制"),
        WS_CHILD | WS_CLIPSIBLINGS | WS_CLIPCHILDREN, 0, 0, 1, 1, owner_, nullptr, instance, this);
    if (!window_) return false;
    for (size_t i = 0; i < buttons_.size(); ++i) {
        buttons_[i] = CreateWindowExW(0, L"BUTTON", tr(names[i]), WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
            0, 0, 1, 1, window_, reinterpret_cast<HMENU>(buttonBase + i), instance, nullptr);
        if (!buttons_[i] || !SetWindowSubclass(buttons_[i], buttonProc, 1, reinterpret_cast<DWORD_PTR>(this))) {
            DestroyWindow(std::exchange(window_, nullptr));
            return false;
        }
    }
    slider_ = CreateWindowExW(0, TRACKBAR_CLASSW, tr(L"动画帧进度"), WS_CHILD | WS_VISIBLE | WS_TABSTOP | TBS_NOTICKS,
        0, 0, 1, 1, window_, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(sliderId)), instance, nullptr);
    if (!slider_ || !SetWindowSubclass(slider_, sliderProc, 1, reinterpret_cast<DWORD_PTR>(this))) {
        DestroyWindow(std::exchange(window_, nullptr));
        return false;
    }
    DragAcceptFiles(window_, TRUE);
    return true;
}

void AnimationBar::start(unsigned count) {
    if (!window_ && !create()) return;
    count_ = count;
    layout(size_, dpi_, reserveToolbar_, fixedBottomEdge_);
    SendMessageW(slider_, TBM_SETRANGEMAX, FALSE, count - 1);
    SendMessageW(slider_, TBM_SETPAGESIZE, 0, std::max(1u, (count - 1) / 10));
    update(0, true, false);
    touch();
}

void AnimationBar::update(unsigned index, bool playing, bool seeking) {
    if (!count_) return;
    if (playing != playing_) {
        playing_ = playing;
        SetWindowTextW(buttons_[1], playing ? tr(L"暂停") : tr(L"播放"));
    }
    index_ = index;
    seeking_ = seeking;
    if (!scrubbing_) setSlider(index);
    EnableWindow(buttons_[0], sliderIndex_ > 0);
    EnableWindow(buttons_[2], sliderIndex_ + 1 < count_);
    EnableWindow(buttons_[3], !seeking && !scrubbing_);
    requestRedraw();
}

void AnimationBar::hide() {
    if (!window_) return;
    count_ = 0;
    scrubbing_ = showing_ = false;
    dragGrab_.reset();
    dragMoved_ = false;
    if (contains(GetCapture())) ReleaseCapture();
    KillTimer(window_, fadeTimer);
    showOpacity(0);
}

void AnimationBar::placement(AnimationBarPlacement mode, std::optional<NavigatorPosition> position) {
    mode_ = mode;
    freePosition_ = position;
    layout(size_, dpi_, reserveToolbar_, fixedBottomEdge_);
}

void AnimationBar::layout(Point size, float dpi, bool reserveToolbar, std::optional<int> fixedBottomEdge) {
    size_ = size;
    reserveToolbar_ = reserveToolbar;
    fixedBottomEdge_ = fixedBottomEdge;
    if (dpi_ != dpi && font_) {
        DeleteObject(font_);
        font_ = nullptr;
    }
    dpi_ = dpi;
    const int margin = dip(10), height = dip(68);
    const int width = std::max(1, std::min(dip(348), static_cast<int>(size.x) - 2 * margin));
    origins_ = {margin, margin, std::max(margin, static_cast<int>(size.x) - width - margin),
        std::max(margin, static_cast<int>(size.y) - height - dip(reserveToolbar_ ? 46 : 12))};
    LONG left = (origins_.left + origins_.right) / 2;
    const LONG fixedBottom = fixedBottomEdge_ ? std::max(margin, *fixedBottomEdge_ - height - dip(12)) : origins_.bottom;
    LONG top = mode_ == AnimationBarPlacement::Bottom ? fixedBottom :
        std::min(static_cast<LONG>(dip(42)), origins_.bottom);
    if (mode_ == AnimationBarPlacement::Free && freePosition_) {
        left = origins_.left + MulDiv(origins_.right - origins_.left, freePosition_->x, 10000);
        top = origins_.top + MulDiv(origins_.bottom - origins_.top, freePosition_->y, 10000);
    }
    bounds_ = {left, top, left + width, top + height};
    if (!window_) return;
    if (!font_) font_ = createUiFont(dip(countFontSize), UiWeight::Medium, ANTIALIASED_QUALITY);
    POINT position{left, top};
    MapWindowPoints(canvas_, owner_, &position, 1);
    SetWindowPos(window_, HWND_TOP, position.x, position.y, width, height, SWP_NOACTIVATE);
    const int labelRight = width - dip(12);
    int labelWidth = dip(60);
    if (const auto dc = GetDC(window_)) {
        const auto previous = SelectObject(dc, font_);
        const auto max = std::to_wstring(count_);
        const auto label = max + L" / " + max + L"  …";
        SIZE extent{};
        if (GetTextExtentPoint32W(dc, label.c_str(), static_cast<int>(label.size()), &extent))
            labelWidth = std::max(labelWidth, static_cast<int>(extent.cx) + dip(4));
        SelectObject(dc, previous);
        ReleaseDC(window_, dc);
    }
    countBox_ = {labelRight - labelWidth, 0, labelRight, dip(40)};
    for (size_t i = 0; i < buttons_.size(); ++i) {
        const int x = i == 3 ? countBox_.left - dip(38) : dip(8 + 37 * static_cast<int>(i));
        buttonBoxes_[i] = {x, dip(5), x + dip(36), dip(5) + dip(30)};
        MoveWindow(buttons_[i], x, dip(5), dip(36), dip(30), TRUE);
    }
    sliderBox_ = {dip(10), dip(39), std::max(dip(10) + 1, width - dip(10)), dip(39) + dip(24)};
    MoveWindow(slider_, sliderBox_.left, sliderBox_.top, sliderBox_.right - sliderBox_.left, dip(24), TRUE);
    requestRedraw();
}

void AnimationBar::refreshLanguage() {
    if (!window_) return;
    SetWindowTextW(window_, tr(L"动画播放控制"));
    SetWindowTextW(slider_, tr(L"动画帧进度"));
    for (size_t i = 0; i < buttons_.size(); ++i)
        SetWindowTextW(buttons_[i], i == 1 && !playing_ ? tr(L"播放") : tr(names[i]));
}

void AnimationBar::theme(bool dark, bool highContrast) {
    dark_ = dark;
    contrast_ = highContrast;
    if (window_) {
        requestRedraw();
    }
}

bool AnimationBar::inHoverArea(Point point) const {
    const bool defaultTop = mode_ == AnimationBarPlacement::Top ||
        (mode_ == AnimationBarPlacement::Free && !freePosition_);
    const LONG top = defaultTop ? 0 : bounds_.top - dip(16);
    return point.x >= bounds_.left - dip(16) && point.x < bounds_.right + dip(16) &&
           point.y >= top && point.y < bounds_.bottom + dip(16);
}

bool AnimationBar::contains(HWND window) const {
    return window && (window == window_ || IsChild(window_, window));
}

void AnimationBar::hover(Point point) {
    if (count_ && inHoverArea(point)) touch();
}

void AnimationBar::touch() {
    if (!count_ || IsIconic(owner_)) return;
    interactionAt_ = GetTickCount64();
    fade(true, interactionAt_);
}

void AnimationBar::fade(bool showing, ULONGLONG now) {
    if (std::exchange(showing_, showing) == showing) return;
    const BYTE target = showing ? 255 : 0;
    if (!contrast_ && opacity_ != target && SetTimer(window_, fadeTimer, 16, nullptr)) {
        fadeFrom_ = opacity_;
        fadeAt_ = now;
        return;
    }
    showOpacity(target);
    if (showing) SetTimer(window_, fadeTimer, 90, nullptr);
    else KillTimer(window_, fadeTimer);
}

void AnimationBar::tick() {
    if (IsIconic(owner_)) {
        showing_ = false;
        showOpacity(0);
        KillTimer(window_, fadeTimer);
        return;
    }
    const ULONGLONG now = GetTickCount64();
    POINT cursor{};
    if (GetCursorPos(&cursor)) {
        const HWND hovered = WindowFromPoint(cursor);
        ScreenToClient(canvas_, &cursor);
        if (contains(hovered) || contains(GetCapture()) ||
            (hovered == canvas_ && inHoverArea({static_cast<float>(cursor.x), static_cast<float>(cursor.y)}))) {
            interactionAt_ = now;
            fade(true, now);
        }
    }
    if (now - interactionAt_ >= hideAfter) fade(false, now);
    const BYTE target = showing_ ? 255 : 0;
    if (opacity_ == target) return;
    const BYTE opacity = contrast_ ? target : overlayFadeOpacity(fadeFrom_, showing_, GetTickCount64() - fadeAt_);
    if (opacity != opacity_) showOpacity(opacity);
    if (opacity == target) {
        if (showing_) SetTimer(window_, fadeTimer, 90, nullptr);
        else KillTimer(window_, fadeTimer);
    }
}

void AnimationBar::showOpacity(BYTE opacity) {
    opacity_ = opacity;
    if (!opacity) {
        if (std::exchange(hot_, nullptr)) dirty_ = true;
        ShowWindow(window_, SW_HIDE);
        return;
    }
    present();
}

void AnimationBar::dragTo(POINT point) {
    if (!dragGrab_) return;
    MapWindowPoints(window_, canvas_, &point, 1);
    const LONG x = std::clamp(point.x - dragGrab_->x, origins_.left, origins_.right);
    const LONG y = std::clamp(point.y - dragGrab_->y, origins_.top, origins_.bottom);
    if (x == bounds_.left && y == bounds_.top) return;
    OffsetRect(&bounds_, x - bounds_.left, y - bounds_.top);
    dragMoved_ = true;
    POINT position{x, y};
    MapWindowPoints(canvas_, owner_, &position, 1);
    SetWindowPos(window_, nullptr, position.x, position.y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

void AnimationBar::finishDrag() {
    if (!dragGrab_) return;
    dragGrab_.reset();
    if (GetCapture() == window_) ReleaseCapture();
    if (!std::exchange(dragMoved_, false)) return;
    const auto fraction = [](LONG pos, LONG lo, LONG hi) {
        return MulDiv(pos - lo, 10000, std::max(1L, hi - lo));
    };
    freePosition_ = NavigatorPosition{fraction(bounds_.left, origins_.left, origins_.right),
                                      fraction(bounds_.top, origins_.top, origins_.bottom)};
    moved_(*freePosition_);
}

void AnimationBar::requestRedraw() {
    dirty_ = true;
    if (opacity_ && !redrawQueued_) redrawQueued_ = PostMessageW(window_, redrawMessage, 0, 0) != FALSE;
}

bool AnimationBar::makeSurface(SIZE size) {
    if (bitmap_ && surfaceSize_.cx == size.cx && surfaceSize_.cy == size.cy) return true;
    releaseSurface();
    if (size.cx <= 0 || size.cy <= 0) return false;
    surface_ = CreateCompatibleDC(nullptr);
    if (!surface_) return false;
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = size.cx;
    info.bmiHeader.biHeight = -size.cy;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    void* buffer{};
    bitmap_ = CreateDIBSection(surface_, &info, DIB_RGB_COLORS, &buffer, nullptr, 0);
    if (!bitmap_) { releaseSurface(); return false; }
    oldBitmap_ = SelectObject(surface_, bitmap_);
    pixels_ = static_cast<std::uint32_t*>(buffer);
    surfaceSize_ = size;
    return true;
}

void AnimationBar::releaseSurface() {
    if (oldBitmap_) SelectObject(surface_, std::exchange(oldBitmap_, nullptr));
    if (bitmap_) DeleteObject(std::exchange(bitmap_, nullptr));
    if (surface_) DeleteDC(std::exchange(surface_, nullptr));
    surfaceSize_ = {};
    pixels_ = nullptr;
}

void AnimationBar::present() {
    if (!opacity_ || (dirty_ && !render()) || !surface_) return;
    const unsigned fullOpacity = contrast_ ? 255 : 234;
    const auto alpha = static_cast<BYTE>(std::max(1u, (opacity_ * fullOpacity + 127) / 255));
    BLENDFUNCTION blend{AC_SRC_OVER, 0, alpha, AC_SRC_ALPHA};
    POINT source{};
    if (UpdateLayeredWindow(window_, nullptr, nullptr, &surfaceSize_, surface_, &source, 0, &blend, ULW_ALPHA) &&
        !IsWindowVisible(window_)) ShowWindow(window_, SW_SHOWNA);
}

void AnimationBar::setSlider(unsigned index) {
    if (index != sliderIndex_ || static_cast<unsigned>(SendMessageW(slider_, TBM_GETPOS, 0, 0)) != index) {
        sliderIndex_ = index;
        SendMessageW(slider_, TBM_SETPOS, TRUE, index);
    }
    requestRedraw();
}

void AnimationBar::trackMouse(int x) {
    RECT rect{};
    GetClientRect(slider_, &rect);
    const int left = dip(6);
    const int width = std::max(1, static_cast<int>(rect.right) - left * 2);
    const int offset = std::clamp(x - left, 0, width);
    setSlider(static_cast<unsigned>((static_cast<std::uint64_t>(offset) * (count_ - 1) + width / 2) / width));
}

COLORREF AnimationBar::background() const {
    return contrast_ ? GetSysColor(COLOR_WINDOW) : dark_ ? darkChrome.chrome : lightChrome.chrome;
}

COLORREF AnimationBar::textColor() const {
    return contrast_ ? GetSysColor(COLOR_WINDOWTEXT) : dark_ ? darkChrome.text : lightChrome.text;
}

bool AnimationBar::render() {
    const SIZE size{bounds_.right - bounds_.left, bounds_.bottom - bounds_.top};
    if (!makeSurface(size)) return false;
    const RECT rect{0, 0, size.cx, size.cy};
    const auto surfaceColor = background();
    fill(surface_, rect, surfaceColor);
    std::wstring text = std::to_wstring(sliderIndex_ + 1) + L" / " + std::to_wstring(count_);
    if (seeking_ && !scrubbing_) text += L"  …";
    const auto font = font_ ? font_ : static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
    drawUiTextOnSurface(surface_, font, countBox_, text, textColor(), surfaceColor, DT_RIGHT);
    if (mode_ == AnimationBarPlacement::Free) {
        const LONG x = size.cx / 2, y = dip(20);
        const COLORREF grip = contrast_ ? textColor() : dark_ ? RGB(146, 153, 166) : RGB(107, 119, 136);
        drawRounded({x - dip(10), y - dip(1), x + dip(10), y + dip(1)}, static_cast<float>(dip(1)), grip);
    }
    for (size_t i = 0; i < buttons_.size(); ++i) drawButton(i);
    drawSlider();
    drawKeyboardFocus(slider_, surface_, sliderBox_, textColor());
    GdiFlush();
    const float radius = dip(preferredCornerDiameter(CornerTarget::AnimationBar)) / 2.0f;
    // UpdateLayeredWindow expects premultiplied BGRA, including on partially covered corners.
    for (int y = 0; y < size.cy; ++y) for (int x = 0; x < size.cx; ++x) {
        auto& pixel = pixels_[static_cast<size_t>(y) * size.cx + x];
        const unsigned n = roundedCoverage(rect, radius, x, y);
        if (n == sampleCount) {
            pixel |= 0xff000000;
            continue;
        }
        const auto scale = [n](unsigned byte) { return (byte * n + sampleCount / 2) / sampleCount; };
        pixel = scale(pixel & 255) | (scale((pixel >> 8) & 255) << 8) |
                (scale((pixel >> 16) & 255) << 16) | (scale(255) << 24);
    }
    dirty_ = false;
    return true;
}

void AnimationBar::drawRounded(RECT rect, float radius, COLORREF color) {
    radius = std::min({radius, (rect.right - rect.left) / 2.0f, (rect.bottom - rect.top) / 2.0f});
    if (radius <= 0) return;
    GdiFlush();
    for (int y = std::max(0L, rect.top); y < std::min(surfaceSize_.cy, rect.bottom); ++y) {
        for (int x = std::max(0L, rect.left); x < std::min(surfaceSize_.cx, rect.right); ++x) {
            const auto n = roundedCoverage(rect, radius, x, y);
            auto& pixel = pixels_[static_cast<size_t>(y) * surfaceSize_.cx + x];
            const auto blend = [n](unsigned first, unsigned second) {
                return (first * (sampleCount - n) + second * n + sampleCount / 2) / sampleCount;
            };
            pixel = blend(pixel & 255, GetBValue(color)) |
                    (blend((pixel >> 8) & 255, GetGValue(color)) << 8) |
                    (blend((pixel >> 16) & 255, GetRValue(color)) << 16);
        }
    }
}

void AnimationBar::drawSlider() {
    const int left = sliderBox_.left + dip(6), right = sliderBox_.right - dip(6);
    const int y = (sliderBox_.top + sliderBox_.bottom) / 2;
    const int x = left + MulDiv(right - left, static_cast<int>(sliderIndex_), static_cast<int>(std::max(2u, count_) - 1));
    const COLORREF track = contrast_ ? GetSysColor(COLOR_WINDOWTEXT) :
        dark_ ? RGB(87, 94, 106) : RGB(163, 176, 193);
    const COLORREF accent = contrast_ ? GetSysColor(COLOR_HIGHLIGHT) :
        dark_ ? RGB(121, 192, 253) : RGB(0, 96, 184);
    drawRounded({left, y - dip(2), right, y + dip(2)}, static_cast<float>(dip(2)), track);
    if (x > left) drawRounded({left, y - dip(2), x, y + dip(2)}, static_cast<float>(dip(2)), accent);
    const int radius = dip(7);
    drawRounded({x - radius, y - radius, x + radius, y + radius}, static_cast<float>(radius), accent);
}

void AnimationBar::drawButton(size_t index) {
    const HWND button = buttons_[index];
    const auto rect = buttonBoxes_[index];
    const bool enabled = IsWindowEnabled(button);
    const bool pressed = enabled && (Button_GetState(button) & BST_PUSHED);
    const bool hot = enabled && (button == hot_ || pressed);
    COLORREF surface = background(), ink = textColor();
    if (hot) surface = contrast_ ? GetSysColor(COLOR_HIGHLIGHT) :
        dark_ ? RGB(60, 66, 79) : RGB(218, 230, 245);
    if (hot && contrast_) ink = GetSysColor(COLOR_HIGHLIGHTTEXT);
    if (!enabled) ink = contrast_ ? GetSysColor(COLOR_GRAYTEXT) :
        dark_ ? RGB(130, 137, 150) : RGB(118, 128, 142);
    const std::array glyphs{Glyph::StepBack, playing_ ? Glyph::Pause : Glyph::Play, Glyph::StepNext, Glyph::SaveFrame};
    if (index == 1) {
        const auto palette = chromePalette(dark_, contrast_);
        if (contrast_) {
            surface = GetSysColor(hot ? COLOR_HIGHLIGHT : COLOR_BTNFACE);
            ink = GetSysColor(!enabled ? COLOR_GRAYTEXT : hot ? COLOR_HIGHLIGHTTEXT : COLOR_BTNTEXT);
        } else {
            const COLORREF resting = dark_ ? RGB(58, 58, 58) : RGB(226, 226, 226);
            surface = hot ? palette.accent : resting;
            if (hot) ink = palette.accentText;
        }
        drawRounded(rect, static_cast<float>(dip(18)), surface);
    } else if (hot) drawRounded(rect, static_cast<float>(dip(ui::buttonDiameter / 2)), surface);
    drawChromeGlyph(surface_, rect, glyphs[index], dpi_, ink, surface);
    drawKeyboardFocus(button, surface_, rect, ink);
}

LRESULT CALLBACK AnimationBar::windowProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    auto* self = reinterpret_cast<AnimationBar*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!self) return DefWindowProcW(hwnd, msg, wp, lp);
    switch (msg) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        BeginPaint(hwnd, &paint);
        EndPaint(hwnd, &paint);
        return 0;
    }
    case WM_PRINTCLIENT:
        if ((!self->dirty_ || self->render()) && self->surface_)
            BitBlt(reinterpret_cast<HDC>(wp), 0, 0, self->surfaceSize_.cx, self->surfaceSize_.cy,
                   self->surface_, 0, 0, SRCCOPY);
        return 0;
    case redrawMessage:
        self->redrawQueued_ = false;
        self->present();
        return 0;
    case WM_SETCURSOR:
        if (reinterpret_cast<HWND>(wp) == hwnd && self->mode_ == AnimationBarPlacement::Free) {
            SetCursor(LoadCursorW(nullptr, IDC_SIZEALL));
            return TRUE;
        }
        break;
    case WM_LBUTTONDOWN:
        if (self->count_ && self->mode_ == AnimationBarPlacement::Free) {
            self->dragGrab_ = POINT{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            SetCapture(hwnd);
            self->touch();
        }
        return 0;
    case WM_MOUSEMOVE:
        self->touch();
        self->dragTo({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
        return 0;
    case WM_LBUTTONUP: case WM_CAPTURECHANGED: case WM_CANCELMODE:
        self->finishDrag();
        return 0;
    case WM_TIMER: if (wp == fadeTimer) self->tick(); return 0;
    case WM_DRAWITEM: self->requestRedraw(); return TRUE;
    case WM_COMMAND:
        if (const auto index = static_cast<size_t>(LOWORD(wp) - buttonBase);
            index < actions.size() && HIWORD(wp) == BN_CLICKED && self->count_) {
            self->touch();
            self->action_(actions[index], 0);
        }
        return 0;
    case WM_HSCROLL:
        if (reinterpret_cast<HWND>(lp) == self->slider_ && LOWORD(wp) != TB_ENDTRACK && self->count_) {
            self->touch();
            self->action_(AnimationAction::Seek, static_cast<unsigned>(SendMessageW(self->slider_, TBM_GETPOS, 0, 0)));
        }
        return 0;
    case WM_DROPFILES: case WM_CONTEXTMENU: case WM_MOUSEWHEEL:
        return SendMessageW(self->owner_, msg, wp, lp);
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT CALLBACK AnimationBar::sliderProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR ref) {
    auto* self = reinterpret_cast<AnimationBar*>(ref);
    switch (msg) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        BeginPaint(hwnd, &paint);
        EndPaint(hwnd, &paint);
        return 0;
    }
    case WM_PRINTCLIENT: return 0;
    case WM_LBUTTONDOWN:
        if (!self->count_) return 0;
        SetFocus(hwnd);
        SetCapture(hwnd);
        self->scrubbing_ = true;
        self->touch();
        self->action_(AnimationAction::Pause, 0);
        self->trackMouse(GET_X_LPARAM(lp));
        return 0;
    case WM_MOUSEMOVE:
        self->touch();
        if (self->scrubbing_) self->trackMouse(GET_X_LPARAM(lp));
        return 0;
    case WM_LBUTTONUP:
        if (self->scrubbing_) {
            self->trackMouse(GET_X_LPARAM(lp));
            self->scrubbing_ = false;
            ReleaseCapture();
            self->action_(AnimationAction::Seek, self->sliderIndex_);
        }
        return 0;
    case WM_CAPTURECHANGED:
        if (std::exchange(self->scrubbing_, false) && self->count_)
            self->update(self->index_, self->playing_, self->seeking_);
        break;
    }
    const auto result = DefSubclassProc(hwnd, msg, wp, lp);
    if (msg == WM_SETFOCUS || msg == WM_KILLFOCUS || msg == WM_UPDATEUISTATE) self->requestRedraw();
    return result;
}

LRESULT CALLBACK AnimationBar::buttonProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR ref) {
    auto* self = reinterpret_cast<AnimationBar*>(ref);
    if (msg == WM_ERASEBKGND) return 1;
    if (msg == WM_PAINT) {
        PAINTSTRUCT paint{};
        BeginPaint(hwnd, &paint);
        EndPaint(hwnd, &paint);
        return 0;
    }
    if (msg == WM_PRINTCLIENT) return 0;
    if (msg == WM_MOUSEMOVE) {
        self->touch();
        if (self->hot_ != hwnd) {
            self->hot_ = hwnd;
            self->requestRedraw();
            TRACKMOUSEEVENT tracking{sizeof(tracking), TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&tracking);
        }
    } else if (msg == WM_MOUSELEAVE && self->hot_ == hwnd) {
        self->hot_ = nullptr;
        self->requestRedraw();
    }
    const auto result = DefSubclassProc(hwnd, msg, wp, lp);
    if (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONDBLCLK || msg == WM_LBUTTONUP || msg == WM_CAPTURECHANGED ||
        msg == WM_KEYDOWN || msg == WM_KEYUP || msg == WM_SETFOCUS || msg == WM_KILLFOCUS || msg == WM_UPDATEUISTATE)
        self->requestRedraw();
    return result;
}

} // namespace ippview
