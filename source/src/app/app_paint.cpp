#include "app.h"
#include "localization.h"
#include "ui_font.h"
#include "linear_color.h"
#include <cwctype>
#include <commctrl.h>
#include <windowsx.h>

namespace ippview::viewer {

void fill(HDC dc, const RECT& rect, COLORREF color) {
    HBRUSH brush = CreateSolidBrush(color);
    FillRect(dc, &rect, brush);
    DeleteObject(brush);
}

namespace {
bool fillChecker(HDC dc, const RECT& rect, bool darkMode, float dpi, float shade = 0) {
    const int cell = std::max(8, static_cast<int>(std::lround(12 * dpi))), size = cell * 2;
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = size;
    info.bmiHeader.biHeight = -size;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    void* pixels{};
    const HBITMAP bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
    if (!bitmap) return false;
    auto shades = checkerColors(darkMode);
    if (shade > 0) for (auto& pixel : shades) {
        const auto channel = [shade](std::uint32_t value) {
            return static_cast<std::uint32_t>(std::lround((value & 255) * (1 - shade)));
        };
        pixel = 0xff000000u | (channel(pixel >> 16) << 16) | (channel(pixel >> 8) << 8) | channel(pixel);
    }
    auto* row = static_cast<std::uint32_t*>(pixels);
    for (int y = 0; y < size; ++y, row += size) {
        std::fill_n(row, cell, shades[y / cell]);
        std::fill_n(row + cell, cell, shades[1 - y / cell]);
    }
    HBRUSH brush = CreatePatternBrush(bitmap);
    DeleteObject(bitmap);
    if (!brush) return false;
    POINT origin{};
    SetBrushOrgEx(dc, 0, 0, &origin);
    FillRect(dc, &rect, brush);
    SetBrushOrgEx(dc, origin.x, origin.y, nullptr);
    DeleteObject(brush);
    return true;
}
} // namespace

void drawText(HDC dc, HFONT font, COLORREF color, const wchar_t* text, RECT rect, UINT flags) {
    HGDIOBJ old = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, color);
    DrawTextW(dc, text, -1, &rect, flags | DT_NOPREFIX);
    SelectObject(dc, old);
}

std::wstring fileSize(std::uintmax_t bytes) {
    wchar_t text[40]{};
    if (bytes >= 1024ull * 1024 * 1024) swprintf_s(text, L"%.2f GB", static_cast<double>(bytes) / (1024 * 1024 * 1024));
    else if (bytes >= 1024 * 1024) swprintf_s(text, L"%.1f MB", static_cast<double>(bytes) / (1024 * 1024));
    else if (bytes >= 1024) swprintf_s(text, L"%.1f KB", static_cast<double>(bytes) / 1024);
    else swprintf_s(text, L"%llu B", static_cast<unsigned long long>(bytes));
    return text;
}

void App::showFirstFrame(const DecodedPreview& decoded, bool allowAlpha) {
    if (compare_.bitmap) return;
    if (renderer_->hasDisplayProfile() && (decoded.image.colorManaged || prefs_.srgbFallback)) return;
    if (!firstFrame_ || firstFramePixels_ || graphicsPreference_ == GraphicsPreference::Warp ||
        (decoded.image.alpha && !allowAlpha) ||
        decoded.image.animationFrames >= 2 ||
        (view_.mode != ZoomMode::Fit && !reading()) || view_.turns || view_.flipX || view_.flipY) return;
    // Fit uses a 100% ceiling. Lay out the temporary PSD thumbnail at the
    // document bounds so the first frame and the arriving composite coincide.
    const auto& image = decoded.image;
    const bool quickDocument = quickFitPreview_ && image.photoshopSource == PhotoshopSource::Thumbnail;
    const Point imageSize{static_cast<float>(quickDocument ? image.documentWidth : image.width),
                          static_cast<float>(quickDocument ? image.documentHeight : image.height)};
    const auto raster = pixelBounds(view_.bounds(canvasSize(), imageSize));
    auto surface = decoded.pixels;
    if (decoded.startupFit && view_.mode == ZoomMode::Fit && !prefs_.pixels &&
        raster.width() == decoded.startupFit->width && raster.height() == decoded.startupFit->height)
        surface = decoded.startupFit;
    if (decoded.image.alpha) {
        // The fit surface is premultiplied BGRA. Use the same dimensions for
        // the DIB, its copy and the later Direct2D upload, even after resize.
        if (raster.width() != surface->width || raster.height() != surface->height ||
            surface->bgra.size() != static_cast<std::uint64_t>(surface->width) * surface->height * 4) return;
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = static_cast<LONG>(surface->width);
        info.bmiHeader.biHeight = -static_cast<LONG>(surface->height);
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        void* data{};
        firstFrameAlphaBitmap_.reset(CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &data, nullptr, 0));
        if (!firstFrameAlphaBitmap_) return;
        std::memcpy(data, surface->bgra.data(), surface->bgra.size());
    }
    firstFramePixels_ = std::move(surface);
    firstFrameImageSize_ = imageSize;
    ShowWindow(firstFrame_, SW_SHOWNOACTIVATE);
    InvalidateRect(firstFrame_, nullptr, FALSE);
    UpdateWindow(firstFrame_);
}

