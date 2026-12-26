#include "app.h"
#include "localization.h"
#include "windows_compat.h"
#include "ui_font.h"
#include <commctrl.h>
#include <dwmapi.h>
#include <windowsx.h>

namespace ippview::viewer {

namespace {
constexpr ULONGLONG titleHideDelayMs = 180;
constexpr ULONGLONG readingTitleDelayMs = 1800;

constexpr std::array galleryBottomLeft{ToggleThumbnails, SlideShow, ImageInfo};
} // namespace

void App::updateFrameCorners() {
    if (usesLegacyWindowChrome()) {
        const bool custom = usesCompactFrame();
        setChromeNonClientRendering(window, !custom);
        if (custom) setCompactChromeCorners(window, true, darkMode_ ? ui::darkWindowOutline : ui::lightWindowOutline, colors_.chrome);
        else setChromeWindowCorners(window, !fullscreen_, CornerTarget::Viewer);
        RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_FRAME);
        return;
    }
    setChromeWindowCorners(window, !fullscreen_, CornerTarget::Viewer);
    const COLORREF border = borderless_ ? DWMWA_COLOR_NONE : DWMWA_COLOR_DEFAULT;
    DwmSetWindowAttribute(window, DWMWA_BORDER_COLOR, &border, sizeof(border));
}

int App::resizeBorder() const {
    const UINT dpi = windowDpi(window);
    return systemMetricAtDpi(SM_CYFRAME, dpi) + systemMetricAtDpi(SM_CXPADDEDBORDER, dpi);
}

void App::layoutCaption(int proposedWidth) {
    if (!captionPin_) return;
    if (!captionHeight_ || IsIconic(window)) {
        ShowWindow(captionPin_, SW_HIDE);
        ShowWindow(captionMore_, SW_HIDE);
        for (const auto button : galleryButtons_) ShowWindow(button, SW_HIDE);
        ShowWindow(overflowAlbum_, SW_HIDE);
        for (const auto button : captionButtons_) ShowWindow(button, SW_HIDE);
        return;
    }
    RECT client{};
    GetClientRect(window, &client);
    if (proposedWidth) client.right = proposedWidth;
    const int systemWidth = dip(ui::captionControl);
    const int controlsLeft = client.right - systemWidth * static_cast<int>(captionButtons_.size());
    const int pinWidth = dip(ui::captionAction);
    const bool gallery = prefs_.windowLayout == WindowLayout::Gallery;
    captionPinLeft_ = std::max(0, controlsLeft - pinWidth * (gallery ? 1 : 2) - dip(8));
    const int galleryWidth = dip(ui::button);
    const bool narrow = client.right < dip(ui::medium);
    size_t count = 0;
    const auto place = [&](HWND control, int x, int width, bool show = true) {
        captionLayout_[count++] = {control, {x, 0, x + width, captionHeight_}, show};
    };
    int x = dip(8);
    for (size_t i = 0; i < galleryButtons_.size(); ++i) {
        if (i == 2) x += dip(ui::groupGap);
        const auto button = galleryButtons_[i];
        const bool show = gallery && (!narrow || i < 2);
        if (!show && GetFocus() == button) SetFocus(canvasWindow());
        place(button, x, galleryWidth, show);
        if (show) x += galleryWidth + dip(ui::buttonGap);
    }
    const bool showOverflow = gallery && narrow;
    if (!showOverflow && GetFocus() == overflowAlbum_) SetFocus(canvasWindow());
    place(overflowAlbum_, x, galleryWidth, showOverflow);
    if (showOverflow) x += galleryWidth + dip(ui::buttonGap);
    galleryCaptionRight_ = x + galleryWidth;
    place(captionPin_, captionPinLeft_, pinWidth);
    place(captionMore_, gallery ? x : controlsLeft - pinWidth - dip(8), gallery ? galleryWidth : pinWidth);
    for (size_t i = 0; i < captionButtons_.size(); ++i)
        place(captionButtons_[i], controlsLeft + static_cast<int>(i) * systemWidth, systemWidth);
    placeChromeControls(window, captionLayout_, !paintsResizeChrome());
    if (!liveResize_) SetWindowTextW(captionButtons_[1], IsZoomed(window) ? tr(L"还原窗口") : tr(captionNames[1]));
    client.bottom = captionHeight_;
    RedrawWindow(window, &client, nullptr, RDW_INVALIDATE | RDW_NOERASE |
                 (paintsResizeChrome() ? RDW_NOCHILDREN : RDW_ALLCHILDREN));
}

