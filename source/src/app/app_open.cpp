#include "app.h"
#include "localization.h"
#include "archive_password.h"
#include "png_chunks.h"
#include "native_rows.h"
#include "linear_color.h"
#include <fstream>
#include <shlwapi.h>
#include <thumbcache.h>
#include <wincodec.h>
#include <shellapi.h>

namespace ippview::viewer {

namespace {
bool jpegExtension(const std::wstring& extension) {
    return _wcsicmp(extension.c_str(), L".jpg") == 0 || _wcsicmp(extension.c_str(), L".jpeg") == 0 ||
           _wcsicmp(extension.c_str(), L".jpe") == 0 || _wcsicmp(extension.c_str(), L".jfif") == 0;
}

bool readPlainPngHeader(const fs::path& path, Image& image) {
    using namespace png_chunks;
    std::ifstream input(path, std::ios::binary);
    std::array<std::uint8_t, 33> header{};
    if (!input.read(reinterpret_cast<char*>(header.data()), header.size()) ||
        !std::ranges::equal(signature, std::span(header).first(signature.size()))) return false;
    size_t offset = signature.size();
    const auto ihdr = nextChunk(header, offset);
    if (!ihdr || ihdr->type != tag("IHDR") || ihdr->data.size() != 13 || !ihdr->crcValid()) return false;
    const auto data = ihdr->data;
    image.width = bigEndian(data.data());
    image.height = bigEndian(data.data() + 4);
    image.alpha = data[9] == 6;
    constexpr unsigned maxSide = 1048576;
    if (!image.width || !image.height || image.width > maxSide || image.height > maxSide ||
        static_cast<std::uint64_t>(image.width) * image.height * 4 < 96 * MiB ||
        data[8] != 8 || (data[9] != 2 && !image.alpha) || data[10] || data[11] || data[12]) return false;

    // Start only when the file's color and orientation can be represented by the shell thumbnail.
    std::array<std::uint8_t, 8> chunk{};
    while (offset < 64 * 1024 && input.read(reinterpret_cast<char*>(chunk.data()), chunk.size())) {
        const auto length = bigEndian(chunk.data());
        const auto type = bigEndian(chunk.data() + 4);
        switch (type) {
        case tag("IDAT"): return true;
        case tag("acTL"): case tag("eXIf"): case tag("bKGD"): case tag("tRNS"):
        case tag("iCCP"): case tag("cICP"): case tag("gAMA"): case tag("cHRM"): case tag("sBIT"):
        case tag("IEND"): return false;
        }
        if (length > 64 * 1024 - offset) return false;
        input.seekg(length + 4, std::ios::cur);
        offset += length + 12;
    }
    return false;
}

DecodedPreview readCachedPng(const CachedPngRequest& request, const std::atomic<std::uint64_t>& latest) {
    using Microsoft::WRL::ComPtr;
    const auto started = Clock::now();
    DecodedPreview result;
    auto& image = result.image;
    if (GetDriveTypeW(request.path.root_path().c_str()) != DRIVE_FIXED || !allowBackgroundRead(request.path)) return {};
    std::error_code error;
    image.fileBytes = fs::file_size(request.path, error);
    if (error) return {};
    image.modified = fs::last_write_time(request.path, error);
    if (error || !readPlainPngHeader(request.path, image)) return {};
    const auto target = pixelBounds(View{}.bounds(request.canvasSize,
        {static_cast<float>(image.width), static_cast<float>(image.height)}));
    const auto width = static_cast<unsigned>(target.width());
    const auto height = static_cast<unsigned>(target.height());
    // Allow room to downsample with an area filter and never enlarge thumbnail pixels.
    const unsigned requested = (std::max(width, height) * 9 + 7) / 8;
    if (!width || !height || requested > 1024 || latest.load(std::memory_order_relaxed) != request.generation)
        return {};
    ComPtr<IShellItem> item;
    ComPtr<IThumbnailCache> cache;
    ComPtr<ISharedBitmap> thumbnail;
    if (FAILED(SHCreateItemFromParsingName(request.path.c_str(), nullptr, IID_PPV_ARGS(&item))) ||
        FAILED(CoCreateInstance(__uuidof(LocalThumbnailCache), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&cache))))
        return {};
    SIZE dimensions{};
    HBITMAP bitmap{};
    const auto findThumbnail = [&](unsigned size) {
        WTS_ALPHATYPE alpha{};
        return SUCCEEDED(cache->GetThumbnail(item.Get(), size, WTS_INCACHEONLY,
                                             thumbnail.ReleaseAndGetAddressOf(), nullptr, nullptr)) && thumbnail &&
            SUCCEEDED(thumbnail->GetSize(&dimensions)) && SUCCEEDED(thumbnail->GetFormat(&alpha)) &&
            (alpha == WTSAT_ARGB || (!image.alpha && alpha == WTSAT_RGB)) &&
            dimensions.cx > 0 && dimensions.cy > 0 && dimensions.cx <= 2048 && dimensions.cy <= 2048 &&
            static_cast<unsigned>(dimensions.cx) * 8 >= width * 9 &&
            static_cast<unsigned>(dimensions.cy) * 8 >= height * 9 &&
            std::abs(static_cast<std::int64_t>(dimensions.cx) * image.height -
                     static_cast<std::int64_t>(dimensions.cy) * image.width) <= 2 * std::max(image.width, image.height) &&
            SUCCEEDED(thumbnail->GetSharedBitmap(&bitmap)) && bitmap;
    };
    // Some smaller cache entries are opaque even when a larger entry preserves the alpha channel.
    if (!findThumbnail(1024) && (requested == 1024 || !findThumbnail(requested))) return {};
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICBitmap> source;
    ComPtr<IWICBitmapScaler> scaler;
    ComPtr<IWICFormatConverter> converter;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) ||
        FAILED(factory->CreateBitmapFromHBITMAP(bitmap, nullptr,
            image.alpha ? WICBitmapUsePremultipliedAlpha : WICBitmapIgnoreAlpha, &source)) ||
        FAILED(factory->CreateBitmapScaler(&scaler)) ||
        FAILED(scaler->Initialize(source.Get(), width, height, WICBitmapInterpolationModeFant)) ||
        FAILED(factory->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(scaler.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone,
                                     nullptr, 0, WICBitmapPaletteTypeCustom))) return {};
    auto pixels = std::make_shared<PixelBuffer>();
    pixels->width = width;
    pixels->height = height;
    pixels->bgra.resize(static_cast<size_t>(width) * height * 4);
    if (FAILED(converter->CopyPixels(nullptr, width * 4, static_cast<UINT>(pixels->bgra.size()), pixels->bgra.data())) ||
        !previewFileUnchanged(request.path, image)) return {};
    if (image.alpha) {
        bool visible = false;
        for (size_t i = 0; i < pixels->bgra.size(); i += 4) {
            const auto a = pixels->bgra[i + 3];
            if (std::max({pixels->bgra[i], pixels->bgra[i + 1], pixels->bgra[i + 2]}) > a) return {};
            visible = visible || a != 0;
        }
        if (!visible) return {};
    }
    result.pixels = std::move(pixels);
    result.elapsed = Clock::now() - started;
    return result;
}

