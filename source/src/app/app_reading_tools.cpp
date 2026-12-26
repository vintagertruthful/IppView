#include "app.h"
#include "localization.h"
#include "ui_font.h"
#include "window_activation.h"
#include <commctrl.h>
#include <numbers>
#include <windowsx.h>

namespace ippview::viewer {

namespace {
std::wstring readingWidthLabel(ReadingWidth mode, unsigned value) {
    std::wstring label = tr(readingWidthLabels[static_cast<size_t>(mode)]);
    if (value) label += L" · " + std::to_wstring(value) + (mode == ReadingWidth::Pixels ? L" px" : L"%");
    return label;
}

constexpr ULONGLONG readingTipDelay = 80;
constexpr ULONGLONG readingRevealDelay = 110;
constexpr ULONGLONG readingCloseDelay = 300;
constexpr ULONGLONG readingTimedDim = 2400, readingTimedHide = 4900, readingTimedFade = 180;
constexpr int readingDragGutter = 22;
constexpr int reminderTipHeight = 7;
// Button offsets in DIPs relative to the reading group. Keep the separator
// and the panel width tied to the same geometry used for hit targets.
constexpr int widthLeft = 4;
constexpr int lockLeft = widthLeft + 30;
constexpr int borderlessLeft = lockLeft + 30;
constexpr int exitSeparator = borderlessLeft + 32;
constexpr int exitLeft = exitSeparator + 5;
constexpr int readingGroupWidth = exitLeft + 28 + 4;

// A 45-degree edge cuts a triangular area off a pixel. Inset by one physical
// pixel normal to the edge, matching the straight sides of the layered frame.
float diagonalCoverage(float distance) {
    const float side = std::max(0.0f, 1.0f - std::abs(distance));
    const float area = 0.5f * side * side;
    return distance < 0 ? area : 1.0f - area;
}

void paintReminderTip(std::uint32_t* pixels, SIZE size, POINT tip, int height, COLORREF face, COLORREF line) {
    // Include the first row of the body so the outline has no seam across the base.
    for (int y = 0; y <= height; ++y) {
        const int row = tip.y == 0 ? y : size.cy - 1 - y;
        auto* dst = pixels + static_cast<size_t>(row) * size.cx;
        if (y < height) std::fill_n(dst, size.cx, 0u);
        for (int x = 0; x <= y && x < height; ++x) {
            const float distance = static_cast<float>(y - x);
            const float outer = diagonalCoverage(distance);
            const float inner = diagonalCoverage(distance - std::numbers::sqrt2_v<float>);
            const auto channel = [&](unsigned edge, unsigned body) {
                return static_cast<unsigned>(std::lround(edge * (outer - inner) + body * inner));
            };
            dst[tip.x - 1 - x] = dst[tip.x + x] = (channel(255, 255) << 24) |
                (channel(GetRValue(line), GetRValue(face)) << 16) |
                (channel(GetGValue(line), GetGValue(face)) << 8) |
                channel(GetBValue(line), GetBValue(face));
        }
    }
}

constexpr std::array folderSortLabels{
    L"跟随资源管理器", L"名称", L"修改时间", L"创建时间", L"文件大小", L"文件类型"
};
} // namespace

bool App::isReadingButton(HWND button) const {
    const auto tools = readingTools();
    return button && std::ranges::find(tools, button) != tools.end();
}

void App::layoutReadingHint() {
    if (!canvasRead_ || !readingButtons_.exit || !renderer_) return;
    const bool controls = hasImage() && reading() && !IsIconic(window);
    const bool browsing = hasImage() && !reading() && !slideshow_ && !IsIconic(window);
    const bool hint = browsing && readingHint_;
    const auto size = canvasSize();
    const bool vision = prefs_.visionToolbar && hasImage() && !loading_ && !slideshow_ && (!inWebtoon() || webtoon_->ready());
    const bool qr = vision && !qrResults_.empty();
    const bool live = canPlayLivePhoto();
    const bool hdr = showHdrSwitch();
    const bool sort = canSortFolder() && !slideshow_;
    const int gutter = prefs_.readingTools == ReadingToolsMode::Movable ? readingDragGutter : 0;
    const int liveLeft = 4 + 30 * (vision + qr);
    const int visionWidth = 30 * (vision + qr + live);
    const int sortLeft = visionWidth + (hdr ? 40 : 0);
    const int toolWidth = sortLeft + (sort ? 30 : 0);
    readingGroupStart_ = toolWidth + (toolWidth && (controls || hint) ? 6 : 0);
    // Reuse the same toggle in tab order after the optional long-image shortcut.
    const int toggleLeft = controls ? borderlessLeft : 4 + 30 * hint;
    const int groupWidth = controls ? readingGroupWidth : 8 + 30 * (browsing + hint);
    const int total = dip(gutter + readingGroupStart_ + groupWidth);
    const int height = dip(36);
    const auto nav = overview();
    readingNavigatorBounds_ = nav ? std::optional{nav->panel} : std::nullopt;
    const auto bounds = readingStripBounds(total, height);
    if ((!browsing && !controls && !toolWidth) || total + dip(16) > size.x || bounds.bottom >= size.y) {
        suppressReadingReveal();
        readingPanelBounds_ = {};
        readingActivePanel_ = nullptr;
        if (readingPanel_) ShowWindow(readingPanel_, SW_HIDE);
        if (readingPopup_) ShowWindow(readingPopup_, SW_HIDE);
        KillTimer(window, readingUiTimer);
        readingHover_ = nullptr;
        readingTipSuppressedAt_.reset();
        return;
    }

    const bool floating = renderer_->transparent();
    HWND& parent = floating ? readingPopup_ : readingPanel_;
    const HWND other = floating ? readingPanel_ : readingPopup_;
    if (!parent) {
        parent = CreateWindowExW(WS_EX_LAYERED | WS_EX_CONTROLPARENT |
                                 (floating ? WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE : 0),
            L"STATIC", nullptr, (floating ? WS_POPUP : WS_CHILD | WS_CLIPSIBLINGS) | WS_CLIPCHILDREN,
            0, 0, 0, 0, floating ? window : canvas, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!parent) return;
        SetWindowSubclass(parent, readingPopupProc, 1, reinterpret_cast<DWORD_PTR>(this));
    }
    readingActivePanel_ = parent;
    if (other && IsWindowVisible(other)) ShowWindow(other, SW_HIDE);
    positionReadingPanel(parent, bounds);

    const auto place = [&](HWND button, int left, bool visible, int span = 28) {
        left += gutter;
        if (!visible) {
            if (GetFocus() == button) SetFocus(canvasWindow());
            if (GetWindowLongPtrW(button, GWL_STYLE) & WS_VISIBLE) ShowWindow(button, SW_HIDE);
            return;
        }
        if (GetParent(button) != parent) SetParent(button, parent);
        const auto label = readingTooltipText(button);
        wchar_t current[128]{};
        GetWindowTextW(button, current, static_cast<int>(std::size(current)));
        if (std::wstring_view(current) != label) SetWindowTextW(button, label.c_str());
        const int width = dip(left + span) - dip(left);
        SetWindowPos(button, nullptr, dip(left), dip(4), width, height - 2 * dip(4),
                     SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    };
    place(visionButtons_[0], 4, qr);
    place(visionButtons_[1], qr ? 34 : 4, vision);
    place(visionButtons_[2], liveLeft, live);
    place(hdrButton_, visionWidth + 4, hdr, 38);
    if (hdr) EnableWindow(hdrButton_, canOutputHdr());
    place(folderSortButton_, sortLeft + 4, sort);
    place(canvasRead_, readingGroupStart_ + 4, hint);
    place(readingButtons_.width, readingGroupStart_ + widthLeft, controls);
    place(readingButtons_.lock, readingGroupStart_ + lockLeft, controls);
    place(readingButtons_.borderless, readingGroupStart_ + toggleLeft, browsing || controls);
    place(readingButtons_.exit, readingGroupStart_ + exitLeft, controls);
    EnableWindow(readingButtons_.width, !readingLocked_);
    if (readingExpanded_) presentReadingOverlay(parent, readingBodyAlpha_);
    updateReadingUi();
}

void App::dismissReadingHint() {
    readingHint_ = false;
    hideReadingReminder();
    hideReadingTooltip();
    layoutReadingHint();
}

std::wstring App::readingTooltipText(HWND button) const {
    if (button == folderSortButton_) return tr(L"文件夹排序");
    if (button == visionButtons_[0]) return tr(L"查看二维码结果");
    if (button == visionButtons_[1]) return tr(visionOcrPending_ || !ocrWords_.empty() ? L"退出文字识别" : L"识别图中文字");
    if (button == visionButtons_[2]) return tr(L"LIVE（测试）");
    if (button == hdrButton_) {
        if (!renderer_->displayColor().hdr) return tr(L"HDR → SDR · 屏幕未启用 HDR");
        if (!canOutputHdr()) return tr(L"HDR → SDR · 浮点输出不可用");
        return tr(hdrRequested_ ? L"HDR · 点击关闭" : L"HDR · 点击开启");
    }
    if (button == canvasRead_) return tr(L"长图阅读");
    if (button == readingButtons_.lock) return tr(readingLocked_ ? L"已锁定（点击解锁）" : L"锁定当前宽度");
    if (button == readingButtons_.borderless) return tr(borderless_ ? L"退出无边框模式" : L"无边框模式");
    if (button == readingButtons_.exit) return tr(inWebtoon() ? L"退出条漫连续阅读（Esc）" : L"退出长图阅读（Esc）");
    std::wstring text = tr(L"阅读宽度");
    text += uiLanguage() == Language::English ? L": " : L"：";
    if (inWebtoon() ? webtoonWidth_.has_value() : view_.readingScale > 0)
        return text + std::to_wstring(std::lround(currentZoom() * 100)) + L"%";
    return text + readingWidthLabel(view_.readingWidth, view_.readingValue);
}

void App::hideReadingTooltip(bool suppress) {
    if (readingTooltip_) ShowWindow(readingTooltip_, SW_HIDE);
    readingTipOwner_ = nullptr;
    readingTipFadeAt_ = readingTipSwitchUntil_ = 0;
    if (suppress) {
        POINT point{};
        if (GetCursorPos(&point)) readingTipSuppressedAt_ = point;
    }
}

void App::hideReadingReminder() {
    readingReminderUntil_ = 0;
    readingReminderPressed_ = false;
    if (readingReminder_ && GetCapture() == readingReminder_) ReleaseCapture();
    if (readingReminder_ && IsWindowVisible(readingReminder_)) ShowWindow(readingReminder_, SW_HIDE);
}

void App::placeReadingBubble(HWND& bubble, HWND button, const std::wstring& label, bool reminder, BYTE alpha) {
    if (!bubble) {
        bubble = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_NOACTIVATE |
                                 (reminder ? 0 : WS_EX_TRANSPARENT),
            L"STATIC", nullptr, WS_POPUP, 0, 0, 0, 0, window, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!bubble) return;
        SetWindowSubclass(bubble, readingPopupProc, 1, reinterpret_cast<DWORD_PTR>(this));
    }
    RECT buttonBox{};
    RECT panelBox{};
    if (!GetWindowRect(button, &buttonBox) || !GetWindowRect(GetParent(button), &panelBox)) return;
    POINT origin{};
    ClientToScreen(canvas, &origin);
    const int leftBound = origin.x + dip(8);
    const int rightBound = origin.x + static_cast<int>(canvasSize().x) - dip(reading() ? 36 : 8);
    if (rightBound <= leftBound) return;
    HDC dc = GetDC(canvas);
    if (!dc) return;
    const auto previousFont = SelectObject(dc, font_ ? font_ : GetStockObject(DEFAULT_GUI_FONT));
    SIZE text{};
    GetTextExtentPoint32W(dc, label.c_str(), static_cast<int>(label.size()), &text);
    SelectObject(dc, previousFont);
    ReleaseDC(canvas, dc);
    const int width = std::min(static_cast<int>(text.cx) + 2 * dip(reminder ? 12 : 9), rightBound - leftBound);
    const int height = dip(reminder ? 32 : 26) + (reminder ? dip(reminderTipHeight) : 0);
    const int center = buttonBox.left + (buttonBox.right - buttonBox.left) / 2;
    const int x = std::clamp(center - width / 2, leftBound, rightBound - width);
    const auto area = readingToolsArea();
    const int topBound = origin.y + static_cast<int>(area.top);
    const int bottomBound = origin.y + static_cast<int>(area.bottom);
    const int gap = dip(reminder ? 3 : 6);
    const bool above = panelBox.bottom + gap + height > bottomBound;
    const int y = above ? panelBox.top - gap - height : panelBox.bottom + gap;
    if (y < topBound) return;
    if (reminder) {
        const int inset = dip(reminderTipHeight) + (dip(preferredCornerDiameter(CornerTarget::ReadingReminder)) + 1) / 2;
        if (width < 2 * inset) return;
        readingReminderTip_ = {std::clamp(center - x, inset, width - inset), above ? height : 0};
    }
    SetWindowTextW(bubble, label.c_str());
    if (SetWindowPos(bubble, HWND_TOP, x, y, width, height, SWP_NOACTIVATE | SWP_NOOWNERZORDER))
        presentReadingOverlay(bubble, alpha);
}

void App::showReadingTooltip(HWND button, bool animate) {
    placeReadingBubble(readingTooltip_, button, readingTooltipText(button), false, animate ? 10 : 255);
    if (readingTooltip_ && IsWindowVisible(readingTooltip_)) {
        readingTipOwner_ = button;
        readingTipFadeAt_ = animate ? GetTickCount64() : 0;
    }
}

Rect App::readingToolsArea() const {
    const auto size = canvasSize();
    return {0, static_cast<float>(borderless_ ? dip(34) : 0), size.x, readingBottom()};
}

std::pair<Point, ReadingEdge> App::readingDock() const {
    const auto area = readingToolsArea();
    if (prefs_.readingTools == ReadingToolsMode::Movable && prefs_.readingToolsPosition) {
        const auto [x, y] = *prefs_.readingToolsPosition;
        const std::array distances{y, x, 10000 - x, 10000 - y};
        const auto i = std::ranges::min_element(distances) - distances.begin();
        return {{area.left + area.width() * x / 10000, area.top + area.height() * y / 10000},
                static_cast<ReadingEdge>(i)};
    }
    float center = area.right - dip(65);
    if (prefs_.readingTools != ReadingToolsMode::Timed && captionHeight_ && IsWindowVisible(captionPin_)) {
        RECT pin{}, more{};
        GetWindowRect(captionPin_, &pin);
        GetWindowRect(captionMore_, &more);
        const LONG px = (pin.left + pin.right) / 2, mx = (more.left + more.right) / 2;
        POINT point{std::abs(px - mx) <= dip(100) ? (px + mx) / 2 : px, 0};
        ScreenToClient(canvas, &point);
        center = static_cast<float>(point.x);
    }
    if (area.width() >= dip(44)) center = std::clamp(center, area.left + dip(22), area.right - dip(22));
    return {{center, area.top}, ReadingEdge::Top};
}

Rect App::readingGripBounds() const {
    const auto area = readingToolsArea();
    const auto [point, edge] = readingDock();
    const float half = static_cast<float>(dip(18)), depth = static_cast<float>(dip(13));
    if (edge == ReadingEdge::Left || edge == ReadingEdge::Right) {
        const float center = std::clamp(point.y, area.top + half, std::max(area.top + half, area.bottom - half));
        const float x = edge == ReadingEdge::Left ? area.left : area.right - depth;
        return {x, center - half, x + depth, center + half};
    }
    const float center = std::clamp(point.x, area.left + half, std::max(area.left + half, area.right - half));
    const float y = edge == ReadingEdge::Top ? area.top : area.bottom - depth;
    return {center - half, y, center + half, y + depth};
}

Rect App::readingStripBounds(int width, int height) const {
    const auto area = readingToolsArea();
    const auto [anchor, edge] = readingDock();
    const bool movable = prefs_.readingTools == ReadingToolsMode::Movable;
    const bool timed = prefs_.readingTools == ReadingToolsMode::Timed;
    float x = timed ? area.right - width - dip(42) : anchor.x - width / 2.0f;
    float y = area.top + dip(movable ? 16 : 8);
    const float minX = area.left + dip(8);
    const float maxX = std::max(minX, area.right - width - dip(reading() ? 35 : 8));
    const float minY = area.top + dip(8);
    const float maxY = std::max(minY, area.bottom - height - dip(8));
    if (movable) {
        if (readingDragCenter_) {
            x = readingDragCenter_->x - width / 2.0f;
            y = readingDragCenter_->y - height / 2.0f;
        } else {
            if (edge == ReadingEdge::Left) x = area.left + dip(16);
            if (edge == ReadingEdge::Right) x = area.right - width - dip(reading() ? 35 : 16);
            if (edge == ReadingEdge::Bottom) y = area.bottom - height - dip(16);
            if (edge == ReadingEdge::Left || edge == ReadingEdge::Right) y = anchor.y - height / 2.0f;
        }
    }
    x = std::clamp(x, minX, maxX);
    y = std::clamp(y, minY, maxY);
    if (!movable && readingNavigatorBounds_) {
        const auto nav = *readingNavigatorBounds_;
        if (x < nav.right && x + width > nav.left && y < nav.bottom && y + height > nav.top) {
            if (nav.left - width - dip(8) >= minX) x = nav.left - width - dip(8);
            else if (nav.bottom + dip(8) <= maxY) y = nav.bottom + dip(8);
        }
    }
    x = std::round(x);
    y = std::round(y);
    return {x, y, x + width, y + height};
}

void App::positionReadingPanel(HWND panel, Rect bounds) {
    const auto x = static_cast<int>(bounds.left), y = static_cast<int>(bounds.top);
    const auto width = static_cast<int>(bounds.width()), height = static_cast<int>(bounds.height());
    readingPanelBounds_ = {x, y, x + width, y + height};
    POINT screen{x, y};
    ClientToScreen(canvas, &screen);
    RECT previous{};
    GetWindowRect(panel, &previous);
    if (previous.left == screen.x && previous.top == screen.y &&
        previous.right - previous.left == width && previous.bottom - previous.top == height) return;
    hideReadingTooltip();
    if (readingReminder_ && IsWindowVisible(readingReminder_)) ShowWindow(readingReminder_, SW_HIDE);
    const bool popup = panel == readingPopup_;
    SetWindowPos(panel, HWND_TOP, popup ? screen.x : x, popup ? screen.y : y, width, height,
                 SWP_NOACTIVATE | SWP_NOOWNERZORDER);
}

void App::moveReadingTools(HWND panel, POINT client) {
    if (!readingToolGrab_) return;
    // Use the position of this captured mouse event, even when the pointer has moved on.
    MapWindowPoints(panel, canvas, &client, 1);
    const int width = readingPanelBounds_.right - readingPanelBounds_.left;
    const int height = readingPanelBounds_.bottom - readingPanelBounds_.top;
    const Point center{client.x - readingToolGrab_->x, client.y - readingToolGrab_->y};
    if (center.x == readingPanelBounds_.left + width / 2.0f &&
        center.y == readingPanelBounds_.top + height / 2.0f) return;
    readingDragCenter_ = center;
    positionReadingPanel(panel, readingStripBounds(width, height));
}

void App::finishReadingDrag(bool save) {
    if (!std::exchange(readingToolGrab_, std::nullopt)) return;
    if (GetCapture() == readingActivePanel_) ReleaseCapture();
    if (!readingDragCenter_) return;
    if (!save) {
        readingDragCenter_.reset();
        if (readingExpanded_) layoutReadingHint();
        return;
    }
    const auto area = readingToolsArea();
    const auto box = readingPanelBounds_;
    const std::array distances{box.top - area.top, box.left - area.left, area.right - box.right, area.bottom - box.bottom};
    const auto shortest = std::ranges::min_element(distances) - distances.begin();
    const auto percent = [](float center, float start, float span) {
        return static_cast<int>(std::lround(std::clamp((center - start) / std::max(1.0f, span), 0.0f, 1.0f) * 10000));
    };
    NavigatorPosition dock{percent((box.left + box.right) / 2.0f, area.left, area.width()),
                           percent((box.top + box.bottom) / 2.0f, area.top, area.height())};
    switch (static_cast<ReadingEdge>(shortest)) {
    case ReadingEdge::Top: dock.y = 0; break;
    case ReadingEdge::Left: dock.x = 0; break;
    case ReadingEdge::Right: dock.x = 10000; break;
    case ReadingEdge::Bottom: dock.y = 10000; break;
    }
    prefs_.readingToolsPosition = dock;
    applySettings();
}

void App::setReadingExpanded(bool expanded) {
    if (std::exchange(readingExpanded_, expanded) == expanded) return;
    readingLeftAt_ = 0;
    readingBodyAlpha_ = 255;
    if (expanded) {
        if (borderless_ && reading()) revealBorderlessTitle();
        if (prefs_.readingTools == ReadingToolsMode::Movable && readingActivePanel_)
            positionReadingPanel(readingActivePanel_, readingStripBounds(readingPanelBounds_.right - readingPanelBounds_.left,
                                                                        readingPanelBounds_.bottom - readingPanelBounds_.top));
        presentReadingOverlay(readingActivePanel_, readingBodyAlpha_);
    } else {
        readingToolGrab_.reset();
        readingDragCenter_.reset();
        if (readingActivePanel_ && GetCapture() == readingActivePanel_) ReleaseCapture();
        hideReadingTooltip();
        readingHover_ = nullptr;
        readingKeyboardFocus_ = nullptr;
        if (isReadingButton(GetFocus())) {
            if (GetForegroundWindow() == readingPopup_) SetActiveWindow(window);
            SetFocus(canvasWindow());
        }
        if (readingActivePanel_) ShowWindow(readingActivePanel_, SW_HIDE);
    }
    invalidateCanvas();
}

void App::suppressReadingReveal() {
    readingRevealBlocked_ = true;
    readingRevealAt_ = readingDirectAt_ = 0;
    hideReadingTooltip(true);
    hideReadingReminder();
    setReadingExpanded(false);
}

bool App::focusReadingTool(bool reverse) {
    if (!readingActivePanel_ || visionCrop_) return false;
    const auto current = GetFocus();
    if (current != canvasWindow() && current != window && !isReadingButton(current)) return false;
    setReadingExpanded(true);
    auto buttons = readingTools();
    if (reverse) std::ranges::reverse(buttons);
    auto next = std::ranges::find(buttons, current);
    next = next == buttons.end() ? buttons.begin() : next + 1;
    for (; next != buttons.end(); ++next) {
        if (!IsWindowVisible(*next) || !IsWindowEnabled(*next)) continue;
        const HWND root = GetAncestor(*next, GA_ROOT);
        SendMessageW(root, WM_CHANGEUISTATE, MAKEWPARAM(UIS_CLEAR, UISF_HIDEFOCUS), 0);
        readingKeyboardFocus_ = *next;
        SetFocus(*next);
        updateReadingUi();
        return true;
    }
    if (readingActivePanel_ != readingPopup_) return false;
    SetActiveWindow(window);
    SetFocus(canvasWindow());
    updateReadingUi();
    return true;
}

void App::updateReadingUi() {
    const auto panel = readingActivePanel_;
    if (!panel || IsIconic(window) || !IsWindowVisible(window) || visionCrop_) {
        setReadingExpanded(false);
        hideReadingReminder();
        KillTimer(window, readingUiTimer);
        return;
    }
    const auto now = GetTickCount64();
    POINT point{};
    GetCursorPos(&point);
    if (readingTipSuppressedAt_ && (std::abs(readingTipSuppressedAt_->x - point.x) > 2 ||
                                   std::abs(readingTipSuppressedAt_->y - point.y) > 2))
        readingTipSuppressedAt_.reset();
    const auto root = GetAncestor(WindowFromPoint(point), GA_ROOT);
    const auto foreground = foregroundOrActiveWindow();
    const bool floating = panel == readingPopup_;
    const bool active = IsWindowEnabled(window) && (foreground == window || foreground == panel);
    const bool overReminder = readingReminder_ && root == readingReminder_;
    const bool ownedPoint = active && (root == window || root == panel || floating || overReminder);
    POINT client = point;
    ScreenToClient(canvas, &client);
    const Point local{static_cast<float>(client.x), static_cast<float>(client.y)};
    auto grip = readingGripBounds();
    const bool timed = prefs_.readingTools == ReadingToolsMode::Timed;
    if (timed) {
        // Keep the visible tab and the whole former strip reachable, including the gap between them.
        const auto& box = readingPanelBounds_;
        if (reading()) {
            grip.left = std::min(grip.left, static_cast<float>(box.left));
            grip.right = std::max(grip.right, static_cast<float>(box.right));
            grip.bottom = std::max(grip.bottom, static_cast<float>(box.bottom));
        } else grip = {static_cast<float>(box.left), static_cast<float>(box.top),
                       static_cast<float>(box.right), static_cast<float>(box.top + dip(15))};
    }
    grip.left -= dip(8);
    grip.right += dip(8);
    grip.top -= dip(4);
    grip.bottom += dip(6);
    const bool nearGrip = ownedPoint && grip.contains(local);
    if (!nearGrip) readingRevealBlocked_ = false;
    const bool hoveringGrip = nearGrip && !readingRevealBlocked_ && !GetCapture();

    RECT panelBox{};
    GetWindowRect(panel, &panelBox);
    const bool inside = ownedPoint && readingExpanded_ && IsWindowVisible(panel) && PtInRect(&panelBox, point);
    const auto focus = GetFocus();
    if (readingKeyboardFocus_ != focus) readingKeyboardFocus_ = nullptr;
    const bool keyboard = active && readingKeyboardFocus_;
    const bool pressed = readingExpanded_ && (readingToolGrab_ || isReadingButton(GetCapture()));
    if (readingReminderUntil_ && overReminder && active)
        readingReminderUntil_ = std::max(readingReminderUntil_, now + 600);
    if (readingReminderUntil_ && (now >= readingReminderUntil_ || reading())) hideReadingReminder();
    if (!active && readingReminder_ && IsWindowVisible(readingReminder_)) ShowWindow(readingReminder_, SW_HIDE);

    if (!readingExpanded_ && hoveringGrip) {
        if (!readingRevealAt_) readingRevealAt_ = now;
        else if (now - readingRevealAt_ >= readingRevealDelay) setReadingExpanded(true);
    } else readingRevealAt_ = 0;

    const bool reminder = active && readingReminderUntil_;
    const bool held = hoveringGrip || inside || pressed || keyboard || readingMenuOpen_ || reminder;
    if (reminder || readingMenuOpen_) setReadingExpanded(true);
    if (timed) {
        if (held && readingExpanded_) readingDirectAt_ = now;
        const auto idle = readingDirectAt_ ? now - readingDirectAt_ : readingTimedHide + readingTimedFade;
        if (active && idle < readingTimedHide + readingTimedFade) {
            setReadingExpanded(true);
            int alpha = 255;
            if (!highContrast_ && idle >= readingTimedDim) {
                alpha -= static_cast<int>(140 * std::min(idle - readingTimedDim, readingTimedFade) / readingTimedFade);
                if (idle >= readingTimedHide)
                    alpha -= static_cast<int>(115 * (idle - readingTimedHide) / readingTimedFade);
            }
            const auto opacity = static_cast<BYTE>(std::max(1, alpha));
            if (std::exchange(readingBodyAlpha_, opacity) != opacity) presentReadingOverlay(panel, opacity);
        } else if (!held) setReadingExpanded(false);
    } else if (readingExpanded_) {
        if (held) readingLeftAt_ = 0;
        else if (!active || (readingLeftAt_ && now - readingLeftAt_ >= readingCloseDelay))
            setReadingExpanded(false);
        else if (!readingLeftAt_) readingLeftAt_ = now;
    }
    if (reminder && readingExpanded_ && (!readingReminder_ || !IsWindowVisible(readingReminder_))) {
        hideReadingTooltip();
        placeReadingBubble(readingReminder_, canvasRead_, tr(L"检测到长图，点击进入长图模式"), true, 255);
    }

    const bool canTip = !readingTipSuppressedAt_ && !readingMenuOpen_ && !readingReminderUntil_ && !readingToolGrab_;
    HWND next{};
    if (inside && readingExpanded_) {
        for (const auto button : readingTools()) {
            RECT bounds{};
            if (IsWindowVisible(button) && GetWindowRect(button, &bounds) && PtInRect(&bounds, point)) next = button;
        }
    }
    if (next != readingHover_) {
        const bool instant = inside && (readingTipOwner_ || now < readingTipSwitchUntil_);
        const bool keepInstant = inside && !next && instant;
        hideReadingTooltip();
        if (keepInstant) readingTipSwitchUntil_ = now + 180;
        readingHoverAt_ = instant ? now - readingTipDelay : now;
        readingHover_ = next;
        invalidateReadingOverlay();
        if (instant && next && canTip) showReadingTooltip(next, false);
    }
    if (canTip && readingHover_ && !readingTipOwner_ && now - readingHoverAt_ >= readingTipDelay) {
        BOOL animation = FALSE;
        if (!highContrast_) SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &animation, 0);
        showReadingTooltip(readingHover_, animation != FALSE);
    }
    if (readingTipFadeAt_) {
        const auto duration = std::min<ULONGLONG>(80, now - readingTipFadeAt_);
        presentReadingOverlay(readingTooltip_, static_cast<BYTE>(10 + 245 * duration / 80));
        if (duration == 80) readingTipFadeAt_ = 0;
    }