void App::paintCaption(HDC dc, int proposedWidth) {
    RECT area{};
    GetClientRect(window, &area);
    if (proposedWidth) area.right = proposedWidth;
    area.bottom = captionHeight_;
    fill(dc, area, colors_.chrome);
    if (paintsResizeChrome())
        for (const auto& [control, box, show] : captionLayout_)
            if (show) paintButton(control, dc, box);
    const auto separator = [&](int x) {
        const LONG top = (area.bottom - dip(ui::dividerHeight)) / 2;
        fill(dc, {x, top, x + 1, top + dip(ui::dividerHeight)}, colors_.border);
    };
    separator(area.right - dip(ui::captionControl) * static_cast<int>(captionButtons_.size()) - dip(4));
    const auto archiveCaption = [&](const std::wstring& title, LONG available) {
        if (!activeArchive_ || compareActive()) return title;
        const std::wstring full = current_.filename().native() + L" › " + title;
        SIZE extent{};
        const auto previous = SelectObject(dc, font_);
        const bool fits = GetTextExtentPoint32W(dc, full.c_str(), static_cast<int>(full.size()), &extent) &&
                          extent.cx <= available;
        SelectObject(dc, previous);
        return fits ? full : title;
    };
    if (prefs_.windowLayout == WindowLayout::Gallery) {
        separator(dip(8 + 2 * (ui::button + ui::buttonGap) + ui::groupGap / 2));
        auto title = inWebtoon() ? webtoonTitle_ : !current_.empty() ? pictureFilename() :
            hasImage() ? std::wstring(tr(L"剪贴板图片")) : std::wstring(tr(viewerTitle));
        const LONG inset = std::max<LONG>(galleryCaptionRight_, area.right - captionPinLeft_) + dip(8);
        if (inset * 2 < area.right) {
            if (compareActive()) title = compareTitle();
            if (activeArchive_ && !inWebtoon()) title += L"  (" + std::to_wstring(index_ + 1) + L"/" + std::to_wstring(collectionSize()) + L")";
            if (!picks_.items.empty()) title += L"  " + pickStatus();
            title = archiveCaption(title, area.right - inset * 2);
            drawText(dc, font_, GetActiveWindow() == window ? colors_.text : colors_.subtle, title.c_str(),
                     {inset, 0, area.right - inset, area.bottom}, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        }
        return;
    }
    const UINT dpi = windowDpi(window);
    const int iconWidth = systemMetricAtDpi(SM_CXSMICON, dpi);
    const int iconHeight = systemMetricAtDpi(SM_CYSMICON, dpi);
    const int iconLeft = dip(4);
    HICON icon = reinterpret_cast<HICON>(SendMessageW(window, WM_GETICON, ICON_SMALL, 0));
    if (!icon) icon = reinterpret_cast<HICON>(GetClassLongPtrW(window, GCLP_HICONSM));
    if (icon) DrawIconEx(dc, iconLeft, (area.bottom - iconHeight) / 2,
                         icon, iconWidth, iconHeight, 0, nullptr, DI_NORMAL);
    std::wstring title = inWebtoon() ? webtoonTitle_ : !current_.empty() ? pictureFilename() :
        hasImage() ? std::wstring(tr(L"剪贴板图片")) : std::wstring(tr(viewerTitle));
    const COLORREF ink = GetActiveWindow() == window ? colors_.text : colors_.subtle;
    if (compareActive()) title = compareTitle();
    RECT label{iconLeft + iconWidth + dip(6), 0, captionPinLeft_ - dip(10), area.bottom};
    std::wstring suffix;
    if (!inWebtoon() && !scanning_ && (activeArchive_ || collectionSize() > 1) &&
        index_ < collectionSize() && !current_.empty())
        suffix = std::to_wstring(index_ + 1) + L" / " + std::to_wstring(collectionSize());
    if (loading_ || archiveScanning_) suffix = tr(L"正在加载…");
    if (!picks_.items.empty()) suffix += L"  " + pickStatus();
    if (!suffix.empty()) {
        SIZE size{}, titleSize{};
        auto previous = SelectObject(dc, metaFont_);
        GetTextExtentPoint32W(dc, suffix.c_str(), static_cast<int>(suffix.size()), &size);
        title = archiveCaption(title, label.right - label.left - size.cx - dip(8));
        SelectObject(dc, font_);
        GetTextExtentPoint32W(dc, title.c_str(), static_cast<int>(title.size()), &titleSize);
        SelectObject(dc, previous);
        int left = std::min<LONG>(label.left + titleSize.cx + dip(8), label.right - size.cx);
        if (left > label.left) {
            drawText(dc, metaFont_, colors_.subtle, suffix.c_str(), {left, 0, left + size.cx, area.bottom},
                     DT_VCENTER | DT_SINGLELINE);
            label.right = left - dip(8);
        }
    } else title = archiveCaption(title, label.right - label.left);
    drawText(dc, font_, ink, title.c_str(), label, DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
}

HWND App::captionButton(WPARAM hit) const {
    const auto match = std::ranges::find(captionHits, static_cast<int>(hit));
    return match == captionHits.end() ? nullptr : captionButtons_[match - captionHits.begin()];
}

void App::releaseCaptionButton(const POINT* screen) {
    const HWND pressed = std::exchange(pressedCaption_, nullptr);
    if (!pressed) return;
    RECT box{};
    const bool click = screen && GetWindowRect(pressed, &box) && PtInRect(&box, *screen);
    if (click) PostMessageW(window, WM_COMMAND, GetDlgCtrlID(pressed), 0);
    if (GetCapture() == window) ReleaseCapture();
    InvalidateRect(pressed, nullptr, FALSE);
    setToolHover(click ? pressed : nullptr);
}

bool App::thumbnailStripVisible() const {
    return prefs_.showThumbnails && canShowThumbnailStrip();
}

void App::updateThumbnailStrip() {
    if (!thumbnailStrip_) return;
    const bool ready = !selectingFolder_ && !loading_ && (!hasImage() || presentedMs_ > 0);
    const auto* current = hasImage() && ready && page_ == 0 && previewCache_.displayedRequest.autoExif == prefs_.autoExif &&
        previewCache_.displayedRequest.embeddedIcc == prefs_.embeddedIcc
        ? &navigator_->thumbnail() : nullptr;
    thumbnailStrip_->update(index_, prefs_.autoExif, prefs_.embeddedIcc, ready, current,
                            {image_.fileBytes, image_.modified});
}

void App::layout(bool resizeWindow) {
    if (!canvas) return;
    RECT rc{};
    GetClientRect(window, &rc);
    const int width = static_cast<int>(rc.right);
    const int height = static_cast<int>(rc.bottom);
    const int barHeight = std::min(ui::evenPixels(ui::bottomBarHeight, windowDpi(window)), height);
    const int toolbarTop = height - barHeight;
    toolbarTop_ = toolbarTop;
    const bool showStrip = thumbnailStripVisible();
    const int stripTop = showStrip ? std::max(captionHeight_, toolbarTop - dip(ui::stripHeight)) : toolbarTop;
    const bool overlay = overlayToolbar();
    layoutCaption();
    const int canvasBottom = overlay || borderless_ ? height : prefs_.pinThumbnails ? stripTop : toolbarTop;
    const Point before = canvasSize();
    const bool transparent = renderer_ && renderer_->transparent();
    const int dockWidth = !transparent && ocrPane_.active() ? ocrPaneWidth(width) : 0;
    const bool dockChanged = std::exchange(ocrDockWidth_, dockWidth) != dockWidth;
    const int canvasWidth = width - dockWidth;
    const int canvasHeight = std::max(0, canvasBottom - captionHeight_);
    SetWindowPos(canvas, nullptr, 0, captionHeight_, canvasWidth, canvasHeight,
                 SWP_NOZORDER | SWP_NOACTIVATE | (renderer_ && renderer_->composed() ? 0 : SWP_NOCOPYBITS));
    const Point after = canvasSize();
    if (visionCropStart_ && (before.x != after.x || before.y != after.y)) cancelVisionCrop();
    view_.readingDpi = dpi_;
    if (readingTarget_ && (before.x != after.x || before.y != after.y)) stopReadingScroll();
    if (resizeWindow && prefs_.zoomWithWindow && !fullscreen_ && hasImage() && !compareActive() &&
        (view_.mode == ZoomMode::Actual || view_.mode == ZoomMode::Manual) &&
        before.x > 0 && before.y > 0 && after.x > 0 && after.y > 0 &&
        (before.x != after.x || before.y != after.y)) {
        if (liveResize_ && !resizeZoomStart_) resizeZoomStart_.emplace(before, view_);
        const auto [initialSize, initialView] = resizeZoomStart_.value_or(std::pair{before, view_});
        const auto picture = initialView.orientedSize(imageSize());
        const float beforeFit = std::min(initialSize.x / picture.x, initialSize.y / picture.y);
        const float afterFit = std::min(after.x / picture.x, after.y / picture.y);
        const float original = initialView.scale(initialSize, imageSize());
        const float next = std::clamp(original * (afterFit / beforeFit),
                                      std::min(View::minManualScale, original), std::max(View::maxManualScale, original));
        view_.mode = next == original ? initialView.mode : ZoomMode::Manual;
        view_.manualScale = next;
        view_.pan = {initialView.pan.x * next / original, initialView.pan.y * next / original};
    }
    layoutCanvasActions();
    if (cachedPngSource_) {
        const auto target = pixelBounds(view_.bounds(canvasSize(),
            {static_cast<float>(cachedPngSource_->width), static_cast<float>(cachedPngSource_->height)}));
        if (target.width() != cachedPngWidth_ || target.height() != cachedPngHeight_) hideFirstFrame();
    }
    if (firstFrame_) MoveWindow(firstFrame_, 0, 0, canvasWidth, canvasHeight, TRUE);
    if (liveVideo_ && IsWindow(liveVideo_)) MoveWindow(liveVideo_, 0, 0, canvasWidth, canvasHeight, TRUE);
    if (bar_) {
        const bool translucent = overlay && !highContrast_;
        const LONG_PTR style = GetWindowLongPtrW(bar_, GWL_EXSTYLE);
        if (translucent != ((style & WS_EX_LAYERED) != 0)) {
            SetWindowLongPtrW(bar_, GWL_EXSTYLE, translucent ? style | WS_EX_LAYERED : style & ~WS_EX_LAYERED);
            if (translucent) SetLayeredWindowAttributes(bar_, 0, ui::overlayOpacity, LWA_ALPHA);
        }
        SetWindowPos(bar_, HWND_TOP, 0, toolbarTop, width, barHeight,
                     SWP_NOACTIVATE | (!borderless_ && (!overlay || toolbarVisible_) ? SWP_SHOWWINDOW : SWP_HIDEWINDOW));
    }
    if (thumbnailStrip_) {
        thumbnailStrip_->layout({0, stripTop, width, toolbarTop}, dpi_, showStrip, prefs_.pinThumbnails);
        updateThumbnailStrip();
    }
    layoutToolbar(width, barHeight);
    if (updateBubble_.handle()) layoutUpdateBubble();
    updateBorderlessTitle();
    if (animationBar_) {
        std::optional<int> fixedBottomEdge;
        if (showStrip && stripTop < toolbarTop)
            fixedBottomEdge = (prefs_.animationBarOverThumbnails ? toolbarTop : stripTop) - captionHeight_;
        animationBar_->layout(canvasSize(), dpi_, overlay && !borderless_, fixedBottomEdge);
    }
    if (compareActive()) {
        const auto pane = compareViewport(after, compare_.split);
        view_.clamp(pane, imageSize());
        compare_.reference.clamp(pane, compare_.source);
        compare_.align(view_, imageSize(), pane, compare_.activeA());
    } else if (hasImage()) view_.clamp(canvasSize(), imageSize());
    if (dockChanged && inWebtoon()) syncWebtoonGeometry(true);
    layoutReadingHint();
    placeOcrPane();
    refresh();
}

void App::layoutToolbar(int width, int height) {
    if (!zoomSlider_) return;
    const bool compact = width < dip(ui::compact);
    const bool gallery = prefs_.windowLayout == WindowLayout::Gallery;
    const bool slider = prefs_.showZoomSlider && width >= dip(ui::medium);
    // The compact layout keeps the existing hit targets and space for the percentage at minimum width.
    const int tool = dip(compact ? ui::button : ui::barButton);
    // Exclude the top rule and round half-pixel placements towards the next pixel.
    const int y = (height + 2 - tool) / 2;
    const int margin = dip(compact ? 12 : ui::bottomMargin);
    const int gap = dip(compact ? ui::buttonGap : ui::barGap);
    const int groupGap = dip(compact ? ui::groupGap : ui::barGroupGap);
    const int track = slider ? dip(ui::sliderWidth) : 0;
    const int percent = prefs_.showZoom && (!gallery || !compact) ? dip(ui::percentWidth) : 0;
    struct Placement { HWND window; int x, width; bool show; };
    std::array<Placement, toolbar.size() + 2> positions{};
    for (size_t i = 0; i < toolbar.size(); ++i) positions[i].window = buttons_[i];
    positions[toolbar.size()].window = zoomSlider_;
    positions.back().window = overflowBottom_;
    auto place = [&](Command command, int& x) {
        const auto it = std::ranges::find(toolbar, command, &Tool::command);
        auto& position = command == BottomOverflow ? positions.back() : positions[it - toolbar.begin()];
        position = {position.window, x, tool, true};
        x += tool + gap;
    };
    auto placeTrack = [&](int& x) {
        if (!slider) return;
        positions[toolbar.size()] = {zoomSlider_, x, track, true};
        x += track + gap;
    };
    barDividerCount_ = 0;
    const auto divide = [&](int& x) {
        x -= gap;
        barDividers_[barDividerCount_++] = x + groupGap / 2;
        x += groupGap;
    };
    zoomLabel_ = infoLabel_ = {};
    if (gallery) {
        int x = margin;
        for (const auto command : galleryBottomLeft) place(command, x);
        const int rightWidth = 5 * tool + 2 * gap + 2 * groupGap + percent + (slider ? track + gap : 0);
        const int right = std::max(x, width - margin - rightWidth);
        if (!compact) infoLabel_ = {x + dip(8), 0, right - dip(8), height};
        x = right;
        place(Fit, x); place(Actual, x);
        if (percent) {
            zoomLabel_ = {x, 0, x + percent - dip(4), height};
            x += percent;
        }
        divide(x); place(ZoomOut, x); placeTrack(x); place(ZoomIn, x); divide(x); place(Fullscreen, x);
    } else {
        const int count = compact ? 10 : 11;
        const int groupWidth = count * tool + (count - 6) * gap + 5 * groupGap + (slider ? track + gap : 0);
        const int maxLeft = std::max(margin, width - groupWidth - margin - percent);
        int x = std::clamp((width - groupWidth + 1) / 2, margin, maxLeft);
        if (!compact) infoLabel_ = {margin, 0, x - dip(8), height};
        if (percent) zoomLabel_ = {width - margin - percent, 0, width - margin, height};
        place(Open, x); divide(x); place(Previous, x); place(Next, x); divide(x);
        place(ZoomOut, x); placeTrack(x); place(ZoomIn, x); place(Fit, x); place(Actual, x); divide(x);
        if (compact) place(BottomOverflow, x);
        else { place(RotateLeft, x); place(RotateRight, x); }
        divide(x); place(ToggleThumbnails, x); divide(x); place(Options, x);
    }
    for (const auto& position : positions) {
        if (!position.show && GetFocus() == position.window) SetFocus(canvasWindow());
    }
    if (!slider && GetCapture() == zoomSlider_) ReleaseCapture();
    for (size_t i = 0; i < positions.size(); ++i) {
        const auto& [control, x, span, show] = positions[i];
        bottomLayout_[i] = {control, {x, y, x + span, y + tool}, show};
    }
    placeChromeControls(bar_, bottomLayout_, !paintsResizeChrome());
    if (zoomInput_ && IsWindowVisible(zoomInput_)) {
        if (IsRectEmpty(&zoomLabel_)) closeZoomInput(false, true);
        else SetWindowPos(zoomInput_, HWND_TOP, zoomLabel_.left, y, zoomLabel_.right - zoomLabel_.left,
                          tool, SWP_NOACTIVATE);
    }
    EnableWindow(GetDlgItem(bar_, ToggleThumbnails), canShowThumbnailStrip());
    RedrawWindow(bar_, nullptr, nullptr, RDW_INVALIDATE | RDW_NOERASE |
                 (paintsResizeChrome() ? RDW_NOCHILDREN : RDW_ALLCHILDREN));
}

bool App::presentRoundedDrag(const RECT& bounds) {
    if (!paintsResizeChrome() || !preferredCornerDiameter(CornerTarget::Viewer) || IsZoomed(window) ||
        (hasImage() && roundedDragCanvas_.bgra.empty())) return false;
    const int width = bounds.right - bounds.left, height = bounds.bottom - bounds.top;
    if (width <= 2 || height <= 2 || static_cast<std::uint64_t>(width) * height * 4 > 72ull * 1024 * 1024 ||
        !roundedDragFrame_.resize(nullptr, width, height)) return false;

    HDC dc = roundedDragFrame_.dc;
    fillChrome(dc, {0, 0, width, height}, colors_.chrome);
    const int contentWidth = width - 2;
    const int toolbarHeight = std::min(height - 2, ui::evenPixels(ui::bottomBarHeight, windowDpi(window)));
    const int toolbarTop = height - 1 - toolbarHeight;
    const bool pinnedStrip = thumbnailStrip_ && thumbnailStrip_->visible() && prefs_.pinThumbnails;
    const int stripTop = pinnedStrip ? std::max(1 + captionHeight_, toolbarTop - dip(ui::stripHeight)) : toolbarTop;
    const RECT canvasBox{1, 1 + captionHeight_, width - 1, stripTop};
    fillChrome(dc, canvasBox, colors_.canvas);
    const auto& pixels = roundedDragCanvas_;
    if (!hasImage() && !IsRectEmpty(&canvasBox)) {
        if (const int saved = SaveDC(dc)) {
            IntersectClipRect(dc, canvasBox.left, canvasBox.top, canvasBox.right, canvasBox.bottom);
            OffsetViewportOrgEx(dc, canvasBox.left, canvasBox.top, nullptr);
            const RECT area{0, 0, contentWidth, canvasBox.bottom - canvasBox.top};
            paintCanvasFallback(dc, area);
            for (const auto& [button, box, visible] : canvasActions(area))
                if (button && visible) paintButton(button, dc, box);
            RestoreDC(dc, saved);
        }
    } else if (!pixels.bgra.empty() && !IsRectEmpty(&canvasBox)) {
        BITMAPINFO format{};
        format.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        format.bmiHeader.biWidth = static_cast<LONG>(pixels.width);
        format.bmiHeader.biHeight = -static_cast<LONG>(pixels.height);
        format.bmiHeader.biPlanes = 1;
        format.bmiHeader.biBitCount = 32;
        const auto heightInside = canvasBox.bottom - canvasBox.top;
        const Point before{static_cast<float>(pixels.width), static_cast<float>(pixels.height)};
        const Point after{static_cast<float>(contentWidth), static_cast<float>(heightInside)};
        const Rect original = view_.bounds(before, imageSize());
        const Rect target = view_.bounds(after, imageSize());
        const double scale = hasImage() && original.width() > 0 && target.width() > 0 ?
            target.width() / original.width() : std::min(after.x / before.x, after.y / before.y);
        const int drawWidth = std::max(1, static_cast<int>(std::lround(scale * pixels.width)));
        const int drawHeight = std::max(1, static_cast<int>(std::lround(scale * pixels.height)));
        const int x = canvasBox.left + static_cast<int>(std::lround(target.left - scale * original.left));
        const int y = canvasBox.top + static_cast<int>(std::lround(target.top - scale * original.top));
        const int saved = SaveDC(dc);
        if (saved) IntersectClipRect(dc, canvasBox.left, canvasBox.top, canvasBox.right, canvasBox.bottom);
        SetStretchBltMode(dc, prefs_.pixels ? COLORONCOLOR : HALFTONE);
        SetBrushOrgEx(dc, 0, 0, nullptr);
        if (saved) {
            StretchDIBits(dc, x, y, drawWidth, drawHeight, 0, 0, pixels.width, pixels.height,
                          pixels.bgra.data(), &format, DIB_RGB_COLORS, SRCCOPY);
            RestoreDC(dc, saved);
        }
    }
    if (pinnedStrip) thumbnailStrip_->paintPinned(dc, {1, stripTop, width - 1, toolbarTop});
    layoutCaption(contentWidth);
    OffsetViewportOrgEx(dc, 1, 1, nullptr);
    paintCaption(dc, contentWidth);
    OffsetViewportOrgEx(dc, 0, toolbarTop - 1, nullptr);
    layoutToolbar(contentWidth, toolbarHeight);
    paintChrome(dc, RECT{0, 0, contentWidth, toolbarHeight});
    SetViewportOrgEx(dc, 0, 0, nullptr);
    SetDCBrushColor(dc, darkMode_ ? ui::darkWindowOutline : ui::lightWindowOutline);
    const RECT outer{0, 0, width, height};
    FrameRect(dc, &outer, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    const bool wasLayered = roundedDragActive_;
    submittingRoundedDrag_ = true;
    roundedDragActive_ = presentLayeredChromeResize(window, dc, roundedDragFrame_.pixels,
                                                    roundedDragFrame_.width, bounds);
    if (roundedDragActive_ && !wasLayered) {
        dragToolbarVisible_ = IsWindowVisible(bar_) != FALSE;
        ShowWindow(canvas, SW_HIDE);
        if (dragToolbarVisible_) ShowWindow(bar_, SW_HIDE);
    } else if (!roundedDragActive_ && wasLayered) {
        ShowWindow(canvas, SW_SHOWNA);
        if (dragToolbarVisible_) ShowWindow(bar_, SW_SHOWNA);
    }
    submittingRoundedDrag_ = false;
    return roundedDragActive_;
}

void App::layoutResizeChrome() {
    layoutCaption();
    RECT bottom{};
    GetClientRect(bar_, &bottom);
    layoutToolbar(bottom.right, bottom.bottom);
    UpdateWindow(window);
    UpdateWindow(bar_);
    if (!paintsResizeChrome()) {
        for (const auto& [control, box, show] : captionLayout_) if (show) UpdateWindow(control);
        for (const auto& [control, box, show] : bottomLayout_) if (show) UpdateWindow(control);
    }
}

void App::refresh(UINT detailDelay) {
    wheelZoom_.reset();
    if (inWebtoon()) {
        syncWebtoonGeometry();
        syncWebtoonPosition();
    } else updateEdgeTargets();
    if (!liveResize_) scheduleDetail(detailDelay);
    syncNavigator();
    invalidateBar();
    invalidateCanvas();
    if (firstFramePixels_) InvalidateRect(firstFrame_, nullptr, FALSE);
    for (HWND button : buttons_) {
        if (button) InvalidateRect(button, nullptr, FALSE);
    }
}

void App::syncButtons() {
    if (compareActive() && std::exchange(compare_.pendingPage, false))
        compare_.align(view_, imageSize(), compareViewport(canvasSize(), compare_.split), true);
    layoutCanvasActions();
    if (overflowBottom_) EnableWindow(overflowBottom_, hasImage());
    if (overflowAlbum_) EnableWindow(overflowAlbum_, hasImage());
    if (shouldStopSlideshow(hasImage(), loading_, [&] { return canNavigate(1); })) setSlideshow(false);
    const auto sync = [&](HWND button, bool enabled) {
        updateButtonEnabled(enabled, [&] { return GetFocus() == button; }, [&] { SetFocus(canvasWindow()); },
                            [&](bool value) { EnableWindow(button, value); });
    };
    for (size_t i = 0; i < toolbar.size(); ++i) {
        if (!buttons_[i]) continue;
        const Command id = toolbar[i].command;
        sync(buttons_[i], commandAvailable(id) && toolbarEnabled(id, hasImage(),
            [&] { return slideshow_ || canStartSlideshow(hasImage(), collectionSize()); },
            [&] { return canShowThumbnailStrip(); }, [&](unsigned side) { return canNavigate(side); }));
    }
    for (size_t i = 0; i < galleryCaption.size(); ++i) {
        const auto id = galleryCaption[i].command;
        sync(galleryButtons_[i], commandAvailable(id) && pictureSource().galleryEnabled(id));
        InvalidateRect(galleryButtons_[i], nullptr, FALSE);
    }
    std::wstring title;
    if (inWebtoon()) {
        title = webtoonTitle_;
    } else if (!current_.empty()) {
        title = compareActive() ? compareTitle() :
            activeArchive_ ? current_.filename().native() + L" › " + pictureFilename() : pictureFilename();
        if (!scanning_ && collectionSize() > 1 && index_ < collectionSize())
            title += L"  (" + std::to_wstring(index_ + 1) + L"/" + std::to_wstring(collectionSize()) + L")";
    } else if (hasImage()) title = tr(L"剪贴板图片");
    if (!picks_.items.empty()) title += L"  " + pickStatus();
    if (!title.empty()) title += L" — ";
    title += tr(viewerTitle);
    SetWindowTextW(window, title.c_str());
    syncBorderlessText();
    if (thumbnailStrip_ && thumbnailStrip_->visible() != thumbnailStripVisible()) layout();
    else {
        updateThumbnailStrip();
        refresh();
    }
}

void App::saveWindowState() {
    GetWindowPlacement(window, &placement_);
    savedStyle_ = GetWindowLongPtrW(window, GWL_STYLE);
    savedView_ = beforeReading_.value_or(view_);
    savedBeforeWidth_ = reading() ? beforeWidth_ : std::exchange(beforeWidth_, std::nullopt);
}

void App::toggleFullscreen() {
    releaseReadingScrollbar();
    if (borderless_) toggleBorderless();
    hideOverlayToolbar();
    if (!fullscreen_) {
        saveWindowState();
        fullscreen_ = true;
        MONITORINFO monitor{sizeof(MONITORINFO)};
        GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor);
        SetWindowLongPtrW(window, GWL_STYLE, savedStyle_ & ~WS_OVERLAPPEDWINDOW);
        SetWindowPos(window, nullptr, monitor.rcMonitor.left, monitor.rcMonitor.top,
            monitor.rcMonitor.right - monitor.rcMonitor.left, monitor.rcMonitor.bottom - monitor.rcMonitor.top,
            SWP_NOZORDER | SWP_FRAMECHANGED);
        if (!reading() && !compareActive()) view_.setMode(ZoomMode::Fit, canvasSize(), imageSize());
    } else {
        fullscreen_ = false;
        restoreWindow();
    }
    updateFrameCorners();
    layout();
}

void App::toggleBorderless() {
    releaseReadingScrollbar();
    if (isReadingButton(GetFocus())) SetFocus(canvasWindow());
    if (prefs_.readingTools == ReadingToolsMode::Timed) readingDirectAt_ = GetTickCount64();
    if (fullscreen_) toggleFullscreen();
    hideOverlayToolbar();
    if (borderless_) {
        borderless_ = false;
        stopWindowDrag();
        hideBorderlessTitle();
        restoreWindow();
    } else {
        saveWindowState();
        borderless_ = true;
        SetWindowLongPtrW(window, GWL_STYLE, savedStyle_ & ~WS_CAPTION);
        MONITORINFO monitor{sizeof(MONITORINFO)};
        if (IsZoomed(window) && GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor)) {
            const auto& area = monitor.rcWork;
            SetWindowPos(window, nullptr, area.left, area.top, area.right - area.left, area.bottom - area.top,
                         SWP_NOZORDER | SWP_FRAMECHANGED);
        } else {
            SetWindowPos(window, nullptr, 0, 0, 0, 0,
                         SWP_NOSIZE | SWP_NOMOVE | SWP_NOZORDER | SWP_FRAMECHANGED);
        }
        if (!reading() && !compareActive()) view_.setMode(ZoomMode::Cover, canvasSize(), imageSize());
    }
    syncCanvasComposition();
    updateFrameCorners();
    layout();
    if (borderless_ && reading()) revealBorderlessTitle();
}

void App::syncBorderlessText() {
    // The chapter can move without changing current_ or the initially opened archive member.
    const auto name = inWebtoon() ? webtoonTitle_ : compareActive() ? compareTitle() :
        !current_.empty() ? pictureFilename() : std::wstring(tr(viewerTitle));
    for (const auto title : {outsideTitle_, insideTitle_}) {
        if (!title) continue;
        SetWindowTextW(title, name.c_str());
        InvalidateRect(title, nullptr, FALSE);
    }
}

void App::updateBorderlessTitle() {
    if (!outsideTitle_ || !insideTitle_) return;
    if (!borderless_ || IsIconic(window) || !IsWindowVisible(window) || !titleOpacity_) {
        ShowWindow(outsideTitle_, SW_HIDE);
        ShowWindow(insideTitle_, SW_HIDE);
        return;
    }
    RECT frame{};
    GetWindowRect(window, &frame);
    const int height = dip(32);
    MONITORINFO monitor{sizeof(MONITORINFO)};
    const bool above = prefs_.borderlessTitle == BorderlessTitleMode::Above &&
        GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor) &&
        frame.top - height >= monitor.rcWork.top;
    const bool popup = above || (renderer_ && renderer_->transparent());
    const HWND title = popup ? outsideTitle_ : insideTitle_;
    const HWND other = popup ? insideTitle_ : outsideTitle_;
    const unsigned fullOpacity = above || highContrast_ ? 255 : 218;
    const auto opacity = static_cast<BYTE>(std::max(1u, (titleOpacity_ * fullOpacity + 127) / 255));
    SetLayeredWindowAttributes(title, 0, opacity, LWA_ALPHA);
    const RECT target = above ? RECT{frame.left, frame.top - height, frame.right, frame.top} :
                                RECT{frame.left, frame.top, frame.right, frame.top + height};
    RECT current{};
    GetWindowRect(title, &current);
    if (!IsWindowVisible(title) || !EqualRect(&target, &current)) {
        SetWindowPos(title, HWND_TOP, popup ? target.left : 0, popup ? target.top : 0,
                     target.right - target.left, height, SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_SHOWWINDOW);
    }
    if (IsWindowVisible(other)) ShowWindow(other, SW_HIDE);
}