// Resolve the fit once on the decoder thread. GDI and Direct2D can then
// present identical pixels without resampling at the device handoff.
std::shared_ptr<const PixelBuffer> startupFit(const Image& image, const PixelBuffer& source, Point canvas) {
    if (canvas.x <= 0 || canvas.y <= 0 || source.linear || source.bgra.size() > 12 * MiB) return {};
    if (!viewerParallelPreview() && (image.regionDecoder != RegionDecoder::IppStill || image.animationFrames >= 2))
        return {};
    const auto raster = pixelBounds(View{}.bounds(canvas, {static_cast<float>(image.width),
                                                           static_cast<float>(image.height)}));
    if (raster.width() < 1 || raster.height() < 1 || raster.width() >= source.width ||
        raster.height() >= source.height || raster.width() * raster.height() > 1024 * 1024) return {};
    try {
        auto fit = resizePicture(source, static_cast<unsigned>(raster.width()), static_cast<unsigned>(raster.height()));
        if (!fit.bgra.empty()) return std::make_shared<PixelBuffer>(std::move(fit));
    } catch (const std::bad_alloc&) {
        // Optional surface. The original preview remains valid.
    }
    return {};
}
} // namespace

DecodedPreview decodePreview(const PreviewRequest& request, const std::atomic<std::uint64_t>& latest) {
    const auto started = Clock::now();
    auto input = request.decode;
    input.generation = request.generation;
    // A cached preview keeps its pixels, never the large temporary file.
    const auto restoreRows = [&](Image& image) {
        if (image.regionDecoder != RegionDecoder::Rows) return true;
#ifdef IPPVIEW_JXL
        if (image.rawSource != RawSource::None || input.archive || input.page) return false;
        const auto revision = fileRevision(input.path);
        if (!revision) return false;
        image.nativeRows = makeJxlRows(image.width, image.height, input.autoExif, *revision);
        return image.nativeRows != nullptr;
#else
        return false;
#endif
    };
    if (request.cached && previewSourceUnchanged(input, request.cached->image)) {
        auto result = *request.cached;
        result.elapsed = Clock::now() - started;
        result.timing = {};
        result.reused = true;
        result.diskKey.reset();
        if (restoreRows(result.image)) return result;
    }
    struct BackgroundScope {
        HANDLE thread = GetCurrentThread();
        bool active{};
        ~BackgroundScope() { if (active) SetThreadPriority(thread, THREAD_MODE_BACKGROUND_END); }
    } priority;
    if (request.preloadFileLimit) {
        if (!input.archive && !allowBackgroundRead(input.path)) return {};
        priority.active = SetThreadPriority(priority.thread, THREAD_MODE_BACKGROUND_BEGIN) != FALSE;
        std::error_code error;
        const auto bytes = input.archive ? input.archive.item().size : fs::file_size(input.path, error);
        if (bytes > request.preloadFileLimit || error ||
            latest.load(std::memory_order_relaxed) != request.generation) return {};
        // Only foreground opens can stage a full PNG for background disk caching.
        input.diskCache = false;
        // Navigation can adopt this job before it completes. Apply the tighter
        // read-ahead limits only if it is still speculative at dispatch.
    }
    auto diskKey = diskPreviewKey(input);
    DecodeResult result;
    const bool diskHit = diskKey && loadDiskPreview(input.diskOptions, *diskKey, result.image) && restoreRows(result.image);
    if (diskHit) result.elapsed = Clock::now() - started;
    else result = decode(input, latest);
    if (request.preloadFileLimit && !result.image.preview.bgra.empty() &&
        !previewSourceUnchanged(input, result.image)) return {};
    std::shared_ptr<const PixelBuffer> pixels;
    if (!result.image.preview.bgra.empty()) {
        pixels = std::make_shared<PixelBuffer>(std::move(result.image.preview));
        result.image.preview = {pixels->width, pixels->height, {}};
    }
    if (diskKey && (diskHit || !pixels || !cacheablePreview(result.image) || !previewSourceUnchanged(input, result.image)))
        diskKey.reset();
    auto fit = !diskHit && pixels && latest.load(std::memory_order_relaxed) == request.generation
        ? startupFit(result.image, *pixels, request.startupCanvas) : nullptr;
    return {std::move(result.image), std::move(pixels), std::move(result.error), result.elapsed, result.timing,
            false, result.archiveStatus, std::move(diskKey), diskHit, std::move(fit)};
}

FolderResult scanFolder(const FolderRequest& request, const std::atomic<std::uint64_t>& latest) {
    Paths paths;
    std::error_code error;
    fs::directory_iterator it(request.root, fs::directory_options::skip_permission_denied, error);
    for (; !error && it != fs::directory_iterator{}; it.increment(error)) {
        if (latest.load(std::memory_order_relaxed) != request.generation) return {};
        std::error_code itemError;
        if (isImagePath(it->path()) && it->is_regular_file(itemError)) paths.push_back(it->path());
    }
    if (latest.load(std::memory_order_relaxed) != request.generation) return {};
    const bool followedExplorer = sortFolderImages(paths, request.root, request.order, request.generation, latest);
    return {std::move(paths), followedExplorer};
}