    const bool pending = canTip && readingHover_ && !readingTipOwner_;
    if (pending || readingTipFadeAt_ || readingReminderUntil_ || readingRevealAt_ || readingLeftAt_ ||
        (active && timed && readingExpanded_ && !held))
        SetTimer(window, readingUiTimer, 15, nullptr);
    else if (active && (keyboard || floating))
        SetTimer(window, readingUiTimer, 100, nullptr);
    else KillTimer(window, readingUiTimer);
}

bool App::canSortFolder() const {
    return (activeArchive_ || (hasSourceFile() && !folder_.empty())) &&
           !loading_ && !selectingFolder_ && !archiveScanning_;
}

void App::openFolderSort() {
    RECT anchor{};
    if (!canSortFolder() || activeContextMenu_ || !IsWindowVisible(folderSortButton_) ||
        !GetWindowRect(folderSortButton_, &anchor)) return;
    const HMENU menu = CreatePopupMenu();
    if (!menu) return;
    const auto order = activeArchive_ ? activeArchive_.sortOrder() : prefs_.folderOrder;
    for (size_t i = 0; i < folderSortLabels.size(); ++i) {
        if (activeArchive_ && !archiveSortSupported(static_cast<FolderSort>(i))) continue;
        AppendMenuW(menu, MF_STRING, FolderSortExplorer + i, tr(folderSortLabels[i]));
    }
    CheckMenuRadioItem(menu, activeArchive_ ? FolderSortName : FolderSortExplorer, FolderSortType,
                       FolderSortExplorer + static_cast<UINT>(order.by), MF_BYCOMMAND);
    const bool follows = order.by == FolderSort::Explorer;
    const UINT directionFlags = MF_STRING | (follows ? MF_GRAYED : 0);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, directionFlags, FolderSortAscending, tr(L"升序"));
    AppendMenuW(menu, directionFlags, FolderSortDescending, tr(L"降序"));
    if (!follows)
        CheckMenuRadioItem(menu, FolderSortAscending, FolderSortDescending,
                           order.descending ? FolderSortDescending : FolderSortAscending, MF_BYCOMMAND);
    hideReadingTooltip(true);
    readingMenuOpen_ = folderSortButton_;
    invalidateReadingOverlay();
    updateReadingUi();
    trackMenu(menu, {anchor.right, anchor.bottom + dip(5)}, true);
    readingMenuOpen_ = nullptr;
    invalidateReadingOverlay();
    updateReadingUi();
}