void App::revealBorderlessTitle() {
    if (!borderless_) return;
    lastTitleHover_ = GetTickCount64();
    setTitleTarget(true, lastTitleHover_);
}

void App::hideBorderlessTitle() {
    KillTimer(window, titleTimer);
    titleRevealed_ = false;
    titleOpacity_ = 0;
    updateBorderlessTitle();
}

void App::setTitleTarget(bool visible, ULONGLONG now) {
    if (std::exchange(titleRevealed_, visible) == visible) return;
    const BYTE target = visible ? 255 : 0;
    if (!highContrast_ && titleOpacity_ != target && SetTimer(window, titleTimer, 16, nullptr)) {
        titleFadeFrom_ = titleOpacity_;
        titleFadeAt_ = now;
        return;
    }
    titleOpacity_ = target;
    updateBorderlessTitle();
    if (visible) SetTimer(window, titleTimer, 90, nullptr);
    else KillTimer(window, titleTimer);
}

void App::tickBorderlessTitle() {
    const ULONGLONG now = GetTickCount64();
    POINT cursor{};
    if (GetCursorPos(&cursor)) {
        const HWND hovered = WindowFromPoint(cursor);
        RECT top{};
        GetWindowRect(window, &top);
        top.bottom = std::min(top.bottom, top.top + dip(borderlessTitleHoverDip));
        if (windowDragOffset_ || hovered == outsideTitle_ || hovered == insideTitle_ ||
            IsChild(outsideTitle_, hovered) || IsChild(insideTitle_, hovered) ||
            ((hovered == canvas || hovered == window) && PtInRect(&top, cursor))) {
            lastTitleHover_ = now;
            setTitleTarget(true, now);
        }
    }
    if (now - lastTitleHover_ >= (reading() ? readingTitleDelayMs : titleHideDelayMs)) setTitleTarget(false, now);
    const int target = titleRevealed_ ? 255 : 0;
    if (titleOpacity_ == target) return;
    const BYTE opacity = highContrast_ ? static_cast<BYTE>(target) :
        overlayFadeOpacity(titleFadeFrom_, titleRevealed_, now - titleFadeAt_);
    if (std::exchange(titleOpacity_, opacity) != opacity) updateBorderlessTitle();
    if (opacity == target) {
        if (titleRevealed_) SetTimer(window, titleTimer, 90, nullptr);
        else KillTimer(window, titleTimer);
    }
}