std::wstring App::pictureFilename() const {
    if (!activeArchive_) return current_.filename().native();
    return std::wstring(activeArchive_.item().basename());
}

DecodeRequest App::collectionRequest(size_t index) const {
    if (activeArchive_) {
        auto request = previewRequest(current_, 0);
        request.archive = activeArchive_.atRank(picks_.fullRank(index));
        request.diskCache = request.cachePngRows = false;
        return request;
    }
    return previewRequest(files_[index], 0);
}

DecodeRequest App::currentRequest() const {
    auto request = previewRequest(current_, page_);
    if (activeArchive_) {
        request.archive = activeArchive_;
        request.diskCache = request.cachePngRows = false;
    }
    return request;
}

void App::openCollectionIndex(size_t index, unsigned page) {
    if (index >= collectionSize()) return;
    if (activeArchive_) {
        open(current_, {.buildFolder = false, .page = page, .entry = activeArchive_.atRank(picks_.fullRank(index))});
    } else open(files_[index], {.buildFolder = false, .page = page, .folderIndex = index});
}

void App::requestArchive(fs::path path, unsigned codePage, std::int64_t selectPosition, ArchiveSecret password) {
    archivePreview_.reset();
    invalidateCanvas();
    ++archiveEpoch_;
    archivePromptQueued_ = false;
    if (!archiveWorker_) {
        try {
            archiveWorker_ = std::make_unique<ArchiveWorker>(window, archiveReady, scanPictureArchive);
        } catch (const std::exception&) {
            warn(L"无法启动压缩包读取。");
            return;
        }
    }
    // A pending folder selection can otherwise open its first image and cancel this archive.
    if (std::exchange(selectingFolder_, false)) {
        folders_->cancel();
        scanning_ = false;
    }
    cancelQueuedBrowse();
    archiveScanning_ = true;
    archiveWorker_->submit({std::move(path), codePage, selectPosition, 0, std::move(password)});
    invalidateBar();
    InvalidateRect(window, nullptr, FALSE);
}

void App::cancelArchiveScan() {
    ++archiveEpoch_;
    archivePromptQueued_ = false;
    if (std::exchange(archiveScanning_, false)) {
        archiveWorker_->cancel();
        invalidateBar();
        InvalidateRect(window, nullptr, FALSE);
    }
}

void App::applyArchive() {
    auto result = archiveWorker_->take();
    if (!result) return;
    archiveScanning_ = false;
    if (!result->second.archive) {
        syncButtons();
        if (archiveNeedsPassword(result->second.status)) {
            const auto epoch = archiveEpoch_;
            auto secret = askArchivePassword(window, result->first.path, result->second.status, darkMode_, highContrast_);
            if (secret && epoch == archiveEpoch_)
                requestArchive(std::move(result->first.path), result->first.codePage, result->first.selectPosition, std::move(secret));
        } else if (result->second.status != ArchiveStatus::Cancelled)
            MessageBoxW(window, tr(archiveStatusMessage(result->second.status)), appName, MB_ICONINFORMATION);
        return;
    }
    auto archive = std::move(result->second.archive);
    auto selected = std::ranges::find(archive->images, result->first.selectPosition, &ArchiveItem::position);
    if (selected == archive->images.end())
        selected = std::ranges::find(archive->images, ArchiveStatus::Ok, &ArchiveItem::status);
    const size_t index = selected == archive->images.end() ? 0 : static_cast<size_t>(selected - archive->images.begin());
    archiveCodePage_ = result->first.codePage;
    const auto path = archive->path;
    ArchiveImage entry{std::move(archive), index, std::move(result->first.password)};
    if (result->first.selectPosition >= 0 && activeArchive_ && samePath(path, current_) &&
        !entry.sortBy(activeArchive_.sortOrder()))
        warn(L"可用内存不足，无法排序。");
    open(path, {.buildFolder = false, .entry = std::move(entry),
                .wholeChapter = result->first.selectPosition < 0});
    SetFocus(canvasWindow());
}

void App::promptCurrentArchive(bool manual) {
    archivePromptQueued_ = false;
    if (!activeArchive_ || loading_ || archiveScanning_ ||
        (!archiveNeedsPassword(archiveProblem_) && !(manual && activeArchive_.item().encrypted && !hasImage()))) return;
    const auto epoch = archiveEpoch_;
    const auto reason = archiveNeedsPassword(archiveProblem_) ? archiveProblem_ : ArchiveStatus::Encrypted;
    if (reason == ArchiveStatus::WrongPassword) {
        activeArchive_.password.reset();
        previewCache_.clearEntries();
        thumbnailStrip_->reset();
    }
    auto secret = askArchivePassword(window, current_, reason, darkMode_, highContrast_);
    if (secret && archiveEpoch_ == epoch) {
        auto entry = activeArchive_;
        entry.password = std::move(secret);
        previewCache_.clearEntries();
        thumbnailStrip_->reset();
        open(current_, {.buildFolder = false, .page = page_, .entry = std::move(entry),
                        .wholeChapter = wholeChapter_});
    }
}

void App::resetImageView() {
    view_ = {};
    view_.freePan = prefs_.freePan;
    beforeWidth_.reset();
    if (!fullscreen_ && !borderless_) return;
    savedView_.reset();
    savedBeforeWidth_.reset();
    if (borderless_) {
        savedView_ = view_;
        view_.mode = frameLocked_ ? ZoomMode::Fit : ZoomMode::Cover;
    }
}