void App::openReadingWidths() {
    if (!reading() || readingLocked_ || !hasImage() || activeContextMenu_) return;
    const HMENU menu = CreatePopupMenu();
    if (!menu) return;
    constexpr std::array commands{ReadingComfortable, ReadingWide, ReadingFit, ReadingActual,
                                  ReadingPercent, ReadingPixels, ReadingWindowPercent};
    static_assert(commands.size() == readingWidthLabels.size());
    const bool manual = inWebtoon() ? webtoonWidth_.has_value() : view_.readingScale > 0;
    for (size_t i = 0; i < commands.size(); ++i) {
        const auto mode = static_cast<ReadingWidth>(i);
        const auto label = readingWidthLabel(mode, readingValue(prefs_, mode));
        const auto check = !manual && view_.readingWidth == mode ? MF_CHECKED : 0;
        AppendMenuW(menu, MF_STRING | check, commands[i], label.c_str());
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, ReadingSaveDefault, tr(L"设为默认阅读宽度"));
    AppendMenuW(menu, MF_STRING, ReadingRestoreDefault, tr(L"恢复默认阅读宽度"));
    RECT anchor{};
    if (!IsWindowVisible(readingButtons_.width) || !GetWindowRect(readingButtons_.width, &anchor)) {
        POINT point{std::max(0, static_cast<int>(canvasSize().x) - dip(145)), readingControlsTop() + dip(36)};
        ClientToScreen(canvas, &point);
        anchor.left = point.x;
        anchor.bottom = point.y;
    }
    hideReadingTooltip(true);
    readingMenuOpen_ = readingButtons_.width;
    InvalidateRect(readingButtons_.width, nullptr, FALSE);
    updateReadingUi();
    trackMenu(menu, {anchor.left - dip(4), anchor.bottom + dip(10)});
    readingMenuOpen_ = nullptr;
    InvalidateRect(readingButtons_.width, nullptr, FALSE);
    updateReadingUi();
}

