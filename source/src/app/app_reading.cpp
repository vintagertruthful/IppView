#include "app.h"
#include "localization.h"

namespace ippview::viewer {

constexpr ULONGLONG readingReminderDuration = 3600;

void App::chooseReadingWidth(ReadingWidth width) {
    view_.readingWidth = width;
    view_.readingValue = readingValue(prefs_, width);
    view_.readingDpi = dpi_;
    view_.readingScale = 0;
    webtoonWidth_.reset();
}

bool App::canStartWebtoon() const {
    return hasImage() && !loading_ && !selectingFolder_ && !current_.empty() && image_.animationFrames < 2 &&
           (activeArchive_ ? isWebtoonPath(archiveSaveName(activeArchive_.item().name)) :
                             isWebtoonPath(current_));
}

void App::beginWebtoon(bool automatic) {
    clearVision(true);
    if (view_.mode == ZoomMode::Reading) endReading();
    if (!webtoon_) {
        try {
            webtoon_ = std::make_unique<Webtoon>(window, webtoonLayoutReady, webtoonPixelsReady);
        } catch (const std::exception&) {
            return;
        }
    }
    chooseReadingWidth(prefs_.readingWidth);
    openingDefaultWebtoon_ = automatic;
    dismissReadingHint();
    stopAnimation();
    setSlideshow(false);
    cancelQueuedBrowse();
    KillTimer(window, preloadTimer);
    cancelPreload();
    cancelPngCache();
    clearDetail(true);
    hideFirstFrame();
    browseFeedback_.clear();
    scanAfterFirstFrame();
    if (scanning_) webtoon_->start(current_, prefs_.autoExif, prefs_.embeddedIcc, {}, {});
    else webtoon_->start(current_, prefs_.autoExif, prefs_.embeddedIcc, files_, activeArchive_);
    syncWebtoonPosition();
    syncButtons();
    layoutReadingHint();
    SetFocus(canvasWindow());
}

void App::leaveWebtoon(bool openSelected) {
    flushProgress();
    resumeChapter_.reset();
    clearVision(true);
    const auto selected = openSelected && webtoon_->ready() ? webtoon_->path() : fs::path{};
    auto archivePage = openSelected ? webtoon_->archivePage() : ArchiveImage{};
    hideReadingTooltip(true);
    stopReadingScroll();
    releaseReadingScrollbar();
    openingDefaultWebtoon_ = false;
    webtoon_->reset();
    webtoonDraw_.clear();
    webtoonWidth_.reset();
    webtoonTitle_.clear();
    readingLocked_ = false;
    layoutReadingHint();
    if (archivePage && archivePage != activeArchive_) {
        open(selected, {.buildFolder = false, .skipAutoReading = true, .entry = std::move(archivePage)});
    } else if (!selected.empty() && !samePath(current_, selected)) {
        const bool known = std::ranges::any_of(files_, [&](const auto& file) { return samePath(file, selected); });
        open(selected, {.buildFolder = !known, .skipAutoReading = true});
    } else {
        if (openSelected) {
            skipAutoReading_ = readingCheckPending_ = true;
            considerReading(image_, true);
            hideReadingReminder();
        }
        syncButtons();
        schedulePreload();
        scheduleVision();
    }
    SetFocus(canvasWindow());
}

void App::applyWebtoonLayout() {
    if (!inWebtoon()) return;
    if (!webtoon_->applyLayout(files_, activeArchive_, openingDefaultWebtoon_)) {
        if (!webtoon_->ready()) syncWebtoonPosition();
        return;
    }
    const bool automatic = std::exchange(openingDefaultWebtoon_, false);
    if (webtoon_->size() < 2) {
        const auto progress = webtoon_->progress();
        leaveWebtoon(false);
        if (automatic) {
            // A single page or an unreadable neighbour is normal on automatic entry.
            readingCheckPending_ = true;
            considerReading(image_, true);
            refresh();
            return;
        }
        const auto message = progress.status != ArchiveStatus::Ok ? archiveStatusMessage(progress.status) :
            progress.limited ? L"部分图片超出阅读预算，可读取的静态页不足两张。" :
            activeArchive_ ? L"此压缩包需要至少两张静态 JPEG、PNG、WebP、AVIF、PSD 或 PSB 图片才能连续阅读。" :
                             L"此文件夹需要至少两张静态 JPEG、PNG、WebP、AVIF、PSD 或 PSB 图片才能连续阅读。";
        MessageBoxW(window, tr(message), appName, MB_ICONINFORMATION);
        return;
    }
    restoreChapterProgress();
    if (prefs_.readingTools == ReadingToolsMode::Timed) readingDirectAt_ = GetTickCount64();
    refresh();
}

void App::reorderWebtoon() {
    if (!inWebtoon() || !webtoon_->reorder(files_, activeArchive_)) return;
    scheduleProgress();
    stopReadingScroll();
    releaseReadingScrollbar();
    visionChapterPage_.reset();
}

void App::syncWebtoonGeometry(bool keepCenter) {
    const auto size = canvasSize();
    const bool relative = view_.readingWidth == ReadingWidth::Actual || view_.readingWidth == ReadingWidth::Percent;
    const float native = relative ? Webtoon::referenceWidth : imageSize().x;
    const float width = View::readingCanvasWidth(size, view_.readingWidth, dpi_, native, view_.readingValue);
    webtoon_->resize(size, webtoonWidth_.value_or(width), keepCenter, relative);
}

void App::syncWebtoonPosition() {
    if (webtoon_->ready()) {
        const auto page = webtoon_->selected();
        if (visionChapterPage_ != page) {
            clearVision(true);
            visionChapterPage_ = page;
            layoutReadingHint();
        }
        scheduleVision();
    }
    auto title = webtoon_->ready() ? webtoon_->label() : std::wstring(tr(L"正在读取章节…"));
    if (!webtoon_->ready()) {
        const auto progress = webtoon_->progress();
        if (progress.total) {
            title += L" " + std::to_wstring(progress.inspected) + L"/" + std::to_wstring(progress.total);
            title += tr(L" · 已验证 ") + std::to_wstring(progress.verified);
        }
        title += tr(L" · Esc 取消");
    } else if (const auto status = webtoon_->progress().status; status != ArchiveStatus::Ok) {
        title += L" · ";
        title += tr(archiveStatusMessage(status));
    } else if (webtoon_->limited()) title += tr(L" · 超出阅读预算");
    else if (webtoon_->damaged() || !webtoon_->nativeWidth()) title += tr(L" · 无法读取");
    if (title != webtoonTitle_) {
        webtoonTitle_ = title;
        SetWindowTextW(window, (title + L" — " + tr(viewerTitle)).c_str());
        InvalidateRect(window, nullptr, FALSE);
        syncBorderlessText();
        if (borderless_ && webtoon_->ready() && GetActiveWindow() == window) revealBorderlessTitle();
        invalidateBar();
    }
    for (const auto& [id, side] : {std::pair{Previous, 0u}, std::pair{Next, 1u}}) {
        const auto button = GetDlgItem(bar_, id);
        const bool enabled = canNavigate(side);
        if (button && enabled != (IsWindowEnabled(button) != FALSE)) {
            if (!enabled && GetFocus() == button) SetFocus(canvasWindow());
            EnableWindow(button, enabled);
        }
    }
    updateEdgeTargets();
}

float App::activeWebtoonPageWidth() const {
    const unsigned width = webtoon_->nativeWidth();
    return width ? static_cast<float>(width) : std::max(1.0f, imageSize().x);
}

double App::readingOffset() const {
    if (inWebtoon()) return webtoon_->offset();
    return view_.readingOffset(canvasSize(), firstFramePixels_ ? firstFrameImageSize_ : imageSize());
}

double App::readingLimit() const {
    if (inWebtoon()) return webtoon_->limit();
    return view_.readingLimit(canvasSize(), firstFramePixels_ ? firstFrameImageSize_ : imageSize());
}

void App::setReadingOffset(double offset) {
    scheduleProgress();
    if (inWebtoon()) {
        webtoon_->scroll(offset);
        syncWebtoonPosition();
    } else {
        view_.scrollReading(canvasSize(), firstFramePixels_ ? firstFrameImageSize_ : imageSize(), offset);
        scheduleVision();
    }
}

void App::beginReading(Point image) {
    hideReadingTooltip(true);
    hideReadingReminder();
    if (!reading()) {
        beforeReading_ = view_;
        view_.setMode(ZoomMode::Reading, canvasSize(), image);
        chooseReadingWidth(prefs_.readingWidth);
        if (prefs_.readingTools == ReadingToolsMode::Timed) readingDirectAt_ = GetTickCount64();
        if (borderless_) revealBorderlessTitle();
        if (cachedPngSource_) hideFirstFrame();
    }
    layoutReadingHint();
}

void App::endReading() {
    flushProgress();
    hideReadingTooltip(true);
    stopReadingScroll();
    releaseReadingScrollbar();
    readingLocked_ = false;
    const auto previous = std::exchange(beforeReading_, std::nullopt).value_or(View{});
    const bool transformed = view_.turns != previous.turns || view_.flipX != previous.flipX || view_.flipY != previous.flipY;
    view_.mode = previous.mode;
    view_.manualScale = previous.manualScale;
    view_.pan = transformed ? View::Pan{} : previous.pan;
    if (transformed && previous.mode == ZoomMode::Width) view_.setMode(ZoomMode::Width, canvasSize(), imageSize());
    view_.clamp(canvasSize(), imageSize());
    layoutReadingHint();
}

void App::considerReading(const Image& image, bool ready) {
    if (!readingCheckPending_) return;
    if (!ready && prefs_.defaultWebtoon && offerProgress_) return;
    const auto size = canvasSize();
    const Point source{static_cast<float>(image.width), static_cast<float>(image.height)};
    const auto oriented = view_.orientedSize(source);
    const float width = View::readingCanvasWidth(size, prefs_.readingWidth, dpi_, oriented.x,
                                                 readingValue(prefs_, prefs_.readingWidth));
    const bool eligible = oriented.x > 0 && width > 0 && size.y > 0 &&
        oriented.y >= oriented.x * 2.5f && oriented.y * (width / oriented.x) > size.y;
    if (!skipAutoReading_ && !slideshow_ && eligible && !reading() &&
        (carryReading_ || prefs_.longImageDetection == LongImageDetection::Auto))
        beginReading(source);
    if (!ready) return;
    readingCheckPending_ = carryReading_ = false;
    if (prefs_.readingTools == ReadingToolsMode::Timed) readingDirectAt_ = GetTickCount64();
    readingHint_ = eligible && prefs_.longImageDetection != LongImageDetection::Off;
    if (readingHint_ && !reading() && !slideshow_ && prefs_.readingReminder &&
        prefs_.longImageDetection == LongImageDetection::Prompt)
        readingReminderUntil_ = GetTickCount64() + readingReminderDuration;
    layoutReadingHint();
}

float App::readingBottom() const {
    const auto size = canvasSize();
    if (!borderless_ && overlayToolbar()) {
        const auto strip = thumbnailStripVisible() ? dip(ui::stripHeight) : 0;
        return std::clamp(static_cast<float>(toolbarTop_ - captionHeight_ - strip), 0.0f, size.y);
    }
    if (!borderless_ && thumbnailStripVisible() && !prefs_.pinThumbnails)
        return std::max(0.0f, size.y - dip(ui::stripHeight));
    return size.y;
}

std::optional<ReadingScrollbar> App::readingScrollbar() const {
    if (!reading() || !prefs_.readingScrollbar || !hasImage()) return {};
    const auto size = canvasSize();
    const double limit = readingLimit();
    if (limit <= 0 || size.x < dip(44)) return {};
    const float right = size.x - dip(11);
    Rect track{right - dip(18), static_cast<float>(readingControlsTop()), right, readingBottom() - dip(12)};
    if (animationBar_) {
        const auto bar = animationBar_->canvasBounds();
        if (bar && bar->right >= track.left && bar->left <= track.right &&
            bar->bottom > track.top && bar->top < track.bottom) {
            if (bar->top - track.top >= track.bottom - bar->bottom) track.bottom = static_cast<float>(bar->top - dip(4));
            else track.top = static_cast<float>(bar->bottom + dip(4));
        }
    }
    const float minimum = static_cast<float>(dip(30));
    if (track.height() <= minimum + dip(8)) return {};
    const bool active = readingGrab_ || (edgePointer_ && track.contains(*edgePointer_) &&
                                          !(dragging_ && isPhotoshopReading()));
    const float height = std::clamp(static_cast<float>(track.height() * size.y / (limit + size.y)),
                                    minimum, track.height() - 1);
    const float y = track.top + (track.height() - height) * static_cast<float>(readingOffset() / limit);
    const float halfWidth = static_cast<float>(dip(active || highContrast_ || renderer_->transparent() ? 5 : 3));
    const float center = (track.left + track.right) / 2;
    return ReadingScrollbar{track, {center - halfWidth, y, center + halfWidth, y + height}, active};
}

void App::stopReadingScroll() {
    if (std::exchange(readingTarget_, std::nullopt)) KillTimer(window, readingScrollTimer);
}

void App::viewportChanged() {
    scheduleDetail();
    syncNavigator();
    invalidateCanvas();
}

void App::scrollReading(double amount, bool smooth) {
    if (!reading()) return;
    const double current = readingOffset();
    const double previous = readingTarget_.value_or(current);
    const double base = (previous - current) * amount < 0 ? current : previous;
    const double target = std::clamp(base + amount, 0.0, readingLimit());
    BOOL animate = FALSE;
    if (smooth && !highContrast_) SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &animate, 0);
    if (!animate || std::abs(target - current) < 2 || !SetTimer(window, readingScrollTimer, 15, nullptr)) {
        stopReadingScroll();
        setReadingOffset(target);
        viewportChanged();
        if (firstFramePixels_) InvalidateRect(firstFrame_, nullptr, FALSE);
        return;
    }
    readingTarget_ = target;
    lastReadingTick_ = GetTickCount64() - 15;
    tickReadingScroll();
}