void App::open(fs::path file, OpenOptions options) {
    endInspector();
    auto& entry = options.entry;
    std::error_code error;
    file = fs::absolute(file, error).lexically_normal();
    if (error || file.empty()) return;
    if (options.buildFolder && !isArchivePath(file) && !isImagePath(file) && fs::is_directory(file, error)) {
        drop({file});
        return;
    }
    if (!entry && !options.buildFolder && activeArchive_ && samePath(file, current_)) entry = activeArchive_;
    if (!entry && isArchivePath(file)) {
        requestArchive(std::move(file));
        return;
    }
    if (picks_.filtered && (options.buildFolder || entry.archive != activeArchive_.archive)) {
        picks_.restore(files_);
        thumbnailStrip_->reset();
    }
    compareSdr(0);
    flushProgress();
    resetProgress();
    wholeChapter_ = options.wholeChapter;
    offerProgress_ = !options.skipAutoReading && !options.preserveView && (options.buildFolder || wholeChapter_);
    if (!options.preserveView) hdrRequested_ = false;
    if (pendingRotateSave_) {
        if (!samePath(pendingRotateSave_->input.path, file)) flushRotateSave();
        else cancelPendingRotateSave();
    }
    if (!options.preserveView) retryRotateSaveAfterLoad_ = false;
    resetSourceRevision();
    cancelArchiveScan();
    auto previousVision = std::move(visionPreview_);
    clearVision();
    if (inWebtoon()) leaveWebtoon(false);
    skipAutoReading_ = options.skipAutoReading;
    cancelQueuedBrowse();
    cancelQuickImage();
    if (cachedPngWorker_) cachedPngWorker_->cancel();
    stopAnimation();
    KillTimer(window, preloadTimer);
    auto request = previewRequest(file, options.page, options.preserveView);
    request.archive = entry;
    request.allowArchiveTemp = static_cast<bool>(entry);
    if (entry) request.diskCache = request.cachePngRows = false;
    const bool sameCollection = entry || activeArchive_ ? entry.archive == activeArchive_.archive :
        !current_.empty() && samePath(current_.parent_path(), file.parent_path());
    // Keep the last presentation across successive turns in one folder or archive.
    // Its source bitmap still goes through the normal release and cache paths.
    const bool turning = options.folderIndex || (entry && entry.index != activeArchive_.index);
    // Opening one local file does not imply intent to decode its neighbour.
    // Start read-ahead on a folder/selection or the first deliberate page turn.
    if (!options.preserveView) browseAhead_ = turning || !options.buildFolder;
    holdBrowseFrame_ = turning && sameCollection && (hasImage() || (loading_ && holdBrowseFrame_));
    const auto viewport = canvasSize();
    const bool largeHandoff = viewport.x * viewport.y >= 6 * MiB ||
                              (activeDetail_ && activeDetail_->bytes() > regionByteLimit);
    if (!options.preserveView) {
        carryReading_ = !options.buildFolder && !slideshow_ && sameCollection && (reading() || carryReading_);
        readingCheckPending_ = true;
        beforeReading_.reset();
        readingLocked_ = false;
    }
    dismissReadingHint();
    stopReadingScroll();
    releaseReadingScrollbar();
    clipboardSource_.reset();
    std::optional<DecodedPreview> cached;
    if (sameCollection) {
        // A completed read-ahead may still be waiting for its window message.
        if (!loading_) applyImage();
        cached = previewCache_.beginValidation(request);
        if (cached) {
            // WM_TIMER may still be queued. The worker validates the file
            // revision before accepting either the preview or its native planes.
            if (GetTickCount64() >= preloadNativeUntil_) cached->image.ippStillSource.reset();
        }
        releasePreloadedNative();
        const auto& previous = previewCache_.displayedRequest;
        const bool reusable = !activeArchive_ || (image_.archiveData && !activeArchive_.item().encrypted &&
            image_.archiveData->size() <= archivePreviewLimit);
        if (!largeHandoff && reusable && !previous.path.empty() && !samePreviewItem(previous, request) &&
            previous.autoExif == request.autoExif && previous.embeddedIcc == request.embeddedIcc &&
            previous.diskCache == request.diskCache) {
            std::optional<PreviewTexture> displayed;
            if (!previewCache_.displayed && hasImage() && !renderer_->hasLinearImage())
                displayed.emplace(PreviewTexture{renderer_->takeBitmap(), navigator_->takeThumbnail()});
            rememberPreview(std::move(previewCache_.displayedRequest),
                {std::move(image_), previewCache_.displayed ? std::move(previewCache_.displayed) : std::move(previousVision), {}, {}},
                false, std::move(displayed));
        }
    } else {
        previewCache_.resetCollection();
        browseDirection_ = 1;
        if (entry || activeArchive_) {
            folders_->cancel();
            scanning_ = folderScanDeferred_ = selectingFolder_ = false;
            thumbnailStrip_->reset();
        }
    }
    if (largeHandoff) previewCache_.clearEntries();
    previousVision.reset();
    if (entry) {
        folder_.clear();
        files_.clear();
    }
    activeArchive_ = std::move(entry);
    archiveProblem_ = ArchiveStatus::Invalid;
    previewCache_.displayed.reset();
    previewCache_.displayedRequest = {};
    if (selectingFolder_) {
        selectingFolder_ = false;
        folders_->cancel();
        scanning_ = false;
    }
    resizeZoomStart_.reset();
    current_ = std::move(file);
    page_ = options.page;
    compare_.showA = compare_.leftActive = false;
    compare_.pendingPage = true;
    if (compare_.bitmap) readingCheckPending_ = carryReading_ = false;
    loading_ = true;
    archiveThumbnailMs_ = 0;
    if (smoke_.hold) {
        smokeBgraRegion_.reset();
        smokePreviewReused_ = false;
        smokeDetailRequested_ = false;
        smokeDetailMs_ = 0;
        smokeDeadline_ = Clock::now() + std::chrono::seconds(20);
    }
    clearSourceCaches();
    if (archivePreRender_ && !options.preserveView && !options.page && activeArchive_ && archiveUsesTemp(activeArchive_.item())) {
        request.archivePreRender = true;
        if (!borderless_) {
            try {
                request.archivePreview = std::make_shared<ArchivePreviewNotice>();
                request.archivePreview->window = window;
                archivePreview_ = request.archivePreview;
            } catch (const std::bad_alloc&) {
                // The verified preview does not require a provisional thumbnail.
            }
        }
    }
    layoutCanvasActions();
    SetTimer(window, previewRecoveryTimer, 50, nullptr);
    awaitingBrowseFrame_ = true;
    presentedMs_ = 0;
    liveAutoplay_ = !options.preserveView;
    previewPresentedMs_ = previewHandoffMs_ = resultDispatchMs_ = 0;
    quickFitDecodeMs_ = 0;
    quickFitWidth_ = quickFitHeight_ = 0;
    cachedPngWidth_ = cachedPngHeight_ = 0;
    handoff_.clearWaiting();
    quickFitPreview_.reset();
    hideFirstFrame();
    decodedBytes_ = 0;
    openStart_ = Clock::now();
    dropGraphicsLeadMs_ = dropHover_ && (graphicsPending_ || preparedGraphics_)
        ? std::chrono::duration<double, std::milli>(openStart_ - graphicsRequestedAt_).count() : 0;
    lastZoom_ = {};
    cancelViewMotion();
    error_.clear();
    if (options.preserveView) view_.freePan = prefs_.freePan;
    else resetImageView();
    renderer_->clearImage();
    image_ = {};
    // Keep work already decoding the exact image the user just chose.
    if (!previewCache_.adopt(request, cached.has_value()))
        submitForeground({request, std::move(cached)}, options.preserveView);
    // Revalidate prewarmed devices immediately. A cold, ordinary file open
    // can display its SDR preview before initializing Direct3D.
    if (!renderer_->ready() && (!viewerParallelPreview() || graphicsPending_ || preparedGraphics_ ||
        graphicsPreference_ != GraphicsPreference::LowPower || borderless_ || !firstFrame_ ||
        view_.mode != ZoomMode::Fit || activeArchive_))
        startGraphics();
    if (preparedGraphics_) PostMessageW(window, graphicsReady, 0, 0);
    if (!activeArchive_ && options.buildFolder && !samePath(current_.parent_path(), folder_)) {
        folder_ = current_.parent_path();
        files_ = {current_};
        thumbnailStrip_->reset();
        scanning_ = true;
        folders_->cancel();
        folderScanDeferred_ = true;
    }
    if (activeArchive_) index_ = visibleArchiveRank();
    else if (options.folderIndex) index_ = *options.folderIndex;
    else {
        const auto it = std::ranges::find_if(files_, [&](const auto& p) { return samePath(p, current_); });
        if (it == files_.end()) {
            index_ = files_.size();
            files_.push_back(current_);
            thumbnailStrip_->reset();
        } else index_ = static_cast<size_t>(it - files_.begin());
    }
    syncButtons();
}