void App::setReadingWidth(ReadingWidth width) {
    if (!reading() || readingLocked_ || !hasImage()) return;
    stopReadingScroll();
    releaseReadingScrollbar();
    chooseReadingWidth(width);
    if (!inWebtoon()) view_.pan.x = 0;
    scheduleProgress();
    refresh();
}

void App::saveReadingWidth() {
    if (!reading() || readingLocked_ || !hasImage() || (inWebtoon() && !webtoon_->ready())) return;
    const bool manual = inWebtoon() ? webtoonWidth_.has_value() : view_.readingScale > 0;
    if (manual) {
        const auto width = std::lround(inWebtoon() ? webtoon_->width() :
                                       view_.orientedSize(imageSize()).x * view_.readingScale);
        if (width < 1 || width > static_cast<long>(maxReadingPixels)) {
            warn(L"可保存的阅读宽度为 1 到 16384 像素。");
            return;
        }
        prefs_.readingWidth = ReadingWidth::Pixels;
        prefs_.readingPixels = static_cast<unsigned>(width);
    } else prefs_.readingWidth = view_.readingWidth;
    const bool sameDefault = prefs_.readingWidth == appliedPrefs_.readingWidth &&
                             prefs_.readingPixels == appliedPrefs_.readingPixels;
    if (!applySettings()) {
        warn(L"未能保存设置，请检查写入权限。");
        return;
    }
    if (manual && sameDefault) setReadingWidth(prefs_.readingWidth);
    showBrowseFeedback(L"已保存默认阅读宽度");
}

