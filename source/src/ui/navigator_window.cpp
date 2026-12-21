#include "windows_compat.h"
#include "localization.h"
#include "navigator_window.h"
#include "image_actions.h"

#include <windowsx.h>
#include <utility>

namespace ippview {

void NavigatorWindow::refreshCorners() {
    if (window_ && IsWindowVisible(window_) && !present()) hide();
}

void NavigatorWindow::refreshLanguage() {
    if (window_) SetWindowTextW(window_, tr(L"IppView 导航器"));
}
namespace {

constexpr wchar_t navigatorClass[] = L"IppView.Navigator";

RECT workArea(HMONITOR monitor) {
    MONITORINFO info{sizeof(MONITORINFO)};
    if (monitor && GetMonitorInfoW(monitor, &info)) return info.rcWork;
    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    return work;
}

RECT clampToDesktop(RECT box) {
    const auto work = workArea(MonitorFromRect(&box, MONITOR_DEFAULTTONEAREST));
    const LONG x = std::clamp(box.left, work.left, std::max(work.left, work.right - (box.right - box.left)));
    const LONG y = std::clamp(box.top, work.top, std::max(work.top, work.bottom - (box.bottom - box.top)));
    OffsetRect(&box, x - box.left, y - box.top);
    return box;
}

RECT pixels(Rect rect) {
    return {std::lround(rect.left), std::lround(rect.top), std::lround(rect.right), std::lround(rect.bottom)};
}

} // namespace

std::optional<NavigatorPlacement> navigatorPlacement(HWND owner, NavigatorMode mode,
    std::optional<NavigatorPosition> desktopPosition, unsigned dockY, int width, int height, int gap) {
    RECT frame{};
    if (!GetWindowRect(owner, &frame)) return {};
    const bool detached = mode == NavigatorMode::Detached;
    if (detached && desktopPosition) {
        const auto [x, y] = *desktopPosition;
        return NavigatorPlacement{clampToDesktop({x, y, x + width, y + height}), {}};
    }
    if (!detached) {
        RECT visibleFrame{};
        if (SUCCEEDED(DwmGetWindowAttribute(owner, DWMWA_EXTENDED_FRAME_BOUNDS, &visibleFrame, sizeof(visibleFrame))) &&
            !IsRectEmpty(&visibleFrame)) frame = visibleFrame;
    }
    const auto side = [&](bool right) -> std::optional<NavigatorPlacement> {
        const LONG x = right ? frame.right + gap : frame.left - gap - width;
        const RECT column{x, frame.top, x + width, detached ? frame.top + height : frame.bottom};
        const auto monitor = MonitorFromRect(&column, MONITOR_DEFAULTTONULL);
        if (!monitor) return {};
        const auto work = workArea(monitor);
        if (column.left < work.left || column.right > work.right || height > work.bottom - work.top) return {};
        if (detached) {
            const LONG y = std::clamp(frame.top, work.top, work.bottom - height);
            return NavigatorPlacement{{x, y, x + width, y + height}, {}};
        }
        const LONG top = std::max(frame.top, work.top), bottom = std::min(frame.bottom, work.bottom);
        if (bottom - top < height) return {};
        const LONG y = top + MulDiv(bottom - top - height, static_cast<int>(dockY), 10000);
        return NavigatorPlacement{{x, y, x + width, y + height}, RECT{x, top, x + width, bottom}};
    };
    const bool right = mode != NavigatorMode::Left;
    if (const auto preferred = side(right)) return preferred;
    if (const auto opposite = side(!right)) return opposite;
    if (!detached) return {};
    return NavigatorPlacement{clampToDesktop({frame.right - width - gap, frame.top + gap,
                                              frame.right - gap, frame.top + gap + height}), {}};
}

NavigatorWindow::NavigatorWindow(HWND owner, std::function<void(Point)> seek, std::function<void(NavigatorPosition)> moved,
                                 std::function<void(unsigned)> dockMoved)
    : owner_(owner), seek_(std::move(seek)), moved_(std::move(moved)), dockMoved_(std::move(dockMoved)) {}

NavigatorWindow::~NavigatorWindow() { if (window_) DestroyWindow(window_); }

bool NavigatorWindow::create() {
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSW wc{};
    wc.hInstance = instance;
    wc.lpfnWndProc = procedure;
    wc.lpszClassName = navigatorClass;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    if (!CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED, navigatorClass, tr(L"IppView 导航器"),
                         WS_POPUP, 0, 0, 1, 1, owner_, nullptr, instance, this)) return false;
    // The layered bitmap owns both the silhouette and its one-pixel stroke.
    setChromeWindowCorners(window_, false, CornerTarget::Navigator);
    return true;
}