void App::submitForeground(PreviewRequest foreground, bool preserveView) {
    const bool startup = !foreground.cached && firstFrame_ && !preserveView && !borderless_ &&
                         !renderer_->hasDisplayProfile();
    const bool beforeGraphics = startup && !renderer_->ready();
    const bool smoothPreview = startup && !prefs_.pixels && graphicsPreference_ != GraphicsPreference::Warp;
    if (beforeGraphics && smoothPreview) foreground.startupCanvas = canvasSize();
    const auto startQuick = [&](bool photoshop) {
        try {
            if (!quickImages_) quickImages_ = std::make_unique<ImageWorker>(window, quickImageReady, decodePreview);
            auto quick = foreground;
            quick.decode.jpegQuickOnly = !photoshop;
            quick.decode.photoshopQuickOnly = photoshop;
            quickImages_->submit(std::move(quick));
            handoff_.startQuick();
            return true;
        } catch (const std::exception&) {
            return false; // The foreground worker can still produce the complete preview.
        }
    };
    if (beforeGraphics && !jpegQuarterPreview_ && deferGraphicsForPreview()) {
        const auto size = canvasSize();
        foreground.decode.jpegFitWidth = static_cast<unsigned>(size.x);
        foreground.decode.jpegFitHeight = static_cast<unsigned>(size.y);
        foreground.decode.jpegResizeQuickPreview = !prefs_.pixels;
        foreground.quickFit = true;
        if ((!limitedCpu_ || viewerParallelPreview()) && startQuick(false)) {
            foreground.decode.jpegFitWidth = foreground.decode.jpegFitHeight = 0;
            foreground.decode.jpegResizeQuickPreview = false;
            foreground.quickFit = false;
        }
    } else if (beforeGraphics && smoothPreview && !foreground.decode.archive && !foreground.decode.page) {
        const auto ext = current_.extension();
        if (!_wcsicmp(ext.c_str(), L".psd") || !_wcsicmp(ext.c_str(), L".psb")) startQuick(true);
    }
    const bool tryCachedPng = smoothPreview && !foreground.decode.page &&
                              _wcsicmp(current_.extension().c_str(), L".png") == 0;
    images_->submit(std::move(foreground));
    if (tryCachedPng) {
        try {
            if (!cachedPngWorker_)
                cachedPngWorker_ = std::make_unique<CachedPngWorker>(window, cachedPngReady, readCachedPng);
            cachedPngWorker_->submit({current_, canvasSize()});
        } catch (const std::exception&) {
            // The original decoder continues when an optional preview cannot be scheduled.
        }
    }
}

void App::scanAfterFirstFrame() {
    if (std::exchange(folderScanDeferred_, false)) rescanFolderOrder();
}

void App::rescanFolderOrder(bool reportExplorerFallback) {
    if (!folder_.empty() && !folderScanDeferred_ && !selectingFolder_ && !activeArchive_)
        folders_->submit({folder_, prefs_.folderOrder, false, reportExplorerFallback});
}