void App::hideFirstFrame() {
    if (!firstFramePixels_) return;
    ShowWindow(firstFrame_, SW_HIDE);
    firstFramePixels_.reset();
    firstFrameAlphaBitmap_.reset();
    cachedPngSource_.reset();
}

void App::paintFirstFrame(HDC dc) {
    if (!firstFramePixels_) return;
    RECT rect{};
    GetClientRect(firstFrame_, &rect);
    const Point size{static_cast<float>(rect.right), static_cast<float>(rect.bottom)};
    if (size.x <= 0 || size.y <= 0) return;
    const bool checker = canvasChecker() && fillChecker(dc, rect, darkMode_, dpi_);
    if (!checker) fill(dc, rect, colors_.canvas);
    const Rect bounds = pixelBounds(view_.bounds(size, firstFrameImageSize_));
    if (prefs_.imageShadow && !highContrast_) {
        drawImageShadow(bounds, dpi_, [&](Rect strip, float opacity) {
            const auto channel = [opacity](BYTE value) { return static_cast<BYTE>(std::lround(value * (1 - opacity))); };
            const RECT band{static_cast<LONG>(strip.left), static_cast<LONG>(strip.top),
                            static_cast<LONG>(strip.right), static_cast<LONG>(strip.bottom)};
            if (!checker || !fillChecker(dc, band, darkMode_, dpi_, opacity)) {
                fill(dc, band, RGB(channel(GetRValue(colors_.canvas)), channel(GetGValue(colors_.canvas)),
                                   channel(GetBValue(colors_.canvas))));
            }
        });
    }
    const auto& pixels = *firstFramePixels_;
    BITMAPINFO bitmap{};
    bitmap.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bitmap.bmiHeader.biWidth = static_cast<LONG>(pixels.width);
    bitmap.bmiHeader.biHeight = -static_cast<LONG>(pixels.height);
    bitmap.bmiHeader.biPlanes = 1;
    bitmap.bmiHeader.biBitCount = 32;
    bitmap.bmiHeader.biCompression = BI_RGB;
    SetStretchBltMode(dc, prefs_.pixels ? COLORONCOLOR : HALFTONE);
    SetBrushOrgEx(dc, 0, 0, nullptr);
    const int x = static_cast<int>(bounds.left);
    const int y = static_cast<int>(bounds.top);
    const int w = std::max(1, static_cast<int>(bounds.width()));
    const int h = std::max(1, static_cast<int>(bounds.height()));
    int drawn{};
    if (firstFrameAlphaBitmap_) {
        if (!checker && prefs_.checker && !highContrast_)
            fillChecker(dc, {x, y, x + w, y + h}, darkMode_, dpi_);
        if (const auto source = CreateCompatibleDC(dc)) {
            const auto original = SelectObject(source, firstFrameAlphaBitmap_.get());
            drawn = AlphaBlend(dc, x, y, w, h, source, 0, 0, static_cast<int>(pixels.width),
                               static_cast<int>(pixels.height), {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA});
            SelectObject(source, original);
            DeleteDC(source);
        }
    } else {
        drawn = StretchDIBits(dc, x, y, w, h, 0, 0, pixels.width, pixels.height,
                              pixels.bgra.data(), &bitmap, DIB_RGB_COLORS, SRCCOPY);
    }
    if (drawn > 0 && !previewPresentedMs_) {
        GdiFlush();
        previewPresentedMs_ = std::chrono::duration<double, std::milli>(
            Clock::now() - openStart_).count();
    }
}

std::array<ChromeControlPlacement, 3> App::canvasActions(RECT area) const {
    const int center = static_cast<int>(area.bottom * 0.46f);
    const bool visible = !hasImage() && !loading_ && !dropCue_ && !firstFramePixels_;
    const auto placement = [&](HWND button, bool show, int width, int y) -> ChromeControlPlacement {
        const int span = dip(width);
        const LONG x = (area.right - span) / 2;
        return {button, {x, y, x + span, y + dip(ui::button)}, visible && show};
    };
    return {placement(canvasOpen_, true, error_.empty() ? 128 : 172, center + dip(23)),
            placement(canvasPaste_, error_.empty(), 230, center + dip(59)),
            placement(canvasLocate_, !error_.empty() && !current_.empty(), 250, center + dip(59))};
}

