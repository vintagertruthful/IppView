#include "app.h"
#include "linear_color.h"

namespace ippview::viewer {

constexpr UINT viewMotionIdleMs = 80;

const char* ippStillDetailLayerName(IppStillDetailLayer layer) {
    switch (layer) {
    case IppStillDetailLayer::Active: return "active";
    case IppStillDetailLayer::Gpu: return "gpu";
    case IppStillDetailLayer::Cpu: return "cpu";
    case IppStillDetailLayer::Native: return "native";
    case IppStillDetailLayer::Decode: return "decode";
    default: return "none";
    }
}

bool App::ippStillSourceCurrent() const {
    if (activeArchive_) return archiveUnchanged(*activeArchive_.archive);
    return previewFileUnchanged(current_, image_);
}

void App::invalidateIppStillSource() {
    clearDetail();
    clearIppStillDetailCache();
    image_.ippStillSource.reset();
    checkSourceRevision();
    invalidateCanvas();
}

void App::clearIppStillDetailCache() {
    ++ippStillDetailEpoch_;
    ippStillCpuDetails_.clear();
    ippStillCpuBytes_ = 0;
    ippStillDetailIntent_.reset();
    ippStillDetailStats_.layer = IppStillDetailLayer::None;
    ippStillInteractionLayer_ = IppStillDetailLayer::None;
}

void App::cacheIppStillCpuDetail(const RegionRequest& request, DetailRegion detail, PixelBuffer pixels) {
    const auto bytes = pixels.bgra.capacity() + (pixels.linear ?
        std::uint64_t{pixels.linear->rgba.capacity()} * sizeof(std::uint16_t) : 0);
    MEMORYSTATUSEX memory{sizeof(memory)};
    if (!GlobalMemoryStatusEx(&memory)) return;
    const auto available = std::min({memory.ullAvailPhys, memory.ullAvailPageFile, memory.ullAvailVirtual}) / 8;
    const auto budget = std::min<std::uint64_t>(ippStillCpuCacheBudget, available);
    if (!bytes || bytes > budget) return;
    const IppStillDetailKey key{request.ippStillEpoch, detail, request.embeddedIcc, request.advancedColor};
    std::erase_if(ippStillCpuDetails_, [&](const auto& entry) {
        const auto& old = entry.key;
        // A native crop can serve every contained native request at the same
        // sampling phase. Keep resampled crops separate for exact repeat zooms.
        if (old != key && !(detail.native() && old.detail.native() && detail.source.contains(old.detail.source) &&
            old.epoch == key.epoch && old.embeddedIcc == key.embeddedIcc && old.linear == key.linear)) return false;
        ippStillCpuBytes_ -= entry.bytes;
        return true;
    });
    while (!ippStillCpuDetails_.empty() && (ippStillCpuBytes_ > budget - bytes || ippStillCpuDetails_.size() >= 8)) {
        ippStillCpuBytes_ -= ippStillCpuDetails_.front().bytes;
        ippStillCpuDetails_.erase(ippStillCpuDetails_.begin());
    }
    try {
        ippStillCpuDetails_.push_back({key, request.generation, bytes, std::make_shared<PixelBuffer>(std::move(pixels))});
        ippStillCpuBytes_ += bytes;
        ippStillDetailStats_.cpuPeak = std::max(ippStillDetailStats_.cpuPeak, ippStillCpuBytes_);
    } catch (const std::bad_alloc&) {
        // The uploaded region remains available when retaining the CPU copy fails.
    }
}

bool App::reuseIppStillCpuDetail(DetailRegion requested, DetailRegion needed, bool moving) {
    const auto found = std::find_if(ippStillCpuDetails_.rbegin(), ippStillCpuDetails_.rend(), [&](const auto& entry) {
        const auto& key = entry.key;
        return key.epoch == ippStillDetailEpoch_ && key.embeddedIcc == prefs_.embeddedIcc &&
            key.linear == renderer_->hasLinearImage() &&
            (key.detail == requested || (key.detail.native() && key.detail.canServe(needed, moving)));
    });
    if (found == ippStillCpuDetails_.rend() || !ippStillSourceCurrent() ||
        !uploadDetail(*found->pixels, found->key.detail, found->generation)) return false;
    if (!ippStillSourceCurrent()) {
        ++ippStillDetailStats_.discardedAfterUpload;
        invalidateIppStillSource();
        return true;
    }
    const auto region = found->key.detail;
    std::rotate(std::prev(found.base()), found.base(), ippStillCpuDetails_.end());
    activateCachedDetail(region, IppStillDetailLayer::Cpu);
    return true;
}

void App::activateCachedDetail(DetailRegion region, IppStillDetailLayer layer) {
    cancelDetailRequest();
    activeDetail_ = region;
    detailBlendStart_ = {};
    detailPresented_ = false;
    if (image_.regionDecoder == RegionDecoder::IppStill) {
        ippStillDetailStatus_ = IppStillDetailStatus::Ready;
        ippStillDetailReusedSource_ = false;
        ippStillInteractionLayer_ = layer;
    }
    invalidateCanvas();
    invalidateBar();
}

bool App::uploadDetail(const PixelBuffer& pixels, DetailRegion detail, std::uint64_t generation) {
    const bool ippStill = image_.regionDecoder == RegionDecoder::IppStill;
    const bool readingPair = panHeld() && dragging_ && isPhotoshopReading() && !detail.native() &&
                             prefs_.cache == CacheMode::Memory && !limitedCpu_ && !pixels.linear;
    if (!renderer_->setDetail(pixels, detail, generation, ippStill ? ippStillGpuDetailBudget : 0,
                              !ippStill || prefs_.cache != CacheMode::Disabled, readingPair)) {
        if (!renderer_->hasDetail()) {
            activeDetail_.reset();
            detailPresented_ = false;
            invalidateCanvas();
        }
        return false;
    }
    if (ippStill) {
        ippStillUploadedEpoch_ = ippStillDetailEpoch_;
        ippStillDetailStats_.gpuPeak = std::max(ippStillDetailStats_.gpuPeak, renderer_->detailTextureBytes());
    }
    if (!smoke_.detailBgra.empty()) {
        smokeBgraRegion_.reset();
        FILE* file{};
        if (_wfopen_s(&file, smoke_.detailBgra.c_str(), L"wb") == 0) {
            const auto& bytes = pixels.bgra;
            const auto written = fwrite(bytes.data(), 1, bytes.size(), file);
            if (fclose(file) == 0 && written == bytes.size()) smokeBgraRegion_ = detail;
        }
    }
    return true;
}

void App::noteIppStillDetailIntent(DetailRegion needed, float scale, bool moving) {
    if (smoke_.report.empty()) return;
    if (moving) {
        ippStillDetailIntent_.reset();
        return;
    }
    const auto viewport = compareViewport(canvasSize(), compareActive() && compare_.split);
    const IppStillDetailIntent intent{needed, view_.bounds(viewport, imageSize()), scale,
                                     view_.turns, view_.flipX, view_.flipY};
    if (ippStillDetailIntent_ == intent) return;
    ippStillDetailIntent_ = intent;
    ++ippStillDetailStats_.interaction;
    ippStillDetailIntentAt_ = Clock::now();
    ippStillInteractionLayer_ = IppStillDetailLayer::None;
}

void App::presentIppStillDetail() {
    auto& stats = ippStillDetailStats_;
    if (ippStillUploadedEpoch_ != ippStillDetailEpoch_) {
        ++stats.staleSubmitted;
        clearDetail();
        invalidateCanvas();
        return;
    }
    if (!ippStillDetailIntent_ || stats.presentedInteraction == stats.interaction ||
        !activeDetail_ || !activeDetail_->canServe(ippStillDetailIntent_->needed, false)) return;
    stats.presentedInteraction = stats.interaction;
    using Ms = std::chrono::duration<double, std::milli>;
    const auto presentedAt = Clock::now();
    stats.interactionMs = Ms(presentedAt - ippStillDetailIntentAt_).count();
    stats.layer = ippStillInteractionLayer_ == IppStillDetailLayer::None ?
        IppStillDetailLayer::Active : ippStillInteractionLayer_;
    switch (stats.layer) {
    case IppStillDetailLayer::Active: ++stats.activeHits; break;
    case IppStillDetailLayer::Gpu: ++stats.gpuHits; break;
    case IppStillDetailLayer::Cpu: ++stats.cpuHits; break;
    case IppStillDetailLayer::Native: ++stats.nativeHits; break;
    case IppStillDetailLayer::Decode: ++stats.decodes; break;
    default: break;
    }
    if (smokeDetailEvents_) {
        const bool worker = stats.layer == IppStillDetailLayer::Decode || stats.layer == IppStillDetailLayer::Native;
        // A crop submitted during motion may predate the final view. Keep the
        // signed offset so the four intervals still add up to interactionMs.
        fprintf(smokeDetailEvents_, "%llu\t%llu\t%llu\t%s\t%.3f\t%.3f\t%u\t%u\t%u\t%u\t%.6f"
                                    "\t%.3f\t%.3f\t%.3f\t%.3f\n",
                static_cast<unsigned long long>(ippStillDetailEpoch_),
                static_cast<unsigned long long>(stats.interaction),
                static_cast<unsigned long long>(renderer_->detailGeneration()), ippStillDetailLayerName(stats.layer),
                stats.interactionMs, worker ? stats.workMs : 0., activeDetail_->source.x, activeDetail_->source.y,
                activeDetail_->source.width, activeDetail_->source.height, ippStillDetailIntent_->scale,
                worker ? Ms(stats.submittedAt - ippStillDetailIntentAt_).count() : 0.,
                worker ? Ms(stats.uploadStartedAt - stats.submittedAt).count() : 0.,
                worker ? Ms(stats.uploadedAt - stats.uploadStartedAt).count() : 0.,
                worker ? Ms(presentedAt - stats.uploadedAt).count() : 0.);
        fflush(smokeDetailEvents_);
    }
}

void App::cancelDetailRequest() {
    if (!pendingDetail_) return;
    KillTimer(window, detailTimer);
    if (pendingDetail_->submittedAt && image_.regionDecoder == RegionDecoder::IppStill) ++ippStillDetailStats_.cancelled;
    if (details_) details_->cancel();
    pendingDetail_.reset();
}

// Changing the source also invalidates pending writes and CPU cache keys.
// Suspending the same image for reading only needs clearDetail(true).
void App::clearSourceCaches() {
    archivePreview_.reset();
    pendingDiskPreview_.reset();
    diskPreviewHit_ = false;
    diskDetailHits_ = 0;
    cancelPngCache();
    clearDetail();
    image_.jpegScans.reset();
    clearIppStillDetailCache();
}

void App::clearDetail(bool retain) {
    cancelDetailRequest();
    lastDetailView_.reset();
    readingPixels_.reset();
    if (renderer_) {
        if (retain) renderer_->suspendDetail();
        else renderer_->clearDetail();
    }
    activeDetail_.reset();
    detailBlendStart_ = {};
    detailPresented_ = false;
    ippStillDetailIntent_.reset();
    ippStillDetailStatus_ = IppStillDetailStatus::None;
    ippStillDetailReusedSource_ = false;
    smokeSubmittedDetailGeneration_ = smokePresentedDetailGeneration_ = 0;
}

float App::previewDensity() const {
    if (renderer_->usingLinearImage()) {
        const auto size = renderer_->effectivePreviewPixelSize();
        return std::min(size.x / image_.width, size.y / image_.height);
    }
    return std::min(static_cast<float>(image_.preview.width) / image_.width,
                    static_cast<float>(image_.preview.height) / image_.height);
}

bool App::expensivePngDetail() const {
    constexpr std::uint64_t largeImageBytes = 64ull * 1024 * 1024;
    return limitedCpu_ && image_.regionDecoder == RegionDecoder::Png &&
           static_cast<std::uint64_t>(image_.width) * image_.height * 4 > largeImageBytes;
}

void App::beginViewMotion() {
    if (loading_ || image_.animationFrames >= 2 || panHeld()) return;
    const bool captured = dragging_ || readingGrab_;
    if (reading() && (!captured || seeking_ || !isPhotoshopReading())) return;
    if (captured) {
        KillTimer(window, viewMotionTimer);
    } else if (static_cast<std::uint64_t>(image_.width) * image_.height < 8 * MiB ||
               !SetTimer(window, viewMotionTimer, viewMotionIdleMs, nullptr)) return;
    detailBlendStart_ = {};
    viewMotionUntil_ = captured ? Clock::time_point::max() :
        Clock::now() + std::chrono::milliseconds(viewMotionIdleMs);
}

bool App::cancelViewMotion() {
    panPending_ = false;
    wheelZoom_.reset();
    if (!viewInMotion()) return false;
    if (panHeld() && isPhotoshopReading()) renderer_->releaseReadingPair();
    KillTimer(window, viewMotionTimer);
    viewMotionUntil_ = {};
    lastDetailView_.reset();
    return true;
}

void App::finishViewMotion() {
    if (!cancelViewMotion()) return;
    if (!liveResize_) scheduleDetail();
    invalidateCanvas();
}

void App::scheduleDetail(UINT delay, bool allowLarge) {
    if (inWebtoon()) return;
    if (!hasImage() || image_.regionDecoder == RegionDecoder::None) {
        clearDetail(true);
        return;
    }
    const auto viewport = compareViewport(canvasSize(), compareActive() && compare_.split);
    const float scale = view_.scale(viewport, imageSize());
    const float density = previewDensity();
    // At screen density the preview already supplies every visible pixel.
    // Don't decompress overlapping guard bands just to anticipate a future zoom.
    if (dragging_ && !reading() && view_.mode == ZoomMode::Manual &&
        image_.regionDecoder != RegionDecoder::Svg && scale <= density && density < 1) {
        cancelDetailRequest();
        return;
    }
    const bool approachingPreviewLimit = view_.mode == ZoomMode::Manual && scale * (1.0f + prefs_.wheelZoomPercent / 100.0f) >= density;
    const bool svg = image_.regionDecoder == RegionDecoder::Svg;
    const bool photoshop = image_.regionDecoder == RegionDecoder::Photoshop;
    const bool photoshopReading = photoshop && reading();
    const bool ippStill = image_.regionDecoder == RegionDecoder::IppStill;
    if (svg ? scale <= density * 1.02f :
        (density >= 1 || (scale < 1 && scale <= density * (photoshop ? 1.0f : 1.12f) && !approachingPreviewLimit))) {
        clearDetail(ippStill && prefs_.cache != CacheMode::Disabled);
        return;
    }
    const auto visible = visibleSource(viewport);
    if (!visible.width || !visible.height) {
        cancelDetailRequest();
        lastDetailView_.reset();
        return;
    }
    const bool png = image_.regionDecoder == RegionDecoder::Png;
    const bool cachedView = png && image_.hasCachedPngRegion(visible);
    // Prepare the final downsampling grid during the wheel animation. At
    // 1:1 and above keep the native crop origin stable across zoom steps.
    const bool zoomTarget = scale < 1 && view_.mode == ZoomMode::Manual && !liveResize_ &&
        (cachedView || image_.regionDecoder == RegionDecoder::Jpeg);
    const bool moving = dragging_ || readingGrab_ || readingTarget_ || (viewInMotion() && !zoomTarget);
    // A wheel notch can move a full line without an animation or drag event.
    const auto previous = std::exchange(lastDetailView_, moving || photoshopReading ? std::optional{visible} : std::nullopt);
    // Once settled, the available PNG rows must not change the sampling grid.
    const auto idlePadding = png && scale < 1 ? 0u : 96u;
    const auto padding = moving ? static_cast<unsigned>(std::clamp(128.f / scale, 96.f, 512.f)) : idlePadding;
    const auto headroom = png && prefs_.cache == CacheMode::Memory && (!moving || cachedView) ? 1.18 : detailHeadroom;
    auto requested = svg ? planViewportDetail(visible, scale, allowLarge && !moving) :
        planDetail(visible, image_.width, image_.height, scale, padding, headroom, moving);
    // With a retained SDR source, one native crop is cheaper than repeatedly
    // resampling overlapping rectangles as the wheel or pointer moves.
    const bool nativePan = ippStill && image_.ippStillSource && prefs_.cache != CacheMode::Disabled &&
        view_.mode == ZoomMode::Manual && scale >= .6f && scale < 1 && !reading() &&
        !renderer_->usesWarp() && !renderer_->hasLinearImage();
    if (nativePan) {
        if (const auto crop = nativePanDetail(visible, image_.width, image_.height)) requested = *crop;
    }
    bool scaledPan = false;
    if (ippStill && prefs_.cache == CacheMode::Memory && view_.mode == ZoomMode::Manual &&
        scale < .6f && !reading() && !requested.native() &&
        // Only motion changes the padding relative to the settled IppStill plan.
        (!moving || !planDetail(visible, image_.width, image_.height, scale).native())) {
        if (const auto crop = scaledPanDetail(visible, image_.width, image_.height, scale,
                                              prefs_.wheelZoomPercent, dragging_ && previous ? &*previous : nullptr)) {
            requested = *crop;
            scaledPan = true;
        }
    }
    // A Photoshop reading band already includes directional padding. Applying
    // both pan policies would evict the overlapping rows on every reversal.
    const bool reservePan = panHeld() && !photoshopReading;
    if (reservePan && previous && !svg && !scaledPan && requested.source.contains(visible)) {
        auto ahead = requested;
        if (!ippStill) {
            alignPanExtent(visible.width, ahead.source.width, ahead.width);
            alignPanExtent(visible.height, ahead.source.height, ahead.height);
        }
        ahead.source = panAhead(ahead.source, visible, *previous, image_.width, image_.height);
        if (!cachedView || image_.hasCachedPngRegion(ahead.source)) requested = ahead;
    }
    // A settled 4K viewport can need more than the normal 16 MiB even below
    // 100%. Drop the pan margins before spending the larger texture budget.
    const bool needNative = scale >= 1 && fitsDetail(visible.width, visible.height, nativeRegionByteLimit / 4);
    const bool bodyDrag = photoshopReading && panHeld() && dragging_ && !seeking_;
    if (photoshopReading)
        requested = readingBand(requested, visible, image_.width, image_.height, previous, scale, limitedCpu_, bodyDrag);
    if (!svg && (!moving || photoshopReading) && allowLarge && !requested.native() &&
        (needNative || (photoshop && requested.density() < scale))) {
        const auto candidate = planViewportDetail(visible, std::min(scale, 1.0f), true);
        MEMORYSTATUSEX memory{sizeof(memory)};
        if (candidate.density() > requested.density() && GlobalMemoryStatusEx(&memory) &&
            candidate.bytes() * 4 <= memory.ullAvailPhys && candidate.bytes() * 4 <= memory.ullAvailPageFile &&
            candidate.bytes() * 4 <= memory.ullAvailVirtual)
            requested = candidate;
    }
    if (cachedView && requested.bytes() <= regionByteLimit && !image_.hasCachedPngRegion(requested.source))
        requested = planDetail(visible, image_.width, image_.height, scale, 0, headroom, moving);
    if (!requested.native() && requested.density() <= density) {
        if (moving) cancelDetailRequest();
        else clearDetail(true);
        return;
    }
    const DetailPlanFlags flags{
        .svg = svg, .scaledPan = scaledPan, .moving = moving,
        .nativePan = nativePan, .ippStill = ippStill, .dragging = dragging_,
    };
    const auto needed = photoshopReading ? readingNeed(requested, visible, previous, bodyDrag) :
        neededDetail(requested, visible, previous, scale, flags);
    // Keep the source columns fixed when only the leading rows are missing.
    // Moving both edges on a diagonal would throw away the entire overlap.
    if (bodyDrag && requested.native() && activeDetail_ && activeDetail_->native()) {
        const auto old = activeDetail_->source;
        auto aligned = requested.source;
        // Fractional zoom can shift the rounded stride by one four-pixel step.
        // Reuse the old extent within the same texture budget, including at the bottom edge.
        if (std::max(old.width, aligned.width) - std::min(old.width, aligned.width) <= 4 &&
            fitsDetail(old.width, old.height)) {
            aligned = old;
            aligned.y = std::min(requested.source.y, image_.height - old.height);
        } else if (old.width < aligned.width) {
            const auto margin = (aligned.width - old.width) / 2;
            aligned.x = std::min(old.x - std::min(old.x, margin), image_.width - aligned.width);
        }
        if (aligned.contains(needed.source)) requested = {aligned, aligned.width, aligned.height};
    }
    if (ippStill) {
        if (!moving && !ippStillSourceCurrent()) {
            invalidateIppStillSource();
            return;
        }
        noteIppStillDetailIntent(needed, scale, moving);
    }
    if (activeDetail_ && (*activeDetail_ == requested || activeDetail_->canServe(needed, moving || photoshopReading))) {
        // Reversing direction can briefly bring the old crop back into view.
        // Finish a wider in-flight crop if it still covers the next frame.
        if (pendingDetail_ && pendingDetail_->submittedAt && pendingDetail_->region.canServe(needed, true) &&
            (photoshopReading || (panHeld() && pendingDetail_->region.source.contains(activeDetail_->source)))) {
            pendingDetail_->refreshAfterCompletion = false;
            return;
        }
        cancelDetailRequest();
        return;
    }
    if (const auto cached = renderer_->reuseDetail(needed, moving || photoshopReading)) {
        activateCachedDetail(*cached, IppStillDetailLayer::Gpu);
        return;
    }
    if (ippStill && reuseIppStillCpuDetail(requested, needed, moving)) return;
    if (reservePan && !svg && !renderer_->hasLinearImage() &&
        (!ippStill || (requested.native() && image_.ippStillSource))) {
        const auto reserve = panReserve(requested, visible, image_.width, image_.height,
                                        activeDetail_ ? &*activeDetail_ : nullptr, needed.source);
        if (!png || image_.hasCachedPngRegion(reserve.source)) requested = reserve;
    }
    queueDetail(requested, needed, visible, flags, cachedView, delay);
}

void App::queueDetail(DetailRegion requested, DetailRegion needed, ImageRegion visible,
                      DetailPlanFlags flags, bool cachedRows, UINT delay) {
    const bool photoshopReading = reading() && image_.regionDecoder == RegionDecoder::Photoshop;
    // Without a reusable source every progressive crop needs all scans.
    // Only those decodes need to wait for the end of a gesture.
    const bool deferProgressive = deferProgressiveDetail();
    if (pendingDetail_) {
        const auto action = pendingDetail_->action(needed, visible, flags.moving || photoshopReading, delay);
        // Changing the crop must not restart a whole-image decode.
        // Navigation and source replacement still cancel it via clearDetail().
        if ((image_.nativeRows || (useProgressiveScans() && !image_.jpegScans)) &&
            (action == PendingAction::Cancel || action == PendingAction::RefreshAfterCompletion)) {
            pendingDetail_->refreshAfterCompletion = true;
            return;
        }
        switch (action) {
        case PendingAction::Keep:
        case PendingAction::Submit:
            if (deferProgressive && !pendingDetail_->submittedAt) break;
            pendingDetail_->refreshAfterCompletion = false;
            if (action == PendingAction::Submit) requestDetail();
            return;
        case PendingAction::RefreshAfterCompletion:
            // Only PNG rows and retained planes can feed a different settled crop.
            if (!flags.moving && !photoshopReading && !flags.ippStill &&
                (image_.regionDecoder != RegionDecoder::Png || prefs_.cache != CacheMode::Memory)) {
                cancelDetailRequest();
                break;
            }
            pendingDetail_->refreshAfterCompletion = true;
            return;
        case PendingAction::Cancel: cancelDetailRequest(); break;
        case PendingAction::Update: break;
        }
    }
    const bool waiting = pendingDetail_.has_value();
    if (waiting) {
        pendingDetail_->region = requested;
    } else {
        pendingDetail_ = PendingDetail{requested, Clock::now(), std::nullopt};
        invalidateBar();
    }
    if (deferProgressive && SetTimer(window, detailTimer, viewMotionIdleMs, nullptr)) return;
    const DetailTiming timing{
        .flags = flags, .reading = reading(), .retainedNative = image_.ippStillSource && requested.native(),
        .cachedRows = cachedRows, .expensivePng = expensivePngDetail(),
    };
    const auto elapsed = [this] { return Clock::now() - pendingDetail_->queuedAt; };
    const auto arm = [this](unsigned ms) { return SetTimer(window, detailTimer, ms, nullptr) != 0; };
    // Start native rows immediately. Resampling still coalesces fast changes
    // before committing to a more expensive, phase-dependent output grid.
    const bool immediatePan = panHeld() && requested.native() &&
        (cachedRows || image_.regionDecoder == RegionDecoder::Jpeg);
    const bool readyBand = photoshopReading && requested.native() && requested.source.height > visible.height &&
        (!flags.moving || (activeDetail_ && activeDetail_->source.contains(visible)) ||
         (panHeld() && flags.dragging && requested.source.width > visible.width));
    const bool scaledBand = photoshopReading && panHeld() && flags.dragging && !requested.native() &&
                            requested.source.height >= visible.height + visible.height / 5;
    if (image_.nativeRows || immediatePan || readyBand || scaledBand ||
        !deferDetail(timing.delay(delay, waiting, elapsed), arm)) requestDetail();
}

void App::requestDetail() {
    KillTimer(window, detailTimer);
    if (!pendingDetail_ || pendingDetail_->submittedAt) return;
    const bool ippStill = image_.regionDecoder == RegionDecoder::IppStill;
    if (renderer_->usingLinearImage() && !supportsLinearDetail(image_)) {
        pendingDetail_.reset();
        return;
    }
    if (!details_) details_ = std::make_unique<DetailWorker>(window, detailReady, readImageRegion);
    const auto& detail = pendingDetail_->region;
    // The displayed texture still serves as the preview while the large crop loads.
    if (detail.bytes() > regionByteLimit && image_.regionDecoder != RegionDecoder::Svg) {
        previewCache_.displayed.reset();
        cancelPreload();
        previewCache_.clearEntries();
    }
    pendingDetail_->submittedAt = Clock::now();
    if (ippStill) {
        ++ippStillDetailStats_.submitted;
        ippStillDetailStats_.pendingPeak = 1;
    }
    auto request = regionRequest(detail.source);
    request.outputWidth = detail.width;
    request.outputHeight = detail.height;
    request.retainPngRows = detail.bytes() <= regionByteLimit && prefs_.cache == CacheMode::Memory &&
                            image_.regionDecoder == RegionDecoder::Png;
    if (useProgressiveScans()) {
        request.retainJpegScans = true;
        request.jpegScans = image_.jpegScans;
    }
    // A temporary SDR comparison must not replace the HDR crop with an SDR-only cache entry.
    const bool hdrDetail = hdrRequested_ && canOutputHdr() && supportsLinearDetail(image_);
    request.advancedColor = (ippStill || hdrDetail) ? renderer_->hasLinearImage() : renderer_->usingLinearImage();
    if (!activeArchive_ && prefs_.cache == CacheMode::Disk) request.diskOptions = configuredDiskCache();
    if (smoke_.hold && reading()) ++smokeReadingRequests_;
    if (smoke_.hold && request.decoder == RegionDecoder::Jpeg) ++smokeJpegDetailRequests_;
    if (reading() && request.decoder == RegionDecoder::Photoshop && prefs_.cache == CacheMode::Memory &&
        detail.native() && !request.advancedColor && readingPixels_) {
        request.previousRegion = readingBand_;
        request.previousPixels = readingPixels_;
    }
    request.ippStillEpoch = ippStillDetailEpoch_;
    if (ippStill && request.ippStillSource && detail.native() && !request.advancedColor && !image_.alpha &&
        !image_.hasEmbeddedIcc && !ippStillCpuDetails_.empty()) {
        const auto& last = ippStillCpuDetails_.back();
        if (last.key.epoch == request.ippStillEpoch && last.key.embeddedIcc == request.embeddedIcc &&
            !last.key.linear && last.key.detail.native()) {
            request.previousRegion = last.key.detail.source;
            request.previousPixels = last.pixels;
        }
    }
    if (prefs_.cache != CacheMode::Disabled) request.ippStillRebuildBytes = image_.ippStillRebuildBytes;
    details_->submit(std::move(request));
}

// Vision and display crops share source identity and color interpretation.
// Only the display worker requests a resampled output or populates caches.
RegionRequest App::regionRequest(ImageRegion area) const {
    return {
        .path = current_,
        .page = page_,
        .width = image_.width,
        .height = image_.height,
        .fileBytes = image_.fileBytes,
        .region = area,
        .modified = image_.modified,
        .decoder = image_.regionDecoder,
        .exifOrientation = image_.exifOrientation,
        .colorManaged = image_.colorManaged && !image_.decodedColor,
        .pngRows = image_.pngCacheFor(area),
        .embeddedIcc = prefs_.embeddedIcc,
        .mapJpegCmyk = image_.regionDecoder == RegionDecoder::Jpeg && image_.decodedColor,
        .memorySource = clipboardSource_,
        .archiveData = image_.archiveData,
        .archiveTemp = image_.archiveTemp,
        .nativeRows = image_.nativeRows,
        .svgDocument = image_.svgDocument,
        .ippStillSource = image_.ippStillSource,
        .ippStillRevision = image_.ippStillRevision,
        .ippStillSingleFrame = image_.ippStillSingleFrame(),
        .heifGainMap = image_.heifGainMap,
        .photoshopSource = image_.photoshopSource,
        .photoshopWhiteMatte = image_.photoshopInfo.whiteMatte != 0,
    };
}

DiskCacheOptions App::configuredDiskCache() const {
    return diskCacheOptions(prefs_.diskCacheFolder, configPath_, prefs_.diskCacheCapacityMiB);
}

void App::submitDiskWrite(DiskCacheWrite write, bool region) {
    auto& worker = region ? diskRegionWriter_ : diskPreviewWriter_;
    try {
        if (!worker) worker = std::make_unique<DiskCacheWorker>(window, region ? diskRegionWritten : diskPreviewWritten,
                                                               writeDiskCache);
        worker->submit(std::move(write));
    } catch (const std::exception&) {
        // Decoded pixels have already been accepted by the renderer.
    }
}

void App::cancelPngCache() {
    if (pngCache_) pngCache_->cancel();
    pngCacheStarted_ = false;
    pngCacheAttempts_ = pngDiskDetailMisses_ = 0;
}

void App::schedulePngCache() {
    // Allow one retry, after another five slow misses. A full disk must not
    // cause an expensive whole-file request on every pan.
    if (activeArchive_ || prefs_.cache != CacheMode::Disk || pngCacheStarted_ || !presentedMs_ ||
        pngDiskDetailMisses_ < 5 || pngCacheAttempts_ >= 2 || image_.regionDecoder != RegionDecoder::Png) return;
    const auto options = configuredDiskCache();
    if (!wantsPngDiskCache(image_.width, image_.height, options)) return;
    ++pngCacheAttempts_;
    pngDiskDetailMisses_ = 0;
    const bool transposed = image_.exifOrientation >= 5;
    try {
        if (!pngCache_) pngCache_ = std::make_unique<PngCacheWorker>(window, pngCacheReady, buildPngDiskCache);
        pngCache_->submit({
            .path = current_,
            .width = transposed ? image_.height : image_.width,
            .height = transposed ? image_.width : image_.height,
            .fileBytes = image_.fileBytes,
            .modified = image_.modified,
            .colorManaged = image_.colorManaged && !image_.decodedColor,
            .source = image_.pngRows,
            .mapPngColor = prefs_.embeddedIcc,
            .diskOptions = options,
        });
        pngCacheStarted_ = true;
    } catch (const std::exception&) {
        // Current preview and direct region reads remain available.
    }
}

void App::applyPngCache() {
    if (!pngCache_) return;
    auto completed = pngCache_->take();
    if (!completed) return;
    const auto& request = completed->first;
    if (!completed->second || activeArchive_ || prefs_.cache != CacheMode::Disk ||
        request.diskOptions != configuredDiskCache() || request.path != current_ ||
        request.fileBytes != image_.fileBytes || request.modified != image_.modified ||
        request.mapPngColor != prefs_.embeddedIcc || image_.regionDecoder != RegionDecoder::Png) {
        pngCacheStarted_ = false;
        pngDiskDetailMisses_ = 0;
        return;
    }
    image_.pngRows = std::move(completed->second);
    if (pendingDetail_ && !pendingDetail_->submittedAt) requestDetail();
}

void App::applyDetail() {
    if (!details_) return;
    auto completed = details_->take();
    if (!completed) return;
    const auto& request = completed->first;
    const DetailRegion detail{request.region, request.outputWidth, request.outputHeight};
    const bool ippStill = request.decoder == RegionDecoder::IppStill;
    if (ippStill) ++ippStillDetailStats_.completed;
    if (!pendingDetail_ || !pendingDetail_->submittedAt || pendingDetail_->region != detail) {
        if (ippStill) ++ippStillDetailStats_.staleDiscarded;
        return;
    }
    const auto submittedAt = *pendingDetail_->submittedAt;
    const bool refresh = pendingDetail_->refreshAfterCompletion;
    pendingDetail_.reset();
    const auto sameIppStillRequest = [&] {
        // Re-read after upload as well. A device callback can change the current view.
        return DetailIdentity{current_, page_, ippStillDetailEpoch_, details_->generation(),
                              prefs_.embeddedIcc, renderer_->hasLinearImage()}.matches(request);
    };
    if (ippStill && !sameIppStillRequest()) {
        ++ippStillDetailStats_.staleDiscarded;
        invalidateBar();
        return;
    }
    if (ippStill && !ippStillSourceCurrent()) {
        ++ippStillDetailStats_.staleDiscarded;
        invalidateIppStillSource();
        return;
    }
    if (ippStill) ippStillDetailStats_.workMs = completed->second.decodeMs;
    ippStillDetailStatus_ = completed->second.ippStillStatus;
    ippStillDetailReusedSource_ = completed->second.ippStillReusedSource;
    const auto retry = [&] {
        switch (detailRetry(detail.bytes(), refresh)) {
        case DetailRetry::Smaller:
            completed.reset(); // Release the large allocation before retrying.
            scheduleDetail(0, false);
            break;
        case DetailRetry::Refresh: scheduleDetail(); break;
        case DetailRetry::None: break;
        }
        invalidateBar();
    };
    if (completed->second.pixels.bgra.empty()) return retry();
    if (request.retainJpegScans && !completed->second.diskHit && prefs_.cache != CacheMode::Disabled) {
        // A newer viewport can reuse the finished coefficient pass even
        // when the original crop itself must be discarded below.
        image_.jpegScans = std::move(completed->second.jpegScans);
        image_.jpegScansUnavailable = !image_.jpegScans;
    }
    if (completed->second.pngRows && prefs_.cache == CacheMode::Memory)
        image_.pngViewportRows = std::move(completed->second.pngRows);
    const bool cacheStill = ippStill && prefs_.cache != CacheMode::Disabled && (activeArchive_ || image_.ippStillRevision);
    if (cacheStill && completed->second.ippStillSource)
        image_.ippStillSource = std::move(completed->second.ippStillSource);
    if (refresh && (request.nativeRows || !lastDetailView_ || !detail.source.contains(*lastDetailView_))) {
        // Retain reusable rows/planes without uploading or caching an obsolete bitmap.
        if (ippStill) ++ippStillDetailStats_.staleDiscarded;
        completed.reset();
        scheduleDetail();
        invalidateBar();
        return;
    }
    const auto now = Clock::now();
    const bool photoshopReading = reading() && request.decoder == RegionDecoder::Photoshop;
    if (smoke_.hold && reading()) smokeReadingDecodeMs_ += completed->second.decodeMs;
    const bool soften = !photoshopReading && !activeDetail_ && !lastDetailView_ && !prefs_.pixels &&
        view_.mode != ZoomMode::Actual && view_.mode != ZoomMode::Manual &&
        !renderer_->usesWarp() && now - submittedAt >= std::chrono::milliseconds(95);
    if (!uploadDetail(completed->second.pixels, detail, request.generation)) return retry();
    if (ippStill) {
        if (smokeDetailEvents_) {
            ippStillDetailStats_.submittedAt = submittedAt;
            ippStillDetailStats_.uploadStartedAt = now;
            ippStillDetailStats_.uploadedAt = Clock::now();
        }
        if (!sameIppStillRequest() || !ippStillSourceCurrent()) {
            ++ippStillDetailStats_.discardedAfterUpload;
            invalidateIppStillSource();
            return;
        }
        ippStillInteractionLayer_ = completed->second.ippStillReusedSource ?
            IppStillDetailLayer::Native : IppStillDetailLayer::Decode;
        // Resampled motion crops rarely match the settled sampling grid.
        if (cacheStill && (detail.native() || !lastDetailView_))
            cacheIppStillCpuDetail(request, detail, std::move(completed->second.pixels));
    }
    if (!smoke_.report.empty()) smokeSubmittedDetailGeneration_ = request.generation;
    if (photoshopReading && prefs_.cache == CacheMode::Memory && !request.advancedColor &&
        detail.native() && detail.bytes() <= regionByteLimit &&
        !completed->second.pixels.linear) {
        readingBand_ = detail.source;
        readingPixels_ = std::make_shared<PixelBuffer>(std::move(completed->second.pixels));
    } else readingPixels_.reset();
    if (completed->second.diskHit) ++diskDetailHits_;
    if (prefs_.cache == CacheMode::Disk && request.diskOptions == configuredDiskCache() && !completed->second.diskHit) {
        const bool worthStoring = completed->second.decodeMs >= 8 ||
            (detail.native() && detail.bytes() >= 2 * MiB && !request.pngRows);
        if (completed->second.diskKey && worthStoring) {
            auto pixels = std::make_shared<PixelBuffer>(std::move(completed->second.pixels));
            submitDiskWrite({request.diskOptions, std::move(completed->second.diskKey), std::move(pixels)}, true);
        }
        if (request.decoder == RegionDecoder::Png && completed->second.decodeMs >= 40) {
            ++pngDiskDetailMisses_;
            schedulePngCache();
        }
    }
    detailPresented_ = false;
    activeDetail_ = detail;
    detailBlendStart_ = soften && SetTimer(window, animationTimer, 15, nullptr) ? now : Clock::time_point{};
    if (!panPending_) invalidateCanvas();
    invalidateBar();
    if (refresh) scheduleDetail();
}

} // namespace ippview::viewer