void App::drop(Paths paths) {
    if (paths.empty()) return;
    const bool multiple = paths.size() > 1;
    for (auto& path : paths) {
        std::error_code error;
        path = fs::absolute(path, error).lexically_normal();
        if (error) path.clear();
    }
    std::erase_if(paths, [](const auto& path) { return path.empty(); });
    if (paths.empty()) return;
    if (isArchivePath(paths.front())) {
        open(paths.front());
        return;
    }
    if (!multiple) {
        std::error_code error;
        if (fs::is_directory(paths.front(), error)) {
            cancelArchiveScan();
            if (inWebtoon()) leaveWebtoon(false);
            cancelQueuedBrowse();
            KillTimer(window, preloadTimer);
            if (!loading_) cancelPreload();
            folderScanDeferred_ = false;
            selectingFolder_ = true;
            scanning_ = true;
            folders_->submit({paths.front(), prefs_.folderOrder, true});
            syncButtons();
            return;
        }
    }
    std::erase_if(paths, [](const auto& p) { return !isImagePath(p); });
    if (paths.empty()) {
        MessageBoxW(window, tr(L"拖入的文件中没有当前版本支持的图片。"), appName, MB_ICONINFORMATION);
        return;
    }
    if (multiple) {
        folders_->cancel();
        folderScanDeferred_ = false;
        selectingFolder_ = false;
        folder_.clear();
        picks_.restore(files_);
        files_ = std::move(paths);
        thumbnailStrip_->reset();
        scanning_ = false;
        open(files_.front(), {.buildFolder = false});
    } else {
        open(paths.front());
    }
}

void App::applyImage() {
    auto completed = images_->take();
    if (!completed) return;
    const auto& request = completed->first.decode;
    auto& result = completed->second;
    switch (previewCache_.finish(*completed, loading_)) {
    case PreviewCompletion::CachePreload:
        if (request.autoExif == prefs_.autoExif && request.embeddedIcc == prefs_.embeddedIcc &&
            request.archive.archive == activeArchive_.archive &&
            request.diskCache == (!activeArchive_ && prefs_.cache == CacheMode::Disk))
            rememberPreview(request, std::move(result), true);
        return;
    case PreviewCompletion::RetryForeground:
        images_->submit({currentRequest(), {}});
        return;
    case PreviewCompletion::CompleteForeground: break;
    }
    if (!smoke_.report.empty())
        resultDispatchMs_ = std::chrono::duration<double, std::milli>(Clock::now() - openStart_).count();
    if (completed->first.quickFit && result.pixels && result.image.quarterJpegPreview) {
        images_->submit({currentRequest(), {}});
        showQuickImage(std::move(result));
        return;
    }
    if (handoff_.holdFailure(std::move(*completed))) return;
    if (handoff_.quickPending()) cancelQuickImage();
    completeImage(std::move(*completed));
}

void App::cancelQuickImage() {
    (void)handoff_.cancelQuick();
    if (quickImages_) quickImages_->cancel();
}

void App::requestGainMap() {
    // The first-frame worker is idle once the SDR base is on screen. Keep its
    // exact fit texture visible and replace only the optional linear plane.
    if (loading_ || !hasImage() || !image_.gainMapPending) return;
    auto request = currentRequest();
    request.retainIppStillSource = false;
    request.deferGainMap = false;
    try {
        if (!quickImages_) quickImages_ = std::make_unique<ImageWorker>(window, quickImageReady, decodePreview);
        quickImages_->submit({std::move(request)});
    } catch (const std::exception&) {
        hdrRequested_ = false;
        showBrowseFeedback(L"HDR → SDR · 浮点输出不可用");
    }
}

void App::applyGainMap(CompletedPreview& completed) {
    const auto& request = completed.first.decode;
    auto& result = completed.second;
    if (loading_ || !hasImage() || !image_.gainMapPending || !hdrRequested_ ||
        request.path != current_ || request.page != page_) return;
    if (!result.pixels || !result.pixels->linear || !result.pixels->linear->hdr ||
        result.image.width != image_.width || result.image.height != image_.height ||
        result.image.fileBytes != image_.fileBytes || result.image.modified != image_.modified ||
        result.image.ippStillRevision != image_.ippStillRevision) {
        hdrRequested_ = false;
        layoutReadingHint();
        showBrowseFeedback(L"HDR → SDR · 当前格式或模式受限");
        return;
    }
    renderer_->setLinearImage(*result.pixels);
    image_.heifGainMap = std::move(result.image.heifGainMap);
    image_.gainMapPending = false;
    image_.toneMapped = true;
    previewCache_.displayedRequest = {};
    if (result.diskKey && prefs_.cache == CacheMode::Disk && request.diskOptions == configuredDiskCache())
        submitDiskWrite({request.diskOptions, std::move(result.diskKey), result.pixels,
                         std::make_shared<Image>(std::move(result.image))});
    clearDetail();
    clearIppStillDetailCache();
    layoutReadingHint();
    refresh();
}

void App::showQuickImage(DecodedPreview preview) {
    quickFitDecodeMs_ = preview.elapsed.count();
    quickFitWidth_ = preview.pixels->width;
    quickFitHeight_ = preview.pixels->height;
    quickFitPreview_ = std::move(preview);
    considerReading(quickFitPreview_->image, false);
    showFirstFrame(*quickFitPreview_);
    if (firstFramePixels_ && preparedGraphics_) PostMessageW(window, graphicsReady, 0, 0);
}

void App::applyQuickImage() {
    auto completed = quickImages_->take();
    if (!completed) return;
    const auto& request = completed->first.decode;
    if (!request.jpegQuickOnly && !request.photoshopQuickOnly) return applyGainMap(*completed);
    if (!handoff_.quickPending()) return;
    handoff_.finishQuick();
    if (completed->second.pixels && (completed->second.image.quarterJpegPreview ||
        completed->second.image.progressiveJpegPreview ||
        (request.photoshopQuickOnly && completed->second.image.photoshopSource == PhotoshopSource::Thumbnail)))
        showQuickImage(std::move(completed->second));
    if (auto failed = handoff_.takeFailure())
        completeImage(std::move(*failed));
}