void NavigatorWindow::setThumbnail(const PixelBuffer& source) {
    const float ratio = std::min(1.0f, 256.0f / std::max(source.width, source.height));
    thumbnail_.width = std::max(1u, static_cast<unsigned>(source.width * ratio));
    thumbnail_.height = std::max(1u, static_cast<unsigned>(source.height * ratio));
    thumbnail_.bgra.resize(static_cast<size_t>(thumbnail_.width) * thumbnail_.height * 4);
    for (unsigned y = 0; y < thumbnail_.height; ++y) for (unsigned x = 0; x < thumbnail_.width; ++x) {
        const auto sx = static_cast<unsigned>(static_cast<std::uint64_t>(x) * source.width / thumbnail_.width);
        const auto sy = static_cast<unsigned>(static_cast<std::uint64_t>(y) * source.height / thumbnail_.height);
        const auto src = (static_cast<size_t>(sy) * source.width + sx) * 4;
        const auto dst = (static_cast<size_t>(y) * thumbnail_.width + x) * 4;
        std::copy_n(source.bgra.data() + src, 4, thumbnail_.bgra.data() + dst);
    }
    display_ = {};
}

void NavigatorWindow::prepareThumbnail() {
    display_ = orientPixels(thumbnail_, orientation_);
    const unsigned background[]{GetBValue(style_.background), GetGValue(style_.background), GetRValue(style_.background)};
    for (size_t offset = 0; offset < display_.bgra.size(); offset += 4) {
        auto* dst = display_.bgra.data() + offset;
        for (int i = 0; i < 3; ++i) {
            dst[i] = static_cast<std::uint8_t>(dst[i] + (background[i] * (255 - dst[3]) + 127) / 255);
        }
        dst[3] = 255;
    }
}

bool NavigatorWindow::show(const NavigatorPlacement& placement, const Overview& geometry, OverviewStyle style,
                           const View& view) {
    if (!window_ && !create()) return false;
    const bool thumbnailChanged = display_.bgra.empty() || view.turns != orientation_.turns ||
        view.flipX != orientation_.flipX || view.flipY != orientation_.flipY || style.background != style_.background;
    const bool paintChanged = thumbnailChanged || geometry != geometry_ || style != style_;
    geometry_ = geometry;
    style_ = style;
    orientation_ = view;
    dockArea_ = placement.dockArea;
    if (thumbnailChanged) prepareThumbnail();

    RECT current{};
    GetWindowRect(window_, &current);
    const bool visible = (GetWindowLongPtrW(window_, GWL_STYLE) & WS_VISIBLE) != 0;
    RECT bounds = placement.bounds;
    if (moving_ && visible && dockArea_) {
        const LONG height = bounds.bottom - bounds.top;
        const LONG y = std::clamp(current.top, dockArea_->top, dockArea_->bottom - height);
        OffsetRect(&bounds, 0, y - bounds.top);
    }
    const bool resized = bounds.right - bounds.left != current.right - current.left ||
                         bounds.bottom - bounds.top != current.bottom - current.top;
    if ((!moving_ || dockArea_) && !EqualRect(&current, &bounds)) {
        if (!SetWindowPos(window_, nullptr, bounds.left, bounds.top, bounds.right - bounds.left, bounds.bottom - bounds.top,
                          SWP_NOZORDER | SWP_NOACTIVATE)) return false;
    }
    if ((!visible || resized || paintChanged) && !present()) {
        hide();
        return false;
    }
    if (!visible) ShowWindow(window_, SW_SHOWNOACTIVATE);
    return IsWindowVisible(window_) != FALSE;
}

void NavigatorWindow::hide() {
    if (window_ && (GetWindowLongPtrW(window_, GWL_STYLE) & WS_VISIBLE)) {
        ShowWindow(window_, SW_HIDE);
        endDrag();
    }
}

bool NavigatorWindow::present() {
    RECT client{};
    if (!GetClientRect(window_, &client) || !surface_.resize(nullptr, client.right, client.bottom)) return false;
    SIZE size{client.right, client.bottom};
    const int diameter = MulDiv(preferredCornerDiameter(CornerTarget::Navigator), windowDpi(window_), 96);
    if (size.cx < diameter || size.cy < diameter) return false;
    paint(surface_.dc, client);
    prepareLayeredFrame(surface_.pixels, surface_.width, size, diameter, style_.border);
    POINT source{};
    BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    return UpdateLayeredWindow(window_, nullptr, nullptr, &size, surface_.dc, &source, 0, &blend, ULW_ALPHA) != FALSE;
}