COLORREF App::titleBackground(HWND title) const {
    return title == insideTitle_ && !highContrast_ ? RGB(28, 28, 29) : colors_.chrome;
}

void App::paintBorderlessTitle(HWND title, HDC dc) {
    RECT area{};
    GetClientRect(title, &area);
    const bool onImage = title == insideTitle_ && !highContrast_;
    const COLORREF text = onImage ? RGB(246, 246, 246) : colors_.text;
    const COLORREF grip = onImage ? RGB(184, 184, 187) : colors_.subtle;
    fill(dc, area, titleBackground(title));
    std::wstring name(GetWindowTextLengthW(title) + 1, L'\0');
    GetWindowTextW(title, name.data(), static_cast<int>(name.size()));
    const int center = area.right / 2;
    const int right = inWebtoon() ? area.right - dip(52) : center - dip(20);
    drawText(dc, font_, text, name.c_str(), {dip(12), 0, right, area.bottom},
             DT_VCENTER | DT_SINGLELINE | (inWebtoon() ? DT_PATH_ELLIPSIS : DT_END_ELLIPSIS));
    if (inWebtoon()) return;
    const int y = area.bottom / 2;
    fill(dc, {center - dip(9), y - dip(1), center + dip(9), y + dip(1)}, grip);
}

LRESULT App::borderlessResizeHit(POINT screen) const {
    if (IsZoomed(window)) return HTCLIENT;
    RECT frame{};
    if (!GetWindowRect(window, &frame) || !PtInRect(&frame, screen)) return HTCLIENT;
    const int margin = dip(6);
    const bool left = screen.x < frame.left + margin;
    const bool right = screen.x >= frame.right - margin;
    const bool bottom = screen.y >= frame.bottom - margin;
    bool top = screen.y < frame.top + margin;
    if (top) {
        MONITORINFO monitor{sizeof(MONITORINFO)};
        if (GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor))
            top = frame.top > monitor.rcWork.top;
    }
    if (top) return left ? HTTOPLEFT : right ? HTTOPRIGHT : HTTOP;
    if (bottom) return left ? HTBOTTOMLEFT : right ? HTBOTTOMRIGHT : HTBOTTOM;
    return left ? HTLEFT : right ? HTRIGHT : HTCLIENT;
}