void App::applyCachedPng() {
    if (!cachedPngWorker_) return;
    const auto completed = cachedPngWorker_->take();
    if (!completed || !completed->second.pixels || !loading_ || handoff_.waiting() ||
        prefs_.pixels || borderless_ || renderer_->hasDisplayProfile()) return;
    const auto& [request, preview] = *completed;
    const auto size = canvasSize();
    if (size.x != request.canvasSize.x || size.y != request.canvasSize.y) return;
    considerReading(preview.image, false);
    if (reading()) return;
    showFirstFrame(preview, true);
    if (firstFramePixels_ == preview.pixels) {
        cachedPngSource_ = preview.image;
        cachedPngWidth_ = preview.pixels->width;
        cachedPngHeight_ = preview.pixels->height;
    }
}

void App::completeImage(CompletedPreview completed) {
    archivePreview_.reset();
    const auto& request = completed.first.decode;
    auto& result = completed.second;
    if (cachedPngWorker_) cachedPngWorker_->cancel();
    if (cachedPngSource_ && (!result.pixels || cachedPngSource_->fileBytes != result.image.fileBytes ||
        cachedPngSource_->modified != result.image.modified || cachedPngSource_->width != result.image.width ||
        cachedPngSource_->height != result.image.height)) hideFirstFrame();
    if (quickFitPreview_) {
        const auto& quick = quickFitPreview_->image;
        const auto action = quickFallback(result, quick, !result.pixels && previewFileUnchanged(request.path, quick));
        // A DC scan may bridge a slow decode, but must not become the fit
        // texture kept after the complete progressive JPEG has arrived.
        if (quick.progressiveJpegPreview) quickFitWidth_ = quickFitHeight_ = 0;
        if (action == QuickFallback::UseQuickImage) result = std::move(*quickFitPreview_);
        else if (action == QuickFallback::HideFirstFrame) hideFirstFrame();
    }
    quickFitPreview_.reset();
    if (result.pixels || result.reused) considerReading(result.image, false);
    if (result.pixels && !renderer_->ready() && !graphicsPending_ && !preparedGraphics_) startGraphics();
    if (shouldWaitForDevice(result, {.pending = graphicsPending_, .prepared = preparedGraphics_.has_value(),
                                     .ready = renderer_->ready()})) {
        // At 1:1 use the native premultiplied preview with the same DIB
        // budget and geometry checks as a temporary fit surface.
        bool allowAlpha = result.startupFit != nullptr;
        if (result.image.alpha && !allowAlpha &&
            (viewerParallelPreview() || result.image.regionDecoder == RegionDecoder::IppStill) &&
            view_.mode == ZoomMode::Fit && !result.pixels->linear && result.pixels->bgra.size() <= 4 * MiB &&
            result.pixels->width == result.image.width && result.pixels->height == result.image.height)
            allowAlpha = true;
        showFirstFrame(result, allowAlpha);
        handoff_.holdForGraphics(std::move(completed));
        if (preparedGraphics_) PostMessageW(window, graphicsReady, 0, 0);
        return;
    }
    commitImage(std::move(completed));
}

bool App::deferGraphicsForPreview() const {
    if (prefs_.cache == CacheMode::Disk || graphicsPreference_ != GraphicsPreference::LowPower ||
        view_.mode != ZoomMode::Fit) return false;
    const auto extension = current_.extension().native();
    return !firstFramePixels_ && jpegExtension(extension);
}

void App::startGraphics(bool diagnostics) {
    const auto monitor = window ? MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST)
                                : MonitorFromPoint(POINT{}, MONITOR_DEFAULTTOPRIMARY);
    if (graphicsPending_ || preparedGraphics_) {
        if (graphicsMonitor_ == monitor) return;
        cancelGraphicsPreparation();
    }
    if (!graphics_) {
        graphics_ = std::make_unique<GraphicsWorker>(window, graphicsReady,
            [](const GraphicsRequest& request, const auto&) {
                return Renderer::createDevice(request.preference, request.monitor, request.diagnostics);
            });
    }
    graphicsPending_ = true;
    graphicsMonitor_ = monitor;
    graphicsRequestedAt_ = Clock::now();
    graphics_->submit({graphicsPreference_, monitor, diagnostics || !smoke_.report.empty()});
}

void App::cancelGraphicsPreparation() {
    if (graphics_) graphics_->cancel();
    graphicsPending_ = false;
    preparedGraphics_.reset();
}

void App::beginDropHover() {
    dropCue_ = true;
    if (!hasImage()) layoutCanvasActions();
    invalidateCanvas();
    if (loading_ || renderer_->ready() || (limitedCpu_ && !viewerParallelPreview()) ||
        graphicsPreference_ != GraphicsPreference::LowPower) return;
    // A valid file drag is already in the viewer. Use the hover time for
    // device initialization only. Input remains untouched until Drop.
    dropHover_ = true;
    try {
        startGraphics();
    } catch (const std::exception&) {
        graphicsPending_ = false;
    }
}

void App::endDropHover() {
    if (std::exchange(dropCue_, false)) {
        if (!hasImage()) layoutCanvasActions();
        invalidateCanvas();
    }
    if (!std::exchange(dropHover_, false)) return;
    if (!loading_ && !fileDialogOpen_ && !renderer_->ready() && !viewerParallelPreview())
        cancelGraphicsPreparation();
}

void App::applyGraphics() {
    if (!graphics_) return;
    if (auto completed = graphics_->take()) {
        graphicsPending_ = false;
        preparedGraphics_ = std::move(completed->second);
    }
    // A nested creation loop may deliver graphicsReady before open(). Keep
    // an empty window on GDI until there is a file to present. startGraphics
    // checks the monitor again before consuming a prewarmed device.
    if (!renderer_ || (!loading_ && current_.empty() &&
        (!IsWindowVisible(window) || viewerParallelPreview()))) return;
    if (!preparedGraphics_) return;
    const bool rendererReady = renderer_->ready();
    const bool monitorChanged = loading_ && !rendererReady &&
        graphicsMonitor_ != MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
    switch (handoff_.graphicsAction({
        .loading = loading_, .ready = rendererReady, .monitorChanged = monitorChanged,
        .deferForPreview = loading_ && !monitorChanged && !handoff_.waiting() && deferGraphicsForPreview(),
        .hoverOrDialog = dropHover_ || fileDialogOpen_})) {
    case GraphicsAction::Restart:
        startGraphics();
        // A second monitor lookup in startGraphics may find the original monitor again.
        if (!preparedGraphics_ || (!handoff_.waiting() && deferGraphicsForPreview())) return;
        break;
    case GraphicsAction::Wait: return;
    case GraphicsAction::Discard: preparedGraphics_.reset(); return;
    case GraphicsAction::Prepare: break;
    }
    auto prepared = std::exchange(preparedGraphics_, std::nullopt);
    const bool ready = renderer_->prepare(std::move(*prepared));
    if (auto waiting = handoff_.takeWaiting())
        commitImage(std::move(*waiting), ready);
}