COLORREF readingPanelBackground(bool darkTheme, bool highContrast) {
    return highContrast ? GetSysColor(COLOR_WINDOW) : darkTheme ? RGB(39, 41, 45) : RGB(255, 255, 255);
}

void App::paintReadingPanel(HDC dc, RECT rect) {
    const auto surface = readingPanelBackground(darkMode_, highContrast_);
    const auto border = highContrast_ ? GetSysColor(COLOR_WINDOWTEXT) :
        darkMode_ ? RGB(60, 64, 72) : RGB(216, 221, 230);
    fill(dc, rect, surface);
    roundChrome(dc, rect, dip(preferredCornerDiameter(CornerTarget::ReadingTools)), surface, border);
    const auto split = [&](int offset) {
        const int x = dip(offset);
        fill(dc, {x, dip(10), x + 1, dip(26)},
             highContrast_ ? GetSysColor(COLOR_GRAYTEXT) : darkMode_ ? RGB(62, 66, 75) : RGB(226, 230, 238));
    };
    const int gutter = prefs_.readingTools == ReadingToolsMode::Movable ? readingDragGutter : 0;
    if (gutter) {
        const auto ink = highContrast_ ? GetSysColor(COLOR_WINDOWTEXT) : colors_.overview.border;
        for (const int x : {8, 12}) for (const int y : {12, 17, 22}) {
            const RECT dot{dip(x), dip(y), dip(x + 2), dip(y + 2)};
            roundChrome(dc, dot, dip(2), ink, ink);
        }
        split(gutter);
    }
    if (readingGroupStart_ && (reading() || readingHint_)) split(gutter + readingGroupStart_);
    if (reading()) split(gutter + readingGroupStart_ + exitSeparator);
}