void App::tickReadingScroll() {
    if (!readingTarget_) return;
    const auto now = GetTickCount64();
    const auto elapsed = std::clamp<ULONGLONG>(now - std::exchange(lastReadingTick_, now), 1, 60);
    const double current = readingOffset();
    const double target = std::min(*readingTarget_, readingLimit());
    const double distance = target - current;
    const double step = distance * (1.0 - std::exp(-static_cast<double>(elapsed) / 32.0));
    if (std::abs(distance) < 1) {
        setReadingOffset(target);
        stopReadingScroll();
    } else setReadingOffset(current + step);
    viewportChanged();
    if (firstFramePixels_) InvalidateRect(firstFrame_, nullptr, FALSE);
}

bool App::pressReadingScrollbar(Point point) {
    const auto scrollbar = readingScrollbar();
    if (!scrollbar || !scrollbar->track.contains(point)) return false;
    stopReadingScroll();
    SetFocus(canvasWindow());
    const auto& thumb = scrollbar->thumb;
    readingGrab_ = point.y >= thumb.top && point.y < thumb.bottom ? point.y - thumb.top : thumb.height() / 2;
    SetCapture(canvasWindow());
    updateEdgeTargets();
    dragReadingScrollbar(point);
    return true;
}

bool App::dragReadingScrollbar(Point point) {
    if (!readingGrab_) return false;
    if (const auto scrollbar = readingScrollbar()) {
        const double range = scrollbar->track.height() - scrollbar->thumb.height();
        const double fraction = (point.y - *readingGrab_ - scrollbar->track.top) / range;
        const double limit = readingLimit();
        const double target = std::clamp(fraction * limit, 0.0, limit);
        if (panHeld() && std::abs(target - readingOffset()) < .001) return true;
        setReadingOffset(target);
        if (isPhotoshopReading()) panChanged();
        else viewportChanged();
    }
    return true;
}

bool App::releaseReadingScrollbar() {
    if (!std::exchange(readingGrab_, std::nullopt)) return false;
    if (GetCapture() == canvasWindow()) ReleaseCapture();
    updateEdgeTargets();
    if (panHeld()) {
        if (panPending_) syncNavigator();
        finishViewMotion();
    } else {
        scheduleDetail();
        invalidateCanvas();
    }
    return true;
}

} // namespace ippview::viewer