void App::layoutCanvasActions() {
    if (!canvasOpen_ || !canvasPaste_ || !canvasLocate_) return;
    layoutReadingHint();
    RECT area{};
    GetClientRect(canvas, &area);
    SetWindowTextW(canvasOpen_, tr(activeArchive_ && archiveNeedsPassword(archiveProblem_) ?
        L"输入压缩包密码" : error_.empty() ? L"打开图片" : L"打开其他图片"));
    SetWindowTextW(canvasLocate_, tr(L"在资源管理器中定位"));
    std::wstring paste = tr(L"从剪贴板打开");
    const auto key = primaryShortcutLabel(prefs_.shortcuts, PastePicture);
    if (!key.empty()) paste += L"  " + key;
    SetWindowTextW(canvasPaste_, paste.c_str());
    for (const auto& [button, box, visible] : canvasActions(area)) {
        if (!visible && GetFocus() == button) SetFocus(canvas);
        SetWindowPos(button, HWND_TOP, box.left, box.top, box.right - box.left, box.bottom - box.top,
                     SWP_NOACTIVATE | (visible ? SWP_SHOWWINDOW : SWP_HIDEWINDOW));
    }
}

void App::paintDropCue(HDC dc, RECT rect) {
    if (IsRectEmpty(&rect)) return;
    const auto mix = [](BYTE base, BYTE ink) { return (94 * base + 6 * ink + 50) / 100; };
    const COLORREF tint = highContrast_ ? colors_.canvas :
        RGB(mix(GetRValue(colors_.canvas), GetRValue(colors_.accent)),
            mix(GetGValue(colors_.canvas), GetGValue(colors_.accent)),
            mix(GetBValue(colors_.canvas), GetBValue(colors_.accent)));
    fillChrome(dc, rect, tint);
    drawText(dc, headingFont_, colors_.accent, tr(L"松开以打开"), rect, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}

CanvasMotion App::canvasMotion() const {
    if (wheelZoom_) return CanvasMotion::Wheel;
    if (!viewInMotion()) return CanvasMotion::Still;
    if (panHeld() && (dragging_ || readingGrab_) && !loading_ && image_.animationFrames < 2 &&
        (!reading() || isPhotoshopReading())) return CanvasMotion::Pan;
    return CanvasMotion::Moving;
}

bool App::canOutputHdr() const {
    return nativeHdrDisplayAvailable && renderer_ && renderer_->displayColor().hdr &&
           (renderer_->sourcePeakNits() > 0 || image_.gainMapPending) && !image_.hdrScaleUnknown && image_.animationFrames < 2 &&
           !renderer_->transparent() && !renderer_->hdrRenderFailed();
}

bool App::showHdrSwitch() const {
    return nativeHdrDisplayAvailable && prefs_.showHdrButton && hasImage() && !loading_ && !slideshow_ && !inWebtoon() &&
           !liveVideo_ && !renderer_->transparent() && image_.animationFrames < 2 && !image_.hdrScaleUnknown &&
           (image_.gainMapPending || image_.toneMapped || renderer_->sourcePeakNits() > 0);
}

bool App::drawCanvas() {
    const bool wasHdr = renderer_->usingHdrOutput();
    renderer_->setHdrEnabled(hdrRequested_ && !compareSdr_ && canOutputHdr());
    const float opacity = detailOpacity();
    const bool transparent = renderer_->transparent();
    const bool strip = inWebtoon();
    if (strip) webtoon_->collect(*renderer_, webtoonDraw_, limitedCpu_);
    const auto vision = visionMarks();
    const auto grip = showsReadingGrip() ?
        std::optional{ReadingGrip{readingGripBounds(), readingDock().second,
            (prefs_.visionToolbar && !qrResults_.empty()) || readingHint_ || reading()}} : std::nullopt;
    CanvasAppearance appearance{
        .background = colors_.canvas,
        .checker = prefs_.checker && (strip || image_.alpha) && !highContrast_ && !transparent,
        .shadow = prefs_.imageShadow && !highContrast_ && !(transparent && image_.alpha),
        .canvasChecker = canvasChecker(),
        .titleHoverHeight = transparent ? static_cast<UINT>(dip(borderlessTitleHoverDip)) : 0u,
        .dropCue = dropCue_,
        .resizeCueOpacity = resizeCueOpacity_,
        .readingScrollbar = readingScrollbar(),
        .webtoon = strip,
        .readingTiles = webtoonDraw_,
        .visionMarks = vision,
        .readingGrip = grip,
        .alpha = image_.alpha,
        .pixels = prefs_.pixels,
        .dpiScale = dpi_,
        .overview = overview(),
        .overviewStyle = colors_.overview,
        .detailOpacity = opacity,
        .navigationOpacity = edgeOpacity_,
        .dark = darkMode_,
        .highContrast = highContrast_,
        .manageDisplay = (strip ? prefs_.embeddedIcc : image_.colorManaged) || prefs_.srgbFallback,
        .liveResize = liveResize_,
        .motion = canvasMotion(),
    };
    if (compareActive()) prepareCompare(appearance);
    if (!renderer_->draw(displayView(), imageSize(), appearance)) return false;
    if (wasHdr != renderer_->usingHdrOutput()) invalidateReadingOverlay();
    framePresented(opacity);
    return true;
}

void App::framePresented(float opacity) {
    if (!wheelZoom_) wheelFramePending_ = false;
    if (smoke_.hold) {
        ++smokeFrameCount_;
        if (reading() && readingOffset() != smokeReadingOffset_) {
            smokeReadingOffset_ = readingOffset();
            ++smokeReadingFrames_;
            if (inWebtoon()) {
                if (!webtoonDraw_.empty() && std::ranges::all_of(webtoonDraw_, [](const auto& tile) {
                    return tile.bitmap != nullptr;
                })) ++smokeReadingCovered_;
            } else {
                const float required = std::min(1.f, view_.scale(canvasSize(), imageSize()));
                if (previewDensity() >= required || (activeDetail_ && opacity >= 1 &&
                    activeDetail_->density() + .001f >= required &&
                    activeDetail_->source.contains(visibleSource(canvasSize())))) ++smokeReadingCovered_;
            }
        }
        if (smokeDisplayFrameMs_ < 0)
            smokeDisplayFrameMs_ = std::chrono::duration<double, std::milli>(Clock::now() - smokeDisplayChange_).count();
    }
    if (activeDetail_ && opacity >= 1 && !wheelZoom_) {
        if (!std::exchange(detailPresented_, true)) {
            smokePresentedDetailGeneration_ = renderer_->detailGeneration();
            if (smokeDetailRequested_)
                smokeDetailMs_ = std::chrono::duration<double, std::milli>(
                    Clock::now() - smokeDetailStart_).count();
        }
        if (image_.regionDecoder == RegionDecoder::IppStill) presentIppStillDetail();
    }
    if (presentedMs_ != 0) return;

    scheduleVision();
    presentedMs_ = std::chrono::duration<double, std::milli>(Clock::now() - openStart_).count();
    if (firstFramePixels_) {
        // Keep the GDI child visible until the compositor has processed the GPU frame behind it.
        DwmFlush();
        hideFirstFrame();
        previewHandoffMs_ = std::chrono::duration<double, std::milli>(
            Clock::now() - openStart_).count();
    }
    finishBrowseFrame();
    updateThumbnailStrip();
    startAnimation();
    scanAfterFirstFrame();
    probeLivePhoto();
    schedulePreload();
    if (auto write = std::exchange(pendingDiskPreview_, std::nullopt)) submitDiskWrite(std::move(*write));
}

void App::paintCanvas(HDC dc) {
    if (loading_ && holdBrowseFrame_ && renderer_ && !dropCue_ && !firstFramePixels_) {
        RECT viewport{};
        // Leave a fully covered frame on screen until the new image is ready.
        // Exposed or resized areas still need the normal background paint.
        if (renderer_->transparent() ||
            (GetClientRect(canvas, &viewport) && renderer_->compositionCovers(viewport))) return;
    }
    syncCanvasComposition();
    if (hasImage() && drawCanvas()) return;
    if (loading_ && !hasImage()) {
        // Publish the background and the static label together. Do not expose
        // a cleared canvas between the previous presentation and this one.
        RECT bounds{}, dirty{};
        GetClientRect(canvas, &bounds);
        if (GetClipBox(dc, &dirty) == ERROR) dirty = bounds;
        if (!IsRectEmpty(&dirty))
            paintBuffered(dc, dirty, [&](HDC buffer) { paintCanvasFallback(buffer, bounds); });
        if (renderer_) renderer_->hidePresentation();
        return;
    }
    if (renderer_) renderer_->hidePresentation();
    if (hasImage() && !dropCue_) {
        finishBrowseFrame();
        scanAfterFirstFrame();
    }
    RECT rect{};
    GetClientRect(canvas, &rect);
    paintCanvasFallback(dc, rect);
}

void App::paintCanvasFallback(HDC dc, RECT rect) {
    const bool checker = canvasChecker() && fillChecker(dc, rect, darkMode_, dpi_);
    if (!checker) fill(dc, rect, colors_.canvas);
    if (dropCue_) { paintDropCue(dc, rect); return; }
    const auto& palette = darkMode_ ? dark : light;
    const COLORREF muted = checker ? palette.subtle : canvasHint_;
    const int center = static_cast<int>(rect.bottom * 0.46f);
    const bool failed = hasImage() || !error_.empty();
    const COLORREF ink = failed || highContrast_ || prefs_.canvasColor ? (checker ? palette.text : canvasInk_) :
                         darkMode_ ? RGB(184, 187, 190) : RGB(86, 90, 94);
    if (loading_ && !hasImage()) {
        std::shared_ptr<const PixelBuffer> thumb;
        if (archivePreview_ && !archiveScanning_ && !borderless_) {
            const std::lock_guard lock(archivePreview_->mutex);
            thumb = archivePreview_->thumbnail;
        }
        if (thumb && rect.right >= dip(100) && rect.bottom >= dip(144)) {
            const float scale = std::min({dip(160) / static_cast<float>(thumb->width),
                                          dip(120) / static_cast<float>(thumb->height),
                                          rect.right / static_cast<float>(thumb->width)});
            const int width = static_cast<int>(thumb->width * scale);
            const int height = static_cast<int>(thumb->height * scale);
            BITMAPINFO bitmap{};
            bitmap.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            bitmap.bmiHeader.biWidth = static_cast<LONG>(thumb->width);
            bitmap.bmiHeader.biHeight = -static_cast<LONG>(thumb->height);
            bitmap.bmiHeader.biPlanes = 1;
            bitmap.bmiHeader.biBitCount = 32;
            bitmap.bmiHeader.biCompression = BI_RGB;
            const int top = center - height / 2;
            SetStretchBltMode(dc, HALFTONE);
            SetBrushOrgEx(dc, 0, 0, nullptr);
            const int drawn = StretchDIBits(dc, (rect.right - width) / 2, top, width, height,
                                            0, 0, thumb->width, thumb->height, thumb->bgra.data(),
                                            &bitmap, DIB_RGB_COLORS, SRCCOPY);
            if (drawn > 0 && !archiveThumbnailMs_) {
                GdiFlush();
                archiveThumbnailMs_ = std::chrono::duration<double, std::milli>(
                    Clock::now() - openStart_).count();
            }
            drawText(dc, font_, muted, tr(L"缩略预览"), {0, top + height, rect.right, top + height + dip(31)},
                     DT_CENTER | DT_SINGLELINE | DT_VCENTER);
            return;
        }
        drawText(dc, font_, muted, tr(L"正在加载"), rect, DT_CENTER | DT_SINGLELINE | DT_VCENTER);
        return;
    }
    const int icon = dip(48);
    const LONG left = (rect.right - icon) / 2;
    if (!checker)
        drawChromeGlyph(dc, {left, center - dip(100), left + icon, center - dip(100) + icon},
                        failed ? Glyph::Warning : Glyph::EmptyPicture, dpi_ * (48.f / 19),
                        failed ? colors_.subtle : colors_.disabled, colors_.canvas);
    const wchar_t* heading = hasImage() ? tr(L"图形设备暂时无法显示图片。") :
        failed ? tr(L"无法打开此图片") : tr(L"打开图片");
    const RECT title{0, center - dip(45), rect.right, center - dip(13)};
    if (!failed && !checker)
        drawUiTextOnSurface(dc, titleFont_, title, heading, ink, colors_.canvas, DT_CENTER);
    else
        drawText(dc, failed ? headingFont_ : titleFont_, ink, heading, title,
                 DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    if (hasImage()) return;
    const int inset = std::max(0, static_cast<int>(rect.right - dip(360)) / 2);
    const auto shortcut = failed ? std::wstring{} : primaryShortcutLabel(prefs_.shortcuts, Open);
    const std::wstring hint = failed ? tr(error_.c_str()) : std::wstring(tr(L"拖入图片或文件夹，也可双击")) +
        (shortcut.empty() ? L"" : tr(L"或按 "));
    const RECT line{inset, center - dip(10), rect.right - inset, center + dip(22)};
    SIZE hintSize{}, keySize{};
    const auto previousFont = SelectObject(dc, font_);
    GetTextExtentPoint32W(dc, hint.c_str(), static_cast<int>(hint.size()), &hintSize);
    GetTextExtentPoint32W(dc, shortcut.c_str(), static_cast<int>(shortcut.size()), &keySize);
    SelectObject(dc, previousFont);
    const int keyWidth = keySize.cx + dip(12);
    if (!shortcut.empty() && hintSize.cx + keyWidth + dip(4) <= rect.right - dip(20)) {
        const LONG hintLeft = (rect.right - hintSize.cx - keyWidth - dip(4)) / 2;
        const LONG keyLeft = hintLeft + hintSize.cx + dip(4);
        const RECT key{keyLeft, center - dip(4), keyLeft + keyWidth, center + dip(16)};
        drawText(dc, font_, muted, hint.c_str(), {hintLeft, line.top, keyLeft, line.bottom}, DT_SINGLELINE | DT_VCENTER);
        roundChrome(dc, key, dip(chromeCornerDiameter), colors_.chrome, colors_.border);
        drawText(dc, metaFont_, colors_.text, shortcut.c_str(), key, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    } else {
        drawText(dc, font_, muted, (hint + shortcut).c_str(), line, DT_CENTER | DT_WORDBREAK | DT_END_ELLIPSIS);
    }
}

void App::paintChrome(HDC dc, std::optional<RECT> proposed) {
    RECT rc{};
    if (proposed) rc = *proposed;
    else GetClientRect(bar_, &rc);
    fill(dc, rc, colors_.chrome);
    fill(dc, {0, 0, rc.right, 1}, colors_.border);
    if (paintsResizeChrome()) {
        for (const auto& [control, box, show] : bottomLayout_) {
            if (!show) continue;
            if (control == zoomSlider_) paintZoomSlider(dc, box);
            else paintButton(control, dc, box);
        }
    }
    const RECT info = infoLabel_;
    const HFONT font = metaFont_;
    const int lineY = (rc.bottom + 2 - dip(ui::barDivider)) / 2;
    for (unsigned i = 0; i < barDividerCount_; ++i) {
        const int x = barDividers_[i];
        fill(dc, {x, lineY, x + 1, lineY + dip(ui::barDivider)}, colors_.border);
    }
    std::wstring details;
    if (visionCrop_) details = tr(L"拖动框选图片区域，Esc 取消");
    else if (visionOcrPending_) details = tr(L"正在识别文字…");
    else if (compareSdr_) details = tr(L"SDR 对照 · 松开恢复 HDR");
    else if (!browseFeedback_.empty()) details = browseFeedback_;
    else if (compareActive()) details = compareTitle();
    else if (archiveScanning_ || extractingArchive_) {
        details = tr(archiveScanning_ ? L"正在读取压缩包…" : L"正在提取原图…");
    } else if (loading_) {
        details = tr(L"正在加载…");
    } else if (inWebtoon()) {
        details = webtoonTitle_;
    } else if (showingPreviewNotice()) {
        details = std::wstring(tr(image_.rawSource != RawSource::None && !activeArchive_ && prefs_.rawFull ?
            L"完整像素不可用" : L"仅预览")) + L" · " +
            std::to_wstring(image_.preview.width) + L" × " + std::to_wstring(image_.preview.height);
    } else if (activeArchive_) {
        details = pictureFilename() + L" (" + std::to_wstring(index_ + 1) + L"/" + std::to_wstring(collectionSize()) + L")";
    } else if (hasImage() && prefs_.showImageInfo) {
        details = current_.empty() ? std::wstring(tr(L"剪贴板图片")) :
            std::to_wstring(image_.width) + L" × " + std::to_wstring(image_.height);
        const bool gallery = prefs_.windowLayout == WindowLayout::Gallery;
        if (gallery && hasSourceFile()) {
            auto format = current_.extension().native();
            if (!format.empty()) {
                format.erase(0, 1);
                for (auto& character : format) character = static_cast<wchar_t>(std::towupper(character));
                details = format;
            } else if (current_.empty()) details += tr(L" · 剪贴板");
        }
        if (rc.right >= dip(ui::wide) && hasSourceFile())
            details += L" · " + fileSize(image_.fileBytes);
        if (image_.pages > 1) details += tr(L"   ·   第 ") + std::to_wstring(page_ + 1) + L" / " + std::to_wstring(image_.pages) + tr(L" 页");
        if (image_.rawSource == RawSource::Full) details += tr(L"   ·   RAW 完整解码");
        if (image_.animationFrames > 1) {
            const wchar_t* format = image_.animation == AnimationFormat::Apng ? L"APNG" :
                                    image_.animation == AnimationFormat::Webp ? L"WebP" :
                                    image_.animation == AnimationFormat::Avif ? L"AVIFS" :
                                    image_.animation == AnimationFormat::Jxl ? L"JXL" :
                                    image_.animation == AnimationFormat::Mng ? L"MNG" :
                                    image_.animation == AnimationFormat::Ani ? L"ANI" :
                                    image_.animation == AnimationFormat::Heif ? L"HEIF" : L"GIF";
            details += std::wstring(L"   ·   ") + format + L" " + std::to_wstring(image_.animationFrames) + tr(L" 帧");
        }
        const float previewScale = previewDensity();
        const float scale = view_.scale(canvasSize(), imageSize());
        if (previewScale < 1 && scale > previewScale) {
            const bool covered = activeDetail_ && activeDetail_->source.contains(visibleSource(canvasSize()));
            const bool native = covered && activeDetail_->native() && scale >= 1;
            const bool preview = scale > (covered ? activeDetail_->density() : previewScale) * 1.12f;
            if ((native || preview) && !IsRectEmpty(&info)) {
                const std::wstring_view longest = tr(L" · 原像素");
                details += longest;
                SIZE extent{};
                const auto old = SelectObject(dc, font);
                const bool fits = GetTextExtentPoint32W(dc, details.data(), static_cast<int>(details.size()), &extent) &&
                                  extent.cx <= info.right - info.left;
                SelectObject(dc, old);
                details.resize(details.size() - longest.size());
                if (fits) details += native ? longest : tr(L" · 预览");
            }
        }
    }
    if (!IsRectEmpty(&info))
        drawText(dc, font, loading_ ? colors_.promptHint : colors_.subtle, details.c_str(), info,
                 DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    if (hasImage() && prefs_.showZoom && !IsRectEmpty(&zoomLabel_) && (!zoomInput_ || !IsWindowVisible(zoomInput_))) {
        wchar_t scale[40]{};
        swprintf_s(scale, L"%.1f%%", currentZoom() * 100);
        drawText(dc, font, colors_.text, scale, zoomLabel_,
                 DT_RIGHT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    }
}

void App::paintZoomSlider(HDC dc) {
    RECT client{};
    GetClientRect(zoomSlider_, &client);
    paintZoomSlider(dc, client);
}

void App::paintZoomSlider(HDC dc, RECT client) {
    fill(dc, client, colors_.chrome);
    const bool enabled = IsWindowEnabled(zoomSlider_) != FALSE;
    const int position = static_cast<int>(SendMessageW(zoomSlider_, TBM_GETPOS, 0, 0));
    const COLORREF accent = highContrast_ ? colors_.selected : colors_.accent;
    const COLORREF rail = enabled && highContrast_ ? colors_.subtle : colors_.border;
    const RECT track = zoomTrack(client);
    drawChromeSlider(dc, client, track, dpi_, static_cast<float>(position) / zoomSliderMax,
                     GetCapture() == zoomSlider_, colors_.chrome, rail, enabled ? accent : rail,
                     enabled ? accent : colors_.subtle);
    drawKeyboardFocus(zoomSlider_, dc, client, colors_.text);
}

void App::paintButton(HWND button, HDC dc) {
    RECT rect{};
    GetClientRect(button, &rect);
    paintButton(button, dc, rect);
}

void App::paintButton(HWND button, HDC dc, RECT rect) {
    const auto id = static_cast<Command>(GetDlgCtrlID(button));
    if (isReadingButton(button)) {
        const bool enabled = IsWindowEnabled(button) != FALSE;
        const bool hot = readingHover_ == button && enabled;
        const bool selected = (id == ReadingLock && readingLocked_) || readingMenuOpen_ == button ||
            (id == Borderless && borderless_) || (id == ToggleHdr && renderer_->usingHdrOutput()) ||
            (id == ScanQr && presentingVision_) || (id == RecognizeText && (visionOcrPending_ || !ocrWords_.empty()));
        const bool pressed = enabled && (Button_GetState(button) & BST_PUSHED) != 0;
        const bool focused = (id != ToggleHdr || readingKeyboardFocus_ == button || highContrast_) && GetFocus() == button &&
                             !(SendMessageW(button, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS);
        const auto surface = readingPanelBackground(darkMode_, highContrast_);
        const bool exitHot = id == ReadingExit && (hot || pressed);
        const auto face = highContrast_ ? (hot || selected || pressed ? GetSysColor(COLOR_HIGHLIGHT) : surface) :
            id == ToggleHdr && selected ? colors_.accent :
            exitHot ? (darkMode_ ? RGB(71, 39, 42) : RGB(252, 232, 230)) :
            selected || pressed ? colors_.selected : hot ? colors_.hover : surface;
        const auto ink = !enabled ? colors_.subtle : highContrast_ ? (face != surface ? GetSysColor(COLOR_HIGHLIGHTTEXT) : GetSysColor(COLOR_WINDOWTEXT)) :
            id == ToggleHdr && selected ? colors_.accentText :
            exitHot ? (darkMode_ ? RGB(255, 138, 128) : RGB(196, 43, 28)) :
            selected || pressed ? colors_.accent : colors_.text;
        const auto glyph = id == ScanQr ? Glyph::QrCode : id == RecognizeText ? Glyph::OcrText :
            id == PlayLivePhoto ? Glyph::Play : id == FolderSortMenu ? Glyph::Sort :
            id == LongImageReading ? Glyph::LongImageEnter : id == ReadingWidthMenu ? Glyph::LongImageWidth :
            id == Borderless ? Glyph::Borderless : id == ReadingExit ? Glyph::LongImageExit :
            readingLocked_ ? Glyph::LongImageLock : Glyph::LongImageUnlock;
        fill(dc, rect, surface);
        if (focused) {
            RECT ring = rect;
            InflateRect(&ring, -1, -1);
            roundChrome(dc, ring, dip(12), colors_.accent, colors_.accent);
            InflateRect(&ring, -2, -2);
            roundChrome(dc, ring, dip(9), face, face);
        } else if (face != surface) {
            RECT background = rect;
            InflateRect(&background, -1, -1);
            roundChrome(dc, background, dip(12), face, face);
        }
        if (id == ToggleHdr)
            drawText(dc, metaFont_, ink, L"HDR", rect, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        else drawChromeGlyph(dc, rect, glyph, dpi_, ink, face);
        if (highContrast_ && selected && enabled) drawSelectionMark(dc, rect, dip(1), ink);
        return;
    }
    if (button == canvasOpen_ || button == canvasPaste_ || button == canvasLocate_) {
        const bool primary = button == canvasOpen_;
        const bool pressed = (Button_GetState(button) & BST_PUSHED) != 0;
        const bool enabled = IsWindowEnabled(button) != FALSE;
        const bool highlighted = primary && enabled && !pressed;
        const COLORREF face = highlighted ? primaryButtonFace(button, colors_, highContrast_) :
            pressed ? colors_.pressed : enabled && hovered_ == button ? colors_.hover : colors_.canvas;
        const COLORREF ink = !enabled ? colors_.disabled : highlighted ? colors_.accentText :
            highContrast_ && pressed ? colors_.accentText :
            button == canvasPaste_ && !pressed && hovered_ != button ? canvasHint_ : colors_.text;
        fill(dc, rect, colors_.canvas);
        roundChrome(dc, rect, dip(ui::buttonDiameter), face, face);
        wchar_t label[128]{};
        GetWindowTextW(button, label, static_cast<int>(std::size(label)));
        if (!primary || highContrast_) drawKeyboardFocus(button, dc, rect, ink);
        RECT text = rect;
        InflateRect(&text, -dip(6), -dip(2));
        drawUiTextOnSurface(dc, font_, text, label, ink, face, DT_CENTER);
        return;
    }
    if (id == Pin || id == CaptionMore || id == BottomOverflow || id == AlbumOverflow) {
        const bool pinned = id == Pin && prefs_.pinned;
        const bool pressed = (Button_GetState(button) & BST_PUSHED) != 0;
        const bool active = GetActiveWindow() == window;
        const COLORREF background = pressed ? colors_.pressed : pinned ? colors_.selected :
                                   hovered_ == button ? colors_.hover : colors_.chrome;
        const COLORREF ink = highContrast_ && (pressed || pinned) ? colors_.accentText : pinned ? colors_.accent :
                             active ? colors_.text : colors_.subtle;
        fill(dc, rect, colors_.chrome);
        InflateRect(&rect, -dip(2), -1);
        if (background != colors_.chrome) roundChrome(dc, rect, dip(ui::buttonDiameter), background, background);
        drawKeyboardFocus(button, dc, rect, ink);
        drawChromeGlyph(dc, rect, id == Pin ? (pinned ? Glyph::Pinned : Glyph::Pin) : Glyph::Overflow, dpi_, ink, background);
        return;
    }
    if (id == Exit || id == CaptionMinimize || id == CaptionMaximize) {
        const HWND title = GetParent(button);
        const bool pressed = (Button_GetState(button) & BST_PUSHED) != 0 ||
                             (pressedCaption_ == button && hovered_ == button);
        const bool hot = hovered_ == button || pressed;
        const bool close = id == Exit;
        const COLORREF background = !hot ? titleBackground(title) :
            highContrast_ ? colors_.selected : close ? (pressed ? ui::closePressed : ui::closeHover) :
            pressed ? colors_.selected : colors_.hover;
        const COLORREF normalInk = title == insideTitle_ && !highContrast_ ? RGB(246, 246, 246) :
                                   title != window || GetActiveWindow() == window ? colors_.text : colors_.subtle;
        const COLORREF ink = hot && highContrast_ ? colors_.accentText : hot && close ? RGB(255, 255, 255) : normalInk;
        const Glyph symbol = close ? Glyph::Close : id == CaptionMinimize ? Glyph::Minus :
                             IsZoomed(window) ? Glyph::Restore : Glyph::Maximize;
        fill(dc, rect, background);
        drawKeyboardFocus(button, dc, rect, ink);
        drawChromeGlyph(dc, rect, symbol, dpi_, ink, background);
        return;
    }
    const auto match = std::ranges::find(toolbar, id, &Tool::command);
    const auto titleTool = std::ranges::find(galleryCaption, id, &Tool::command);
    const bool caption = GetParent(button) == window && titleTool != galleryCaption.end();
    if (match == toolbar.end() && !caption) return;
    const auto& tool = caption ? *titleTool : *match;
    fill(dc, rect, colors_.chrome);
    if (caption) InflateRect(&rect, -dip(2), -dip(1));
    const bool disabled = !IsWindowEnabled(button);
    const bool selected = !disabled && checked(tool.command) && (hasImage() || tool.command == ToggleThumbnails ||
                                                    tool.command == Fullscreen || tool.command == SlideShow);
    const bool hot = !disabled && hovered_ == button;
    const bool down = !disabled && (Button_GetState(button) & BST_PUSHED);
    const bool highlight = highContrast_ && (hot || selected || down);
    const COLORREF background = highlight || selected || down ? colors_.selected : hot ? colors_.hover : colors_.chrome;
    if (selected || hot || down) roundChrome(dc, rect, dip(ui::barButtonDiameter), background, background);
    const COLORREF ink = disabled ? colors_.disabled : highlight ? colors_.accentText :
        id == DeletePicture ? colors_.danger : selected || down ? colors_.accent : colors_.text;
    drawChromeGlyph(dc, rect, id == SlideShow && slideshow_ ? Glyph::Stop : tool.glyph, dpi_, ink, background);
    if (id == Options && updates_.hasBadge() && prefs_.autoUpdateCheck) {
        const auto dot = RECT{rect.right - dip(10), rect.top + dip(2), rect.right - dip(2), rect.top + dip(10)};
        roundChrome(dc, dot, dip(8), colors_.accent, background);
    }
    if (highContrast_ && selected) drawSelectionMark(dc, rect, dip(1), ink);
    drawKeyboardFocus(button, dc, rect, ink);
}

} // namespace ippview::viewer