void App::updateResizeCue() {
    RECT frame{};
    POINT pointer{};
    const bool visible = !menuLoop_ && !IsZoomed(window) && GetForegroundWindow() == window &&
                         GetWindowRect(window, &frame) && GetCursorPos(&pointer) && PtInRect(&frame, pointer);
    const int revealInset = dip(12);
    const auto now = GetTickCount64();
    if (visible && std::min({pointer.x - frame.left, frame.right - 1 - pointer.x,
                            pointer.y - frame.top, frame.bottom - 1 - pointer.y}) < revealInset)
        resizeCueLastSeen_ = now;
    const float opacity = resizeCueLastSeen_ ?
        std::max(0.f, 1.f - static_cast<float>(now - resizeCueLastSeen_) / ui::overlayDuration) : 0.f;
    if (resizeCueOpacity_ == opacity) return;
    resizeCueOpacity_ = opacity;
    invalidateCanvas();
}

void App::startWindowDrag(POINT screen) {
    if (!borderless_ || windowDragOffset_) return;
    RECT frame{};
    if (!GetWindowRect(window, &frame)) return;
    SetForegroundWindow(window);
    SetFocus(canvasWindow());
    SetCapture(window);
    if (GetCapture() != window) return;
    windowDragStart_ = screen;
    windowDragOffset_ = POINT{screen.x - frame.left, screen.y - frame.top};
    revealBorderlessTitle();
}

