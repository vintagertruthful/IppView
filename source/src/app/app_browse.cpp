#include "app.h"
#include "localization.h"
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>

namespace ippview::viewer {

constexpr UINT preloadNativeMs = 3000;

void App::setSlideshow(bool playing) {
    if (playing == slideshow_) return;
    if (playing) {
        if (inWebtoon() || !canStartSlideshow(hasImage(), collectionSize()) ||
            !SetTimer(window, slideTimer, 3000, nullptr)) return;
    } else {
        KillTimer(window, slideTimer);
    }
    slideshow_ = playing;
    if (const auto button = GetDlgItem(bar_, SlideShow)) {
        SetWindowTextW(button, playing ? tr(L"停止幻灯片") : tr(L"播放幻灯片"));
        EnableWindow(button, playing || canStartSlideshow(hasImage(), collectionSize()));
        InvalidateRect(button, nullptr, FALSE);
    }
    updateShortcutLabels();
    if (playing && !canNavigate(1)) openCollectionIndex(0);
}

void App::applyFolder() {
    auto completed = folders_->take();
    if (!completed) return;
    if (completed->first.selectFirst && completed->first.order != prefs_.folderOrder) {
        folders_->submit({std::move(completed->first.root), prefs_.folderOrder, true});
        return;
    }
    auto& result = completed->second;
    const bool initialScan = std::exchange(scanning_, false);
    if (completed->first.selectFirst) {
        selectingFolder_ = false;
        if (!result.paths.empty()) {
            picks_.restore(files_);
            folder_ = std::move(completed->first.root);
            files_ = std::move(result.paths);
            thumbnailStrip_->reset();
            open(files_.front(), {.buildFolder = false, .wholeChapter = true});
        } else if (smoke_.report.empty()) {
            MessageBoxW(window, tr(L"此文件夹中没有可显示的图片。"), appName, MB_ICONINFORMATION);
        }
    } else {
        const bool filtered = picks_.filtered;
        if (filtered) picks_.restore(files_);
        const auto it = std::ranges::find_if(result.paths, [&](const auto& p) { return samePath(p, current_); });
        index_ = static_cast<size_t>(it - result.paths.begin());
        if (it == result.paths.end()) result.paths.push_back(current_);
        const bool changed = files_ != result.paths;
        if (changed) {
            cancelQueuedBrowse();
            files_ = std::move(result.paths);
            thumbnailStrip_->reset();
        }
        if (filtered) {
            picks_.filtered = true;
            refreshPickedView();
        } else if (initialScan && inWebtoon())
            webtoon_->start(current_, prefs_.autoExif, prefs_.embeddedIcc, files_, {});
        else if (changed) reorderWebtoon();
        if (completed->first.reportExplorerFallback && !result.followedExplorer)
            showBrowseFeedback(L"无法读取此文件夹的资源管理器顺序，暂按名称升序。");
    }
    if (files_.size() <= 1) {
        previewCache_.displayed.reset();
        previewCache_.displayedRequest = {};
    }
    syncButtons();
    schedulePreload();
}

std::optional<size_t> App::adjacentIndex(int step) const {
    const auto count = static_cast<std::ptrdiff_t>(collectionSize());
    if (count < 2) return {};
    auto next = static_cast<std::ptrdiff_t>(index_) + step;
    if (prefs_.loop) next = (next + count) % count;
    if (next >= 0 && next < count && next != static_cast<std::ptrdiff_t>(index_))
        return static_cast<size_t>(next);
    return {};
}

void App::showBrowseFeedback(const wchar_t* text) {
    browseFeedback_ = tr(text);
    SetTimer(window, boundaryTimer, ui::feedbackTime, nullptr);
    invalidateBar();
}

void App::navigate(std::int64_t steps) {
    if (!steps) return;
    if (inWebtoon()) {
        stopReadingScroll();
        const int direction = steps < 0 ? -1 : 1;
        for (; steps && webtoon_->canJump(direction); steps -= direction) webtoon_->jump(direction);
        scheduleProgress();
        refresh();
        return;
    }
    // One wheel message can cross many files. Only sequential mode needs the intermediate frames.
    if (!prefs_.sequentialBrowse && (steps < -1 || steps > 1) && collectionSize() > 1) {
        const auto count = static_cast<std::int64_t>(collectionSize());
        const auto current = static_cast<std::int64_t>(index_);
        const auto offset = prefs_.loop ? steps % count : std::clamp(steps, -current, count - 1 - current);
        const auto target = static_cast<size_t>((current + offset + count) % count);
        browseDirection_ = steps < 0 ? -1 : 1;
        if (target != index_) openCollectionIndex(target);
        if (!prefs_.loop && offset != steps)
            showBrowseFeedback(steps < 0 ? L"已是第一张" : L"已是最后一张");
        return;
    }
    while (steps) {
        const int step = steps < 0 ? -1 : 1;
        const auto next = adjacentIndex(step);
        if ((hasImage() || activeArchive_) && collectionSize()) {
            if (!next) showBrowseFeedback(step < 0 ? L"已是第一张" : L"已是最后一张");
            else if (step < 0 && !index_) showBrowseFeedback(L"已到最后一张");
            else if (step > 0 && index_ + 1 == collectionSize()) showBrowseFeedback(L"已回到第一张");
        }
        if (!next) {
            cancelQueuedBrowse();
            return;
        }
        if (prefs_.sequentialBrowse && !IsIconic(window) &&
            (awaitingBrowseFrame_ || GetTickCount64() < browseReadyAt_)) {
            pendingBrowseSteps_ = steps;
            scheduleQueuedBrowse();
            return;
        }
        browseDirection_ = step;
        openCollectionIndex(*next);
        steps -= step;
    }
}

void App::cancelQueuedBrowse() {
    pendingBrowseSteps_ = 0;
    KillTimer(window, browseTimer);
}

void App::scheduleQueuedBrowse() {
    if (!pendingBrowseSteps_ || awaitingBrowseFrame_) return;
    const auto now = GetTickCount64();
    const auto delay = browseReadyAt_ > now ? static_cast<UINT>(browseReadyAt_ - now) : 1;
    if (!SetTimer(window, browseTimer, delay, nullptr)) {
        browseReadyAt_ = 0;
        PostMessageW(window, WM_TIMER, browseTimer, 0);
    }
}

void App::finishBrowseFrame() {
    if (!std::exchange(awaitingBrowseFrame_, false)) return;
    // Leave the submitted preview on screen before consuming the remaining navigation steps.
    browseReadyAt_ = GetTickCount64() + 36;
    scheduleQueuedBrowse();
}

DecodeRequest App::previewRequest(const fs::path& file, unsigned page, bool preserveView) const {
    const Point size = canvasSize();
    DecodeRequest request{file, static_cast<unsigned>(std::clamp(size.x * 1.6f, 2304.0f, 4096.0f)),
                  static_cast<unsigned>(std::clamp(size.y * 1.6f, 1296.0f, 4096.0f)), page, 0,
                  prefs_.autoExif, prefs_.cache == CacheMode::Disk};
    request.cachePngRows = prefs_.cache != CacheMode::Disabled;
    request.retainIppStillSource = prefs_.cache != CacheMode::Disabled;
    request.retainRawRows = true;
    request.retainJxlRows = prefs_.cache != CacheMode::Disabled;
    request.retainJpegScans = prefs_.cache != CacheMode::Disabled;
    if (request.diskCache) request.diskOptions = configuredDiskCache();
    if (jpegQuarterPreview_ && !preserveView && !borderless_) {
        request.jpegFitWidth = static_cast<unsigned>(size.x);
        request.jpegFitHeight = static_cast<unsigned>(size.y);
    }
    request.measureTiming = !smoke_.report.empty();
    request.embeddedIcc = prefs_.embeddedIcc;
    request.advancedColor = renderer_->needsLinearPixels();
    request.deferGainMap = request.advancedColor && !(preserveView && hdrRequested_ && renderer_->displayColor().hdr);
    if (const auto output = renderer_->displayColor(); output.hdr) {
        request.sdrWhiteNits = output.sdrWhite;
        request.displayPeakNits = output.peakNits;
    }
    if (prefs_.rawFull && isRawPath(file)) request.rawMode = RawMode::Full;
    return request;
}

void App::releasePreloadedNative() {
    if (!preloadNativeUntil_) return;
    KillTimer(window, preloadNativeTimer);
    preloadNativeUntil_ = 0;
    previewCache_.releaseNative();
}

void App::rememberPreview(DecodeRequest request, DecodedPreview preview, bool preload,
                          std::optional<PreviewTexture> texture) {
    if (preview.image.heifGainMap || !canCachePreview(preview, texture.has_value())) return;
    preview.startupFit.reset();
    preview.image.nativeRows.reset();
    preview.image.pngRows.reset();
    preview.image.pngViewportRows.reset();
    preview.image.jpegScans.reset();
    // A quick reversal benefits from the same single-slot handoff as a
    // completed read-ahead. The source still owns its global reservation.
    // A speculative grid must not displace a useful source on the way back.
    const auto bytes = preview.image.ippStillRebuildBytes;
    const auto now = GetTickCount64();
    if (prefs_.cache == CacheMode::Memory && !IsIconic(window) && !request.archive && preview.image.ippStillRevision &&
        preview.image.ippStillSource && bytes && bytes <= 24 * MiB) {
        releasePreloadedNative();
        // The small native planes already count against the global budget.
        // Keep one while its fit preview is useful, even if the user pauses
        // before advancing. Larger or memory-constrained handoffs are brief.
        MEMORYSTATUSEX memory{sizeof(memory)};
        if (bytes <= 12 * MiB && GlobalMemoryStatusEx(&memory) && memory.dwMemoryLoad < 85 &&
            memory.ullAvailPhys >= 512 * MiB && memory.ullAvailVirtual >= 256 * MiB)
            preloadNativeUntil_ = MAXULONGLONG;
        else if (SetTimer(window, preloadNativeTimer, preloadNativeMs, nullptr))
            preloadNativeUntil_ = now + preloadNativeMs;
        else preview.image.ippStillSource.reset();
    } else preview.image.ippStillSource.reset();
    preview.diskKey.reset();
    previewCache_.remember(std::move(request), std::move(preview), std::move(texture), preload);
}

void App::cancelPreload() {
    if (images_) previewCache_.cancelPreload(*images_, loading_);
}

void App::cancelPreviewWork() {
    KillTimer(window, preloadTimer);
    previewCache_.cancelAll(*images_);
    cancelQuickImage();
}

void App::schedulePreload() {
    if (!inWebtoon() && hasImage() && presentedMs_ && !loading_ && !scanning_ && collectionSize() > 1)
        SetTimer(window, preloadTimer, limitedCpu_ ? 300 : 150, nullptr);
}

void App::preloadAdjacent() {
    KillTimer(window, preloadTimer);
    if (inWebtoon() || !hasImage() || !presentedMs_ || loading_ || scanning_ || pendingBrowseSteps_ ||
        previewCache_.preloading() || IsIconic(window)) return;
    if (activeDetail_ && activeDetail_->bytes() > regionByteLimit) return;
    const auto viewport = canvasSize();
    if (viewport.x * viewport.y >= 6 * MiB) return;
    if (dragging_ || seeking_ || movingOverview_ || pendingDetail_) {
        schedulePreload();
        return;
    }
    MEMORYSTATUSEX memory{sizeof(memory)};
    if (!GlobalMemoryStatusEx(&memory) || memory.dwMemoryLoad >= 90 ||
        memory.ullAvailPhys < 256 * MiB || memory.ullAvailVirtual < 128 * MiB) {
        previewCache_.clearEntries();
        return;
    }
    auto next = adjacentIndex(browseDirection_);
    if (!next) next = adjacentIndex(-browseDirection_);
    if (!next || (!activeArchive_ && !samePath(files_[*next].parent_path(), current_.parent_path()))) return;
    auto request = collectionRequest(*next);
    const auto limit = activeArchive_ ? archivePreviewLimit : (limitedCpu_ ? 16 : 64) * MiB;
    if (previewCache_.contains(request) || (request.archive &&
        (request.archive.item().status != ArchiveStatus::Ok || request.archive.item().size > limit ||
         (request.archive.item().encrypted && !request.archive.password)))) return;
    if (request.rawMode == RawMode::Full) return;
    request.speculative = true;
    request.archiveReadAhead = request.archive && *next > index_;
    previewCache_.submitPreload(*images_, std::move(request), limit);
}

bool App::canNavigate(unsigned side) const {
    if (inWebtoon()) return webtoon_->canJump(side == 0 ? -1 : 1);
    return collectionSize() > 1 && (prefs_.loop || (side == 0 ? index_ > 0 : index_ + 1 < collectionSize()));
}

std::optional<unsigned> App::edgeAt(Point point) const {
    if (menuLoop_ || !hasImage() || dragging_ || movingOverview_ || readingGrab_) return {};
    if (const auto scroll = readingScrollbar(); scroll && scroll->track.contains(point)) return {};
    const auto size = canvasSize();
    const float radius = edgeButtonRadius * dpi_;
    for (unsigned side = 0; side < edgeOpacity_.size(); ++side) {
        const auto center = edgeButtonCenter(size, dpi_, side);
        const float x = point.x - center.x, y = point.y - center.y;
        if (canNavigate(side) && x * x + y * y <= radius * radius) {
            const auto nav = overview();
            if (!nav || !nav->panel.contains(point)) return side;
        }
    }
    return {};
}

void App::updateEdgePointer(std::optional<Point> point) {
    edgePointer_ = point;
    updateEdgeTargets();
}

void App::updateEdgeTargets() {
    std::array<float, 2> target{};
    if (!menuLoop_ && edgePointer_ && hasImage() && !dragging_ && !movingOverview_ && !readingGrab_) {
        const auto point = *edgePointer_;
        const auto scrollbar = readingScrollbar();
        const bool overScrollbar = scrollbar && scrollbar->track.contains(point);
        if (overScrollbar && std::exchange(edgeOpacity_[1], 0.0f) != 0) invalidateCanvas();
        const auto size = canvasSize();
        const unsigned side = point.x < size.x / 2 ? 0 : 1;
        const float distance = side == 0 ? point.x : size.x - point.x;
        if (!overScrollbar && distance >= 0 && distance <= dip(92) && std::abs(point.y - size.y / 2) <= dip(76) &&
            canNavigate(side)) {
            const auto nav = overview();
            if (!nav || !nav->panel.contains(point)) {
                const auto hovered = edgeAt(point);
                target[side] = hovered == side ? (pressedEdge_ == side ? 1.0f : 0.92f) : darkMode_ ? 0.85f : 0.8f;
            }
        }
    }
    if (target == edgeTarget_) return;
    edgeTarget_ = target;
    if (!hasImage() || highContrast_ || !SetTimer(window, animationTimer, 15, nullptr)) {
        edgeOpacity_ = edgeTarget_;
        invalidateCanvas();
    }
}

bool App::pressEdge(Point point) {
    pressedEdge_ = edgeAt(point);
    if (!pressedEdge_) return false;
    SetFocus(canvasWindow());
    SetCapture(canvasWindow());
    updateEdgePointer(point);
    return true;
}

bool App::releaseEdge(std::optional<Point> point) {
    const auto pressed = std::exchange(pressedEdge_, std::nullopt);
    if (!pressed) return false;
    if (GetCapture() == canvasWindow()) ReleaseCapture();
    updateEdgePointer(point);
    if (point && edgeAt(*point) == pressed) navigate(*pressed == 0 ? -1 : 1);
    return true;
}

float App::detailOpacity() const {
    if (detailBlendStart_ == Clock::time_point{}) return 1;
    const float ms = std::chrono::duration<float, std::milli>(Clock::now() - detailBlendStart_).count();
    const float remaining = 1.0f - std::min(ms / 72.0f, 1.0f);
    return 1.0f - 0.55f * remaining * remaining;
}

void App::animateCanvas() {
    const bool blending = detailOpacity() < 1;
    if (!blending) detailBlendStart_ = {};
    for (unsigned side = 0; side < edgeOpacity_.size(); ++side) {
        auto& opacity = edgeOpacity_[side];
        opacity += std::clamp(edgeTarget_[side] - opacity, -0.12f, 0.12f);
    }
    invalidateCanvas();
    if (!blending && edgeOpacity_ == edgeTarget_) KillTimer(window, animationTimer);
}

void App::choose() {
    std::wstring buffer(32768, L'\0');
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = window;
    std::wstring filter = tr(L"图片和压缩包");
    filter.push_back(L'\0');
    for (const auto extension : supportedImageExtensions()) {
        filter.push_back(L'*');
        filter.append(extension);
        filter.push_back(L';');
    }
    filter.append(L"*.zip;*.cbz;*.7z;*.cb7;*.rar;*.cbr;*.tar");
    filter.push_back(L'\0');
    filter += tr(L"压缩包（ZIP、7z、RAR、TAR）");
    filter.push_back(L'\0');
    filter += L"*.zip;*.cbz;*.7z;*.cb7;*.rar;*.cbr;*.tar";
    filter.append(translateLiteral(L"\0所有文件\0*.*\0"));
    filter.push_back(L'\0');
    dialog.lpstrFilter = filter.c_str();
    dialog.lpstrFile = buffer.data();
    dialog.nMaxFile = static_cast<DWORD>(buffer.size());
    dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!loading_ && !renderer_->ready() && !limitedCpu_ && graphicsPreference_ == GraphicsPreference::LowPower) {
        fileDialogOpen_ = true;
        startGraphics();
    }
    const bool selected = GetOpenFileNameW(&dialog) != FALSE;
    if (selected) open(buffer.c_str());
    if (std::exchange(fileDialogOpen_, false) && !loading_ && !dropHover_ && !renderer_->ready())
        cancelGraphicsPreparation();
}

} // namespace ippview::viewer
