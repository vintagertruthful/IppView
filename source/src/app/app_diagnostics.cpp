#include "app.h"
#include "windows_compat.h"
#include <psapi.h>
#include <share.h>

namespace ippview::viewer {

void App::startSmoke(SmokeOptions options, const Paths& paths) {
    smoke_ = std::move(options);
    if (smoke_.hold) {
        auto events = smoke_.report;
        events += L".events.tsv";
        if (_wfopen_s(&smokeDetailEvents_, events.c_str(), L"wb") == 0)
            fputs("sourceEpoch\tinteraction\ttextureGeneration\tlayer\tinteractionMs\tworkMs\t"
                  "x\ty\twidth\theight\tscale\tsubmitOffsetMs\tsubmitToUploadMs\tuploadMs\tuploadToPresentMs\n",
                  smokeDetailEvents_);
    }
    smokeDeadline_ = Clock::now() + std::chrono::seconds(20);
    renderer_->enableDiagnostics();
    if (smoke_.fourK) sizeSmokeCanvas();
    for (const auto& path : paths) open(path);
    SetTimer(window, smokeTimer, 30, nullptr);
}

void App::sizeSmokeCanvas() {
    RECT frame{};
    GetWindowRect(window, &frame);
    const auto size = canvasSize();
    smokeFrameSize_ = {frame.right - frame.left + 3840 - static_cast<int>(size.x),
                       frame.bottom - frame.top + 2160 - static_cast<int>(size.y)};
    SetWindowPos(window, nullptr, 0, 0, smokeFrameSize_.cx, smokeFrameSize_.cy,
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

void App::checkSmoke() {
    if (smoke_.report.empty()) return;
    if (Clock::now() < smokeDeadline_) {
        const bool waiting = (smoke_.waitForDrop && current_.empty()) || archiveScanning_ ||
            loading_ || (hasImage() && presentedMs_ == 0);
        if (!smoke_.hold && waiting) return;
        if (!waiting && smoke_.detail && presentedMs_ > 0 && !smokeDetailRequested_) {
            smokeDetailRequested_ = true;
            smokeDetailStart_ = Clock::now();
            command(Actual);
        }
        if (!smoke_.hold && smoke_.detail && (pendingDetail_ || (activeDetail_ && !detailPresented_))) return;
    }
    if (!smoke_.hold) KillTimer(window, smokeTimer);
    const bool success = ((!smoke_.waitForDrop && current_.empty()) || (hasImage() && presentedMs_ > 0)) &&
        (!smoke_.detail || detailPresented_);
    smokeExit = success ? 0 : 1;
    // A live report can be polled by a reader while the next frame is published.
    if (FILE* report = _wfsopen(smoke_.report.c_str(), L"wb", _SH_DENYWR)) {
        const auto reportWorker = [report](const char* name, const auto& worker) {
            if (!worker) return;
            const auto status = worker->status();
            fprintf(report, "%sExceptions=%llu\n%sAllocationFailures=%llu\n%sNotificationFailures=%llu\n",
                    name, status.exceptions, name, status.allocationFailures, name, status.notificationFailures);
        };
        reportWorker("previewWorker", images_);
        reportWorker("quickWorker", quickImages_);
        reportWorker("detailWorker", details_);
        const auto& memory = renderer_->memory();
        const auto detail = activeDetail_.value_or(DetailRegion{});
        const auto viewport = canvasSize();
        const auto view = visibleSource(viewport);
        PROCESS_MEMORY_COUNTERS_EX usage{sizeof(PROCESS_MEMORY_COUNTERS_EX)};
        GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&usage), sizeof(usage));
        const auto frame = view_.bounds(viewport, imageSize());
        POINT canvasOrigin{};
        MapWindowPoints(canvas, window, &canvasOrigin, 1);
        const auto source = current_.u8string();
        if (smoke_.hold) {
            if (settings_) settings_->writeDiagnostics(report);
            fprintf(report, "progressiveJpeg=%d\njpegDetailRequests=%llu\n", image_.progressiveJpeg,
                    static_cast<unsigned long long>(smokeJpegDetailRequests_));
            fprintf(report, "jpegScansRetained=%d\njpegScansOnDisk=%d\n", bool(image_.jpegScans),
                    image_.jpegScans && image_.jpegScans->scratch);
            fprintf(report, "readingFrames=%u\nreadingCovered=%u\nreadingRequests=%u\nreadingDecodeMs=%.2f\n",
                    smokeReadingFrames_, smokeReadingCovered_, smokeReadingRequests_, smokeReadingDecodeMs_);
            fprintf(report, "collectionIndex=%zu\ncollectionCount=%zu\nthumbnailIndex=%zu\nanimationIndex=%u\n",
                    index_, collectionSize(), thumbnailStrip_->selected(), animationIndex_);
            if (activeArchive_) {
                auto member = fs::path(activeArchive_.item().name).u8string();
                for (auto& ch : member)
                    if (ch == u8'\n' || ch == u8'\r') ch = u8'_';
                fprintf(report, "archiveMember=%s\n", reinterpret_cast<const char*>(member.c_str()));
            }
            if (reading()) fprintf(report, "readingCanvasWidth=%.6f\n", canvasSize().x);
            if (inWebtoon()) {
                const auto p = webtoon_->progress();
                fprintf(report, "webtoonTotal=%llu\nwebtoonInspected=%llu\nwebtoonVerified=%llu\n"
                        "webtoonDecoded=%llu\nwebtoonReused=%llu\nwebtoonLimited=%llu\nwebtoonDamaged=%llu\n"
                        "webtoonHeaderMs=%llu\nwebtoonVerifyMs=%llu\nwebtoonStatus=%u\n",
                        p.total, p.inspected, p.verified, p.decoded, p.reused, p.limited, p.damaged,
                        p.headerMs, p.verifyMs, static_cast<unsigned>(p.status));
                fprintf(report, "webtoonTileRequests=%llu\nwebtoonTileReuses=%llu\nwebtoonTileEvictions=%llu\n"
                        "webtoonTileMissFrames=%llu\nwebtoonTilePeakBytes=%llu\n",
                        p.tileRequests, p.tileReuses, p.tileEvictions, p.tileMissFrames, p.tilePeakBytes);
            } else if (reading() && hasImage()) {
                fprintf(report, "longReadingOffset=%.6f\nlongReadingScale=%.6f\nlongReadingPanX=%.6f\n",
                        readingOffset(), view_.scale(canvasSize(), imageSize()), view_.pan.x);
            }
            if (inWebtoon() && webtoon_->ready()) {
                fprintf(report, "readingPageWidth=%.6f\n", webtoon_->width());
                if (const auto position = webtoon_->position(webtoon_->selected()))
                    fprintf(report, "readingCenterX=%.6f\n", position->x);
                fprintf(report, "readingIndex=%zu\nreadingCount=%zu\nreadingOffset=%.6f\n",
                        webtoon_->selected(), webtoon_->size(), webtoon_->offset());
                const auto ready = std::ranges::count_if(webtoonDraw_, [](const auto& tile) { return tile.bitmap != nullptr; });
                fprintf(report, "readingDrawn=%zu\nreadingVisible=%zu\n", static_cast<size_t>(ready), webtoonDraw_.size());
                if (!webtoonDraw_.empty() && webtoonDraw_.front().bitmap)
                    fprintf(report, "readingTileWidth=%u\n", webtoonDraw_.front().bitmap->GetPixelSize().width);
                const auto native = std::ranges::count_if(webtoonDraw_, [](const auto& tile) {
                    if (!tile.bitmap) return false;
                    const auto pixels = tile.bitmap->GetPixelSize();
                    return pixels.width == tile.destination.width() && pixels.height == tile.destination.height();
                });
                fprintf(report, "readingNativeTiles=%zu\n", static_cast<size_t>(native));
                if (const auto page = webtoon_->visionPage()) {
                    fprintf(report, "readingPageTop=%.6f\nreadingPageHeight=%.6f\n",
                            page->destination.top, page->destination.height());
                    if (page->archive) fprintf(report, "readingMemberPosition=%lld\n", page->archive.item().position);
                }
            }
        }
        const char* ippStillStatus = ippStillDetailStatus_ == IppStillDetailStatus::Ready ? "ready" :
            ippStillDetailStatus_ == IppStillDetailStatus::Budget ? "budget" :
            ippStillDetailStatus_ == IppStillDetailStatus::Unavailable ? "unavailable" : "none";
        fprintf(report, "sourceFile=%s\npage=%u\nforcedWin10Compat=%d\nwindowDpi=%u\n"
                        "canvasX=%ld\ncanvasY=%ld\nvisibleSourceX=%u\nvisibleSourceY=%u\n"
                        "sourceFrameLeft=%.6f\nsourceFrameTop=%.6f\nsourceFrameRight=%.6f\nsourceFrameBottom=%.6f\n"
                        "zoomScale=%.8f\nviewTurns=%d\nviewMirrorX=%d\nviewMirrorY=%d\n"
                        "detailPending=%d\ndetailCurrentGeneration=%llu\ndetailSubmittedGeneration=%llu\n"
                        "detailPresentedGeneration=%llu\ndetailBgraAvailable=%d\n"
                        "ippStillDetailStatus=%s\nippStillDetailReusedSource=%d\n",
                reinterpret_cast<const char*>(source.c_str()), page_, windows10BaselineForced(), windowDpi(window),
                canvasOrigin.x, canvasOrigin.y, view.x, view.y, frame.left, frame.top, frame.right, frame.bottom,
                view_.scale(viewport, imageSize()), view_.turns, view_.flipX, view_.flipY, pendingDetail_.has_value(),
                static_cast<unsigned long long>(details_ ? details_->generation() : 0),
                static_cast<unsigned long long>(smokeSubmittedDetailGeneration_),
                static_cast<unsigned long long>(smokePresentedDetailGeneration_),
                smokeBgraRegion_.has_value() && smokeBgraRegion_ == activeDetail_,
                ippStillStatus, ippStillDetailReusedSource_);
        const auto& still = ippStillDetailStats_;
        const auto discarded = still.staleDiscarded + (details_ ? details_->discardedResults() : 0);
        fprintf(report, "loading=%d\nembeddedIccEnabled=%d\nippStillSourceEpoch=%llu\n"
                        "ippStillDetailLayer=%s\nippStillDetailInteraction=%llu\n"
                        "ippStillDetailPresentedInteraction=%llu\nippStillDetailInteractionMs=%.3f\n"
                        "ippStillDetailWorkMs=%.3f\nippStillDetailWorkSubmitted=%llu\n"
                        "ippStillDetailWorkCancelled=%llu\nippStillDetailWorkCompleted=%llu\n"
                        "ippStillDetailStaleDiscarded=%llu\nippStillDetailDiscardedAfterUpload=%llu\n"
                        "ippStillDetailStaleUploaded=%llu\nippStillStaleSubmitted=%llu\n"
                        "ippStillDetailPendingDepth=%u\nippStillDetailPendingPeak=%u\n"
                        "ippStillDetailActiveHits=%llu\nippStillDetailGpuHits=%llu\nippStillDetailCpuHits=%llu\n"
                        "ippStillDetailNativeHits=%llu\nippStillDetailDecodes=%llu\n"
                        "ippStillCpuCacheBytes=%llu\nippStillCpuCachePeakBytes=%llu\nippStillCpuCacheBudgetBytes=%llu\n"
                        "ippStillNativeCacheBytes=%llu\nippStillNativeCachePeakBytes=%llu\nippStillNativeCacheBudgetBytes=%llu\n"
                        "ippStillGpuDetailBytes=%llu\nippStillGpuDetailPeakBytes=%llu\nippStillGpuDetailBudgetBytes=%llu\n"
                        "ippStillGpuUploadPeakBytes=%llu\n",
                loading_ || archiveScanning_, prefs_.embeddedIcc, static_cast<unsigned long long>(ippStillDetailEpoch_),
                ippStillDetailLayerName(still.layer),
                static_cast<unsigned long long>(ippStillDetailIntent_ ? still.interaction : 0),
                static_cast<unsigned long long>(still.presentedInteraction), still.interactionMs, still.workMs,
                static_cast<unsigned long long>(still.submitted), static_cast<unsigned long long>(still.cancelled),
                static_cast<unsigned long long>(still.completed), static_cast<unsigned long long>(discarded),
                static_cast<unsigned long long>(still.discardedAfterUpload),
                static_cast<unsigned long long>(still.discardedAfterUpload),
                static_cast<unsigned long long>(still.staleSubmitted), details_ ? details_->pendingDepth() : 0,
                still.pendingPeak, static_cast<unsigned long long>(still.activeHits),
                static_cast<unsigned long long>(still.gpuHits), static_cast<unsigned long long>(still.cpuHits),
                static_cast<unsigned long long>(still.nativeHits), static_cast<unsigned long long>(still.decodes),
                static_cast<unsigned long long>(ippStillCpuBytes_), static_cast<unsigned long long>(still.cpuPeak),
                static_cast<unsigned long long>(ippStillCpuCacheBudget),
                static_cast<unsigned long long>(ippStillNativeCacheBytes()),
                static_cast<unsigned long long>(ippStillNativeCachePeakBytes()),
                static_cast<unsigned long long>(ippStillNativeCacheBudget),
                static_cast<unsigned long long>(image_.regionDecoder == RegionDecoder::IppStill ? renderer_->detailTextureBytes() : 0),
                static_cast<unsigned long long>(still.gpuPeak), static_cast<unsigned long long>(ippStillGpuDetailBudget),
                static_cast<unsigned long long>(renderer_->detailUploadPeakBytes()));
        fprintf(report, "archiveThumbnailMs=%.2f\narchiveStageMs=%.2f\narchiveParallelMs=%.2f\narchiveParallelUsed=%d\n"
                        "ippStillAv1WicAttempted=%d\n",
                archiveThumbnailMs_, decodeTiming_.archiveStageMs, decodeTiming_.archiveParallelMs,
                decodeTiming_.archiveParallelUsed, decodeTiming_.ippStillAv1WicAttempted);
        if (smoke_.hold && !loading_) {
            auto summary = diagnosticSummary();
            std::replace(summary.begin(), summary.end(), L'\r', L' ');
            std::replace(summary.begin(), summary.end(), L'\n', L'|');
            fprintf(report, "diagnosticSummary=%ls\n", summary.c_str());
        }
        fprintf(report, "status=%s\nmode=%s\nwidth=%u\nheight=%u\npreviewWidth=%u\npreviewHeight=%u\n"
                "decodedBytes=%zu\nprivateBytes=%zu\npeakPrivateBytes=%zu\npeakWorkingSetBytes=%zu\n"
                "decodeMs=%.2f\nfirstPresentMs=%.2f\nbackend=%ls\npages=%u\nalpha=%d\n"
                "adapter=%ls\nbeforeDeviceBytes=%zu\nafterDeviceBytes=%zu\nafterSwapChainBytes=%zu\n"
                "afterD2DBytes=%zu\nafterUploadBytes=%zu\nafterFirstPresentBytes=%zu\n"
                "detailPresented=%d\ndetailX=%u\ndetailY=%u\ndetailWidth=%u\ndetailHeight=%u\n"
                "detailBitmapWidth=%u\ndetailBitmapHeight=%u\ndetailMs=%.2f\n"
                "canvasWidth=%u\ncanvasHeight=%u\nvisibleSourceWidth=%u\nvisibleSourceHeight=%u\n"
                "detailCoversView=%d\ndetailAtSourceResolution=%d\n",
                smokeExit == 0 ? "ok" : "failed", current_.empty() ? "empty" : renderer_->usesWarp() ? "warp" : "hardware",
                image_.width, image_.height, image_.preview.width, image_.preview.height, decodedBytes_,
                usage.PrivateUsage, usage.PeakPagefileUsage, usage.PeakWorkingSetSize,
                decodeTime_.count(), presentedMs_, image_.backend.c_str(), image_.pages, image_.alpha,
                renderer_->adapter().c_str(), memory.beforeDevice, memory.afterDevice, memory.afterSwapChain,
                memory.afterD2D, memory.afterUpload, memory.afterFirstPresent,
                detailPresented_, detail.source.x, detail.source.y, detail.source.width, detail.source.height,
                detail.width, detail.height, smokeDetailMs_,
                static_cast<unsigned>(viewport.x), static_cast<unsigned>(viewport.y), view.width, view.height,
                detailPresented_ && view.width && view.height && detail.source.contains(view),
                detailPresented_ && detail.native());
        const auto& graphics = renderer_->timing();
        const double firstVisible = previewPresentedMs_ > 0 && (!presentedMs_ || previewPresentedMs_ < presentedMs_)
            ? previewPresentedMs_ : presentedMs_;
        fprintf(report, "firstVisibleMs=%.3f\nframeCount=%llu\nviewMoving=%d\npreviewReused=%d\ndarkMode=%d\n"
                        "ippStillReadMs=%.3f\nippStillPrepareMs=%.3f\nippStillConvertMs=%.3f\nippStillPreviewMs=%.3f\n"
                        "ippStillNativeRetained=%d\nippStillRebuildBytes=%llu\n",
                firstVisible, static_cast<unsigned long long>(smokeFrameCount_),
                dragging_ || wheelFramePending_ || viewInMotion(),
                smokePreviewReused_, darkMode_,
                decodeTiming_.ippStillReadMs, decodeTiming_.ippStillPrepareMs, decodeTiming_.ippStillConvertMs,
                decodeTiming_.ippStillPreviewMs, image_.ippStillSource != nullptr,
                static_cast<unsigned long long>(image_.ippStillRebuildBytes));
        fprintf(report, "composedPan=%d\n", renderer_->composedPan());
        fprintf(report, "presentation=%s\n", renderer_->transparent() ? "layered" : renderer_->composed() ? "dcomp" : "hwnd");
        fprintf(report, "metadataMs=%.2f\nstreamOpenMs=%.2f\njpegSetupMs=%.2f\njpegScanlinesMs=%.2f\n"
                        "jpegFilterMs=%.2f\ntransformMs=%.2f\njpegScaleDenominator=%u\njpegDirectPreview=%d\n"
                        "resultDispatchMs=%.2f\ndeviceMs=%.2f\nswapChainMs=%.2f\nd2dMs=%.2f\nuploadMs=%.2f\n"
                        "drawMs=%.2f\npresentMs=%.2f\ncolorManaged=%d\nexifOrientation=%u\n"
                        "previewPresentMs=%.2f\npreviewHandoffMs=%.2f\nquickFitDecodeMs=%.2f\n"
                        "quickFitWidth=%u\nquickFitHeight=%u\ncachedPngWidth=%u\ncachedPngHeight=%u\n"
                        "dropGraphicsLeadMs=%.2f\n",
                decodeTiming_.metadataMs, decodeTiming_.streamOpenMs, decodeTiming_.jpegSetupMs,
                decodeTiming_.jpegScanlinesMs, decodeTiming_.jpegFilterMs, decodeTiming_.transformMs,
                decodeTiming_.jpegScaleDenominator, decodeTiming_.jpegDirectPreview,
                resultDispatchMs_, graphics.deviceMs, graphics.swapChainMs, graphics.d2dMs,
                graphics.uploadMs, graphics.drawMs, graphics.presentMs, image_.colorManaged, image_.exifOrientation,
                previewPresentedMs_, previewHandoffMs_, quickFitDecodeMs_, quickFitWidth_, quickFitHeight_,
                cachedPngWidth_, cachedPngHeight_, dropGraphicsLeadMs_);
        fprintf(report, "pngScanlinesMs=%.2f\npngFilterMs=%.2f\npngColorMs=%.2f\npngLinearMs=%.2f\n"
                        "pngCacheMs=%.2f\nlinearProfileMs=%.2f\n",
                decodeTiming_.pngScanlinesMs, decodeTiming_.pngFilterMs, decodeTiming_.pngColorMs,
                decodeTiming_.pngLinearMs, decodeTiming_.pngCacheMs, decodeTiming_.linearProfileMs);
        const auto color = renderer_->displayColor();
        fprintf(report, "cacheMode=%s\n", prefs_.cache == CacheMode::Disk ? "disk" :
            prefs_.cache == CacheMode::Disabled ? "off" : "memory");
        fprintf(report, "diskPreviewHit=%d\ndiskDetailHits=%u\n", diskPreviewHit_, diskDetailHits_);
        fprintf(report, "displayAdvancedColor=%d\ndisplayHdr=%d\nsdrWhiteNits=%.1f\ndisplayPeakNits=%.1f\n"
                        "floatOutput=%d\nhdrOutput=%d\nlinearImage=%d\nlinearTexture=%d\nsourcePeakNits=%.1f\n",
                color.advanced, color.hdr, color.sdrWhite, color.peakNits, renderer_->floatOutput(),
                renderer_->usingHdrOutput(), renderer_->usingLinearImage(), renderer_->hasLinearImage(), renderer_->sourcePeakNits());
        fprintf(report, "displayFrameMs=%.3f\n", smokeDisplayFrameMs_);
        MONITORINFOEXW display{sizeof(display)};
        if (GetMonitorInfoW(displayMonitor_, &display)) fprintf(report, "displayName=%ls\n", display.szDevice);
        fprintf(report, "hdrTransfer=%ls\nhdrToneMap=%d\nhdrRenderFailed=%d\ncompareSdr=%d\n",
                renderer_->hdrTransfer(), renderer_->usingHdrToneMap(), renderer_->hdrRenderFailed(), compareSdr_ != 0);
        if (const auto& sample = renderer_->sample())
            fprintf(report, "scRgbCenter=%.6f,%.6f,%.6f,%.6f\n", (*sample)[0], (*sample)[1], (*sample)[2], (*sample)[3]);
        fclose(report);
    } else {
        smokeExit = 2;
    }
    if (!smoke_.hold) DestroyWindow(window);
}

} // namespace ippview::viewer