void NavigatorWindow::paint(HDC dc, const RECT& client) {
    const auto background = CreateSolidBrush(style_.background);
    FillRect(dc, &client, background);
    DeleteObject(background);
    const auto border = CreateSolidBrush(style_.border);
    FrameRect(dc, &client, border);
    DeleteObject(border);
    if (display_.bgra.empty()) return;

    const auto thumb = pixels(geometry_.thumbnail);
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = display_.width;
    info.bmiHeader.biHeight = -static_cast<LONG>(display_.height);
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    SetStretchBltMode(dc, HALFTONE);
    StretchDIBits(dc, thumb.left, thumb.top, thumb.right - thumb.left, thumb.bottom - thumb.top,
                  0, 0, display_.width, display_.height, display_.bgra.data(), &info, DIB_RGB_COLORS, SRCCOPY);

    const int dpi = windowDpi(window_);
    const auto accent = CreateSolidBrush(style_.indicator);
    auto visible = pixels(geometry_.visible);
    visible.right = std::max(visible.right, visible.left + 1);
    visible.bottom = std::max(visible.bottom, visible.top + 1);
    FrameRect(dc, &visible, accent);
    if (dpi > 96) {
        InflateRect(&visible, -1, -1);
        FrameRect(dc, &visible, accent);
    }
    const LONG x = client.right / 2, y = std::lround(geometry_.handle.bottom / 2);
    const int size = std::max(2, MulDiv(2, dpi, 96));
    for (int i : {-1, 0, 1}) {
        const LONG start = x + i * MulDiv(5, dpi, 96) - size / 2;
        const RECT dot{start, y - size / 2, start + size, y - size / 2 + size};
        FillRect(dc, &dot, accent);
    }
    DeleteObject(accent);
}

void NavigatorWindow::endDrag() {
    const bool save = moving_ && movedPosition_;
    moving_ = seeking_ = movedPosition_ = false;
    if (GetCapture() == window_) ReleaseCapture();
    if (!save) return;
    RECT bounds{};
    if (!GetWindowRect(window_, &bounds)) return;
    if (!dockArea_) {
        moved_({bounds.left, bounds.top});
        return;
    }
    const LONG travel = dockArea_->bottom - dockArea_->top - (bounds.bottom - bounds.top);
    if (travel > 0)
        dockMoved_(static_cast<unsigned>(std::clamp(MulDiv(bounds.top - dockArea_->top, 10000, travel), 0, 10000)));
}

LRESULT CALLBACK NavigatorWindow::procedure(HWND window, UINT message, WPARAM wp, LPARAM lp) {
    if (message == WM_NCCREATE) {
        auto* self = static_cast<NavigatorWindow*>(reinterpret_cast<const CREATESTRUCTW*>(lp)->lpCreateParams);
        self->window_ = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    auto* self = reinterpret_cast<NavigatorWindow*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!self) return DefWindowProcW(window, message, wp, lp);
    const Point point{static_cast<float>(GET_X_LPARAM(lp)), static_cast<float>(GET_Y_LPARAM(lp))};
    switch (message) {
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            POINT cursor{};
            GetCursorPos(&cursor);
            ScreenToClient(window, &cursor);
            if (self->moving_ || self->geometry_.handle.contains({static_cast<float>(cursor.x), static_cast<float>(cursor.y)})) {
                SetCursor(LoadCursorW(nullptr, self->dockArea_ ? IDC_SIZENS : IDC_SIZEALL));
                return TRUE;
            }
        }
        break;
    case WM_ERASEBKGND: return 1;
    case WM_DPICHANGED: self->refreshCorners(); return 0;
    case WM_PRINTCLIENT: {
        RECT box{};
        GetClientRect(window, &box);
        if (self->surface_.dc)
            BitBlt(reinterpret_cast<HDC>(wp), 0, 0, box.right, box.bottom, self->surface_.dc, 0, 0, SRCCOPY);
        return 0;
    }
    case WM_LBUTTONDOWN:
        if (self->geometry_.handle.contains(point)) {
            self->moving_ = true;
            self->grab_ = point;
        } else if (self->geometry_.thumbnail.contains(point)) {
            self->seeking_ = true;
            self->seek_(overviewTarget(self->geometry_, point));
        }
        if (self->moving_ || self->seeking_) SetCapture(window);
        return 0;
    case WM_MOUSEMOVE:
        if (self->moving_) {
            POINT delta{static_cast<LONG>(point.x - self->grab_.x), static_cast<LONG>(point.y - self->grab_.y)};
            RECT old{};
            GetWindowRect(window, &old);
            RECT next = old;
            if (const auto& dock = self->dockArea_) {
                const LONG y = std::clamp(old.top + delta.y, dock->top, dock->bottom - (old.bottom - old.top));
                OffsetRect(&next, dock->left - old.left, y - old.top);
            } else {
                OffsetRect(&next, delta.x, delta.y);
                next = clampToDesktop(next);
            }
            if (!EqualRect(&old, &next)) {
                self->movedPosition_ = true;
                SetWindowPos(window, nullptr, next.left, next.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            }
        } else if (self->seeking_) self->seek_(overviewTarget(self->geometry_, point));
        return 0;
    case WM_LBUTTONUP: case WM_CAPTURECHANGED: case WM_CANCELMODE: self->endDrag(); return 0;
    case WM_NCDESTROY:
        self->window_ = nullptr;
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        break;
    }
    return DefWindowProcW(window, message, wp, lp);
}

} // namespace ippview