void App::invalidateReadingOverlay() {
    if (readingActivePanel_ && readingExpanded_ && !readingPaintQueued_)
        readingPaintQueued_ = PostMessageW(window, readingPaintReady, 0, 0) != FALSE;
}

void App::presentReadingOverlay(HWND overlay, BYTE alpha, HDC print, FILE* snapshot) {
    if (!overlay || !alpha) return;
    RECT rect{};
    GetClientRect(overlay, &rect);
    if (IsRectEmpty(&rect)) return;
    SIZE size{rect.right, rect.bottom};
    const int tipHeight = dip(reminderTipHeight);
    const bool reminder = overlay == readingReminder_;
    const auto tip = readingReminderTip_;
    if (reminder) {
        if (tip.x < tipHeight || tip.x + tipHeight > size.cx || size.cy <= tipHeight) return;
        if (tip.y == 0) rect.top += tipHeight;
        else rect.bottom -= tipHeight;
    }
    const auto dc = CreateCompatibleDC(nullptr);
    if (!dc) return;
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = size.cx;
    info.bmiHeader.biHeight = -size.cy;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    void* bits{};
    const auto dib = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!dib) { DeleteDC(dc); return; }
    const auto previous = SelectObject(dc, dib);
    const bool bubble = overlay == readingTooltip_ || reminder;
    const auto cornerTarget = reminder ? CornerTarget::ReadingReminder :
        bubble ? CornerTarget::Tooltips : CornerTarget::ReadingTools;
    const int diameter = dip(preferredCornerDiameter(cornerTarget));
    if (bubble) {
        const auto background = highContrast_ ? GetSysColor(COLOR_INFOBK) : darkMode_ ? RGB(46, 49, 56) : RGB(255, 255, 255);
        const auto foreground = highContrast_ ? GetSysColor(COLOR_INFOTEXT) : darkMode_ ? RGB(245, 246, 248) : RGB(34, 38, 46);
        const auto border = highContrast_ ? foreground : reminder ? colors_.accent :
                            darkMode_ ? RGB(69, 73, 84) : RGB(216, 221, 230);
        fill(dc, rect, border);
        RECT inside = rect;
        InflateRect(&inside, -1, -1);
        fill(dc, inside, background);
        wchar_t label[160]{};
        GetWindowTextW(overlay, label, static_cast<int>(std::size(label)));
        RECT text = rect;
        InflateRect(&text, -dip(8), 0);
        drawText(dc, font_, foreground, label, text, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        auto* pixels = static_cast<std::uint32_t*>(bits);
        auto* body = pixels + static_cast<size_t>(rect.top) * size.cx;
        prepareLayeredFrame(reinterpret_cast<BYTE*>(body), size.cx, {size.cx, rect.bottom - rect.top}, diameter, border);
        if (reminder) paintReminderTip(pixels, size, tip, tipHeight, background, border);
    } else {
        paintReadingPanel(dc, rect);
        // Native children supply keyboard focus and mouse events. One premultiplied surface draws the whole strip.
        for (const auto button : readingTools()) {
            if (GetParent(button) != overlay || !(GetWindowLongPtrW(button, GWL_STYLE) & WS_VISIBLE)) continue;
            RECT box{};
            if (!GetWindowRect(button, &box)) continue;
            MapWindowPoints(HWND_DESKTOP, overlay, reinterpret_cast<POINT*>(&box), 2);
            SetViewportOrgEx(dc, box.left, box.top, nullptr);
            paintButton(button, dc, {0, 0, box.right - box.left, box.bottom - box.top});
            SetViewportOrgEx(dc, 0, 0, nullptr);
        }
        GdiFlush();
        const float radius = diameter / 2.0f;
        auto* pixels = static_cast<std::uint32_t*>(bits);
        for (int y = 0; y < size.cy; ++y) for (int x = 0; x < size.cx; ++x) {
            auto& pixel = pixels[static_cast<size_t>(y) * size.cx + x];
            const unsigned n = roundedCoverage(rect, radius, x, y);
            const auto scale = [n](unsigned value) { return (value * n + roundedCoverageSamples / 2) / roundedCoverageSamples; };
            pixel = scale(pixel & 255) | (scale((pixel >> 8) & 255) << 8) |
                (scale((pixel >> 16) & 255) << 16) | (scale(255) << 24);
        }
    }
    POINT source{};
    BLENDFUNCTION blend{AC_SRC_OVER, 0, alpha, AC_SRC_ALPHA};
    if (print) BitBlt(print, 0, 0, size.cx, size.cy, dc, 0, 0, SRCCOPY);
    else if (UpdateLayeredWindow(overlay, nullptr, nullptr, &size, dc, &source, 0, &blend, ULW_ALPHA)) {
        if (snapshot) fwrite(bits, size.cx * 4, size.cy, snapshot);
        if (!IsWindowVisible(overlay)) ShowWindow(overlay, SW_SHOWNOACTIVATE);
    }
    SelectObject(dc, previous);
    DeleteObject(dib);
    DeleteDC(dc);
}