void App::commitImage(CompletedPreview completed, bool graphicsAvailable) {
    const auto& request = completed.first.decode;
    auto& result = completed.second;
    auto texture = previewCache_.finishValidation(request, result.reused);
    if (thumbnailStrip_) thumbnailStrip_->invalidate(index_);
    const bool reuseTexture = texture.has_value();
    loading_ = false;
    holdBrowseFrame_ = false;
    KillTimer(window, previewRecoveryTimer);
    decodeTime_ = result.elapsed;
    decodeTiming_ = result.timing;
    smokePreviewReused_ = result.reused;
    image_ = std::move(result.image);
    visionPreview_ = result.pixels;
    if (!result.pixels && !reuseTexture) {
        error_ = result.error.empty() ? L"图片读取未完成。" : std::move(result.error);
        archiveProblem_ = result.archiveStatus;
        if (activeArchive_ && archiveNeedsPassword(archiveProblem_) && !archiveScanning_) {
            archivePromptQueued_ = true;
            PostMessageW(window, archivePasswordRequired, 0, 0);
        }
    } else {
        decodedBytes_ = static_cast<size_t>(image_.preview.width) * image_.preview.height * 4;
        if (reuseTexture) {
            renderer_->restoreBitmap(std::move(texture->bitmap));
            navigator_->restoreThumbnail(std::move(texture->thumbnail));
        } else if (graphicsAvailable && renderer_->setImage(*result.pixels)) {
            if (image_.animationFrames < 2 && result.startupFit && firstFramePixels_ == result.startupFit &&
                view_.mode == ZoomMode::Fit && !prefs_.pixels)
                renderer_->setFitImage(*result.startupFit, view_.bounds(canvasSize(), imageSize()));
            else if (image_.photoshopSource == PhotoshopSource::None && quickFitWidth_ &&
                firstFramePixels_ && firstFramePixels_ != result.pixels &&
                view_.mode == ZoomMode::Fit && !prefs_.pixels)
                renderer_->setFitImage(*firstFramePixels_, view_.bounds(canvasSize(), imageSize()));
            navigator_->setThumbnail(*result.pixels);
        } else error_ = L"图形设备暂时无法显示图片。";
        if (hasImage()) {
            if (scanning_ || collectionSize() > 1) {
                previewCache_.displayedRequest = request;
                if (!renderer_->canCacheBitmap() || image_.animationFrames >= 2)
                    previewCache_.displayed = std::move(result.pixels);
            }
        }
    }
    if (compare_.bitmap && hasImage()) {
        if (image_.animationFrames > 1 || image_.pages > 1 || image_.gainMapPending || renderer_->sourcePeakNits() > 0) {
            endCompare();
            showBrowseFeedback(L"对比仅支持单页 SDR 静图");
        }
    }
    // Only a fresh file, folder or archive open can start a chapter. Paging,
    // reloads and leaving a chapter must respect the user's current mode.
    const bool landscapeDesign = image_.photoshopInfo.version && image_.height <= image_.width && !wholeChapter_;
    const bool startChapter = !landscapeDesign && prefs_.defaultWebtoon && offerProgress_ && readingCheckPending_ &&
        !slideshow_ && !compare_.bitmap && !picks_.filtered && !pendingBrowseSteps_ &&
        (scanning_ || collectionSize() > 1) && canStartWebtoon();
    if (hasImage()) {
        if (!startChapter) {
            considerReading(image_, true);
            if (borderless_ && view_.mode == ZoomMode::Cover) fitBorderlessFrame();
        }
    } else {
        if (readingCheckPending_ && reading()) endReading();
        readingCheckPending_ = false;
        preparedGraphics_.reset();
        hideFirstFrame();
        finishBrowseFrame();
        scanAfterFirstFrame();
    }
    diskPreviewHit_ = result.diskHit;
    if (hasImage() && result.diskKey && visionPreview_ && request.diskOptions == configuredDiskCache() &&
        prefs_.cache == CacheMode::Disk && (result.elapsed.count() >= 16 || image_.fileBytes >= 4 * MiB)) {
        auto metadata = std::make_shared<Image>(image_);
        metadata->nativeRows.reset();
        metadata->pngRows.reset();
        metadata->pngViewportRows.reset();
        metadata->ippStillSource.reset();
        pendingDiskPreview_ = DiskCacheWrite{request.diskOptions, std::move(result.diskKey), visionPreview_, std::move(metadata)};
    }
    syncButtons();
    // Present the decoded image before queued toolbar and caption paints.
    if (hasImage() && !presentedMs_ && !liveResize_) UpdateWindow(canvasWindow());
    if (!hasImage()) return;
    resetProgress();
    const auto epoch = progressEpoch_;
    loadReadingProgress(std::exchange(offerProgress_, false), wholeChapter_);
    // A progress prompt can restore either reader or dispatch another open.
    if (startChapter && progressEpoch_ == epoch && !shuttingDown_) {
        if (!reading() && canStartWebtoon()) beginWebtoon(true);
        if (!reading()) considerReading(image_, true);
        else readingCheckPending_ = carryReading_ = false;
    }
    if (std::exchange(retryRotateSaveAfterLoad_, false) && prefs_.autoSaveRotate && view_.turns != 0)
        scheduleRotateSave();
}

} // namespace ippview::viewer