void App::moveWindowDrag(POINT screen) {
    if (!windowDragOffset_) return;
    POINT offset = *windowDragOffset_;
    if (IsZoomed(window)) {
        if (screen.x == windowDragStart_.x && screen.y == windowDragStart_.y) return;
        RECT frame{};
        GetWindowRect(window, &frame);
        const LONG maximizedWidth = std::max(1L, frame.right - frame.left);
        ShowWindow(window, SW_RESTORE);
        if (!windowDragOffset_) return;
        GetWindowRect(window, &frame);
        offset.x = MulDiv(offset.x, frame.right - frame.left, maximizedWidth);
    }
    LONG y = screen.y - offset.y;
    MONITORINFO monitor{sizeof(MONITORINFO)};
    if (GetMonitorInfoW(MonitorFromPoint(screen, MONITOR_DEFAULTTONEAREST), &monitor)) {
        if (screen.y <= monitor.rcWork.top + dip(6)) {
            y = monitor.rcWork.top;
            offset.y = std::max(0L, screen.y - y);
        } else {
            y = std::max(y, monitor.rcWork.top);
        }
    }
    windowDragOffset_ = offset;
    SetWindowPos(window, nullptr, screen.x - offset.x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

void App::stopWindowDrag() {
    if (!std::exchange(windowDragOffset_, std::nullopt)) return;
    if (GetCapture() == window) ReleaseCapture();
    lastTitleHover_ = GetTickCount64();
}

void App::restoreWindow() {
    SetWindowLongPtrW(window, GWL_STYLE, savedStyle_);
    SetWindowPlacement(window, &placement_);
    SetWindowPos(window, nullptr, 0, 0, 0, 0,
                 SWP_NOSIZE | SWP_NOMOVE | SWP_NOZORDER | SWP_FRAMECHANGED);
    if (!reading() && !compareActive() && savedView_) {
        view_ = *savedView_;
        beforeWidth_ = savedBeforeWidth_;
    }
    savedView_.reset();
    savedBeforeWidth_.reset();
}

LRESULT App::calculateClientArea(WPARAM wp, LPARAM lp) {
    captionHeight_ = 0;
    if (borderless_) return 0;
    if (fullscreen_ || !captionPin_) return DefWindowProcW(window, WM_NCCALCSIZE, wp, lp);
    auto& client = wp ? reinterpret_cast<NCCALCSIZE_PARAMS*>(lp)->rgrc[0] : *reinterpret_cast<RECT*>(lp);
    if (usesCompactFrame() && !IsZoomed(window)) {
        captionHeight_ = MulDiv(ui::captionMin, windowDpi(window), 96);
        compactChromeClient(client);
        return 0;
    }
    const RECT frame = client;
    DefWindowProcW(window, WM_NCCALCSIZE, wp, lp);
    // Preserve native resize borders while keeping maximized content in the monitor work area.
    const bool maximized = IsZoomed(window) != FALSE;
    LONG top = std::min(client.top, frame.top + (maximized ? resizeBorder() : 1));
    MONITORINFO monitor{sizeof(MONITORINFO)};
    if (maximized && GetMonitorInfoW(MonitorFromRect(&frame, MONITOR_DEFAULTTONEAREST), &monitor)) {
        top = std::max(top, monitor.rcWork.top);
        client.left = std::max(client.left, monitor.rcWork.left);
        client.right = std::min(client.right, monitor.rcWork.right);
        client.bottom = std::min(client.bottom, monitor.rcWork.bottom);
    }
    const int nativeCaption = usesLegacyWindowChrome()
        ? systemMetricAtDpi(SM_CYCAPTION, windowDpi(window)) : 0;
    captionHeight_ = std::max(dip(ui::captionMin), static_cast<int>(client.top - top + nativeCaption));
    client.top = top;
    return 0;
}

RECT App::captionRect() const {
    RECT rect{};
    GetClientRect(window, &rect);
    rect.bottom = captionHeight_;
    return rect;
}

void App::paintWindowFrame() const {
    paintChromeFrame(window, colors_.chrome, darkMode_ ? ui::darkWindowOutline : ui::lightWindowOutline);
}

void App::beginResize() {
    liveResize_ = true;
    if (thumbnailStrip_) thumbnailStrip_->pauseFileRefresh(true);
    resizeZoomStart_.reset();
    if (paintsResizeChrome() && preferredCornerDiameter(CornerTarget::Viewer) && renderer_) {
        renderer_->requestCanvasSnapshot();
        InvalidateRect(canvas, nullptr, FALSE);
        UpdateWindow(canvas);
        roundedDragCanvas_ = renderer_->takeCanvasSnapshot();
    }
    if (paintsResizeChrome()) {
        resizeFocus_ = GetFocus();
        setToolHover(nullptr);
        layoutResizeChrome();
    }
}

void App::endResize() {
    const bool layered = std::exchange(roundedDragActive_, false);
    if (layered) {
        submittingRoundedDrag_ = true;
        endLayeredChromeResize(window);
        ShowWindow(canvas, SW_SHOWNA);
        if (dragToolbarVisible_) ShowWindow(bar_, SW_SHOWNA);
        submittingRoundedDrag_ = false;
    }
    roundedDragFrame_.clear();
    roundedDragCanvas_ = {};
    const bool paintedTogether = paintsResizeChrome();
    const HWND focus = std::exchange(resizeFocus_, nullptr);
    liveResize_ = false;
    if (paintedTogether) {
        if (layered) layout(true);
        layoutResizeChrome();
        if (layered) {
            UpdateWindow(canvas);
            // The layered frame supplied its own outline. Repaint the non-client
            // surround at the final bounds, even if USER32 sent no final WM_SIZE.
            RedrawWindow(window, nullptr, nullptr,
                         RDW_FRAME | RDW_INVALIDATE | RDW_UPDATENOW | RDW_NOERASE | RDW_NOCHILDREN);
            GdiFlush();
        }
        if (IsWindowVisible(focus) && IsWindowEnabled(focus) && GetActiveWindow() == window &&
            (!GetFocus() || GetFocus() == window)) SetFocus(focus);
    }
    resizeZoomStart_.reset();
    if (thumbnailStrip_) thumbnailStrip_->pauseFileRefresh(false);
    refresh();
}

void App::onSize(WPARAM sizeType) {
    if (submittingRoundedDrag_ || roundedDragActive_) return;
    if (sizeType == SIZE_MINIMIZED) {
        releasePreloadedNative();
        if (thumbnailStrip_) thumbnailStrip_->layout({}, dpi_, false, prefs_.pinThumbnails);
        cancelQueuedBrowse();
        layoutCaption();
        hideOverlayToolbar();
        stopWindowDrag();
        hideBorderlessTitle();
        KillTimer(window, playbackTimer);
    } else {
        // The new rounded clip can expose an edge after WM_NCPAINT has already run.
        if (usesCompactFrame() && captionHeight_)
            paintWindowFrame();
        layout(true);
        advanceAnimation();
        if (paintsResizeChrome()) {
            UpdateWindow(window);
            UpdateWindow(bar_);
            GdiFlush();
        }
    }
}

LRESULT App::nonClientHitTest(WPARAM wp, LPARAM lp) {
    const POINT screen{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    if (borderless_) return borderlessResizeHit(screen);
    if (!captionHeight_) return DefWindowProcW(window, WM_NCHITTEST, wp, lp);
    if (usesCompactFrame()) {
        if (const auto resize = compactChromeResizeHit(window, screen); resize != HTCLIENT) return resize;
    }
    const auto hit = DefWindowProcW(window, WM_NCHITTEST, wp, lp);
    POINT point = screen;
    ScreenToClient(window, &point);
    const auto title = captionRect();
    if (!PtInRect(&title, point)) return hit;
    if (!IsZoomed(window) && point.y < resizeBorder() - 1) return HTTOP;
    for (size_t i = 0; i < captionButtons_.size(); ++i) {
        RECT button{};
        GetWindowRect(captionButtons_[i], &button);
        if (PtInRect(&button, screen)) return captionHits[i];
    }
    if (prefs_.windowLayout == WindowLayout::Original && point.x < dip(22)) return HTSYSMENU;
    const auto child = ChildWindowFromPointEx(window, point, CWP_SKIPINVISIBLE);
    if (child == captionPin_ || child == captionMore_ || child == overflowAlbum_ ||
        std::ranges::find(galleryButtons_, child) != galleryButtons_.end()) return HTCLIENT;
    return HTCAPTION;
}

void App::onWindowPosition(UINT flags) {
    if (submittingRoundedDrag_ || roundedDragActive_) return;
    if (trackViewerPlacement_ && !restoringViewerPlacement_ && !fullscreen_ &&
        !borderless_ && IsWindowVisible(window) && !IsZoomed(window) && !IsIconic(window))
        GetWindowRect(window, &normalWindowBounds_);
    if (flags & SWP_SHOWWINDOW) layoutCaption();
    if (!affectsWindowLayout(flags)) return;
    updateDisplayProfile();
    syncNavigator();
    updateBorderlessTitle();
    layoutReadingHint();
    placeOcrPane();
}

void App::onDisplayChange() {
    if (!IsIconic(window) && !IsZoomed(window) && !MonitorFromWindow(window, MONITOR_DEFAULTTONULL)) {
        RECT frame{};
        MONITORINFO monitor{sizeof(MONITORINFO)};
        if (GetWindowRect(window, &frame) &&
            GetMonitorInfoW(MonitorFromRect(&frame, MONITOR_DEFAULTTONEAREST), &monitor)) {
            const RECT target = relocatedFrame(frame, monitor, fullscreen_);
            SetWindowPos(window, nullptr, target.left, target.top, target.right - target.left,
                         target.bottom - target.top, SWP_NOZORDER | SWP_NOACTIVATE);
        }
    }
    updateDisplayProfile(true);
    syncNavigator();
    updateBorderlessTitle();
}

} // namespace ippview::viewer