LRESULT CALLBACK App::readingPopupProc(HWND hwnd, UINT message, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data) {
    auto* self = reinterpret_cast<App*>(data);
    const bool tooltip = hwnd == self->readingTooltip_;
    const bool reminder = hwnd == self->readingReminder_;
    const bool movable = hwnd == self->readingActivePanel_ && self->prefs_.readingTools == ReadingToolsMode::Movable;
    switch (message) {
    case WM_COMMAND: case WM_MOUSEWHEEL: case WM_CONTEXTMENU:
        return SendMessageW(self->window, message, wp, lp);
    case WM_MOUSEMOVE:
        if (movable && self->readingToolGrab_) self->moveReadingTools(hwnd, {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
        if (!tooltip) {
            TRACKMOUSEEVENT tracking{sizeof(tracking), TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&tracking);
            self->updateReadingUi();
        }
        return 0;
    case WM_MOUSELEAVE:
        self->updateReadingUi();
        return 0;
    case WM_NCHITTEST:
        if (tooltip) return HTTRANSPARENT;
        if (reminder) return HTCLIENT;
        if (movable) {
            POINT point{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ScreenToClient(hwnd, &point);
            if (point.x >= 0 && point.x < self->dip(readingDragGutter)) return HTCLIENT;
        }
        break;
    case WM_SETCURSOR:
        if (reminder) { SetCursor(LoadCursorW(nullptr, IDC_HAND)); return TRUE; }
        if (movable) {
            POINT point{};
            GetCursorPos(&point);
            ScreenToClient(hwnd, &point);
            if (self->readingToolGrab_ || (point.x >= 0 && point.x < self->dip(readingDragGutter))) {
                SetCursor(LoadCursorW(nullptr, IDC_SIZEALL));
                return TRUE;
            }
        }
        break;
    case WM_LBUTTONDOWN:
        if (movable && GET_X_LPARAM(lp) < self->dip(readingDragGutter)) {
            RECT bounds{};
            GetClientRect(hwnd, &bounds);
            self->hideReadingTooltip(true);
            self->readingKeyboardFocus_ = nullptr;
            SetFocus(self->canvasWindow());
            SetCapture(hwnd);
            if (GetCapture() == hwnd) self->readingToolGrab_ =
                Point{GET_X_LPARAM(lp) - bounds.right / 2.0f, GET_Y_LPARAM(lp) - bounds.bottom / 2.0f};
            return 0;
        }
        if (reminder) {
            self->readingReminderPressed_ = true;
            SetCapture(hwnd);
            return 0;
        }
        break;
    case WM_LBUTTONUP:
        if (movable && self->readingToolGrab_) {
            self->moveReadingTools(hwnd, {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
            self->finishReadingDrag(true);
            self->updateReadingUi();
            return 0;
        }
        if (reminder && std::exchange(self->readingReminderPressed_, false)) {
            if (GetCapture() == hwnd) ReleaseCapture();
            POINT point{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            if (self->readingReminderUntil_ && ClientToScreen(hwnd, &point) && WindowFromPoint(point) == hwnd)
                self->command(LongImageReading);
            return 0;
        }
        break;
    case WM_CAPTURECHANGED: case WM_CANCELMODE:
        if (movable) self->finishReadingDrag(false);
        if (reminder) self->readingReminderPressed_ = false;
        break;
    case WM_ERASEBKGND: return 1;
    case WM_PRINTCLIENT:
        if (wp) self->presentReadingOverlay(hwnd, 255, reinterpret_cast<HDC>(wp));
        return 0;
    case WM_DRAWITEM: self->invalidateReadingOverlay(); return TRUE;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        BeginPaint(hwnd, &paint);
        EndPaint(hwnd, &paint);
        return 0;
    }
    case WM_MOUSEACTIVATE:
        if (tooltip || reminder || hwnd == self->readingPopup_) return MA_NOACTIVATE;
        break;
    case WM_NCDESTROY: RemoveWindowSubclass(hwnd, readingPopupProc, id); break;
    }
    return DefSubclassProc(hwnd, message, wp, lp);
}

} // namespace ippview::viewer
