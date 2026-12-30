#include "app.h"
#include "confirm_removal.h"
#include "native_rows.h"
#include "localization.h"
#include "image_info_window.h"
#include "windows_compat.h"
#include "linear_color.h"
#include <cwctype>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <wincodec.h>

namespace ippview::viewer {

namespace {
std::optional<SourceRevision> readSourceRevision(const SourceRevisionRequest& request,
                                                 const std::atomic<std::uint64_t>& latest) {
    if (latest.load(std::memory_order_relaxed) != request.generation) return {};
    const auto revision = pictureRevision(request.path);
    if (!revision) return {};
    const auto file = fileRevision(request.path);
    if (!file || pictureRevision(request.path) != revision) return {};
    return SourceRevision{*revision, *file};
}

ArchiveStatus extractPicture(const ArchiveExtractRequest& request, const std::atomic<std::uint64_t>& latest) {
    if (!request.entry) return ArchiveStatus::Invalid;
    const auto status = [&] {
        if (latest.load(std::memory_order_relaxed) != request.generation) return ArchiveStatus::Cancelled;
        return archiveUnchanged(*request.entry.archive) ? ArchiveStatus::Ok : ArchiveStatus::Changed;
    };
    const auto canPublish = [&] { return status() == ArchiveStatus::Ok; };
    bool saved = false;
    if (archiveUsesTemp(request.entry.item())) {
        auto temp = request.temp;
        if (!temp) {
            auto [staged, stagedStatus] = stageArchiveImage(request.entry, latest, request.generation);
            if (!staged) return stagedStatus;
            temp = std::move(staged);
        }
        if (const auto current = status(); current != ArchiveStatus::Ok) return current;
        saved = saveArchiveImage(request.target, *temp, request.targetRevision, canPublish, latest, request.generation);
    } else {
        const auto bytes = readArchiveImage(request.entry, latest, request.generation);
        if (!bytes.data) return bytes.status;
        if (const auto current = status(); current != ArchiveStatus::Ok) return current;
        saved = saveArchiveImage(request.target, *bytes.data, request.targetRevision, canPublish);
    }
    if (saved) return ArchiveStatus::Ok;
    const auto current = status();
    return current == ArchiveStatus::Ok ? ArchiveStatus::Invalid : current;
}

bool validDestination(const fs::path& source, const fs::path& target,
                      const std::optional<FileRevision>& revision) {
    std::error_code error;
    return (source.empty() || (!samePath(target.lexically_normal(), source.lexically_normal()) &&
            !fs::equivalent(target, source, error))) && (!revision || fileRevision(target) == revision);
}

bool saveExport(const fs::path& source, const fs::path& target, const PixelBuffer& pixels,
                const std::optional<FileRevision>& targetRevision, const std::function<bool()>& sourceCurrent = {}) {
    if (!validDestination(source, target, targetRevision)) return false;
    return savePicture(target, pixels, PictureFormat::Png, {}, targetRevision.has_value(), 95, [&] {
        return validDestination(source, target, targetRevision) && (!sourceCurrent || sourceCurrent());
    });
}

bool exportSourceCurrent(const FullPictureExport& job) {
    if (job.input.archive) return archiveUnchanged(*job.input.archive.archive);
    if (job.sourceFileRevision) return fileRevision(job.input.path) == job.sourceFileRevision;
    return job.sourceRevision && pictureRevision(job.input.path) == job.sourceRevision;
}

std::optional<PictureFormat> rotateSaveFormat(const fs::path& path) {
    auto extension = path.extension().native();
    for (auto& ch : extension) ch = static_cast<wchar_t>(std::towlower(ch));
    if (extension == L".png") return PictureFormat::Png;
    if (extension == L".jpg" || extension == L".jpeg" || extension == L".jpe" || extension == L".jfif")
        return PictureFormat::Jpeg;
    if (extension == L".bmp") return PictureFormat::Bmp;
    return {};
}
} // namespace

RotateSaveResult saveRotatedPicture(const RotateSaveRequest& job, const std::atomic<std::uint64_t>& latest) {
    struct DoneGuard {
        std::shared_ptr<WinHandle> event;
        ~DoneGuard() { if (event && *event) SetEvent(event->get()); }
    } done{job.doneEvent};
    const auto cancelled = [&] { return latest.load(std::memory_order_relaxed) != job.generation; };
    if (cancelled()) return {RotateSaveStatus::WriteFailed, {}};
    const auto currentFile = [&] {
        return pictureRevision(job.input.path) == job.sourceRevision &&
               (!job.sourceFileRevision || fileRevision(job.input.path) == job.sourceFileRevision);
    };
    if (!currentFile()) return {RotateSaveStatus::SourceChanged, {}};
    auto request = job.input;
    request.generation = job.generation;
    PixelBuffer pixels = readFullPicturePixels(request, latest, {}, PixelAlpha::Straight);
    if ((pixels.width != job.width || pixels.height != job.height || pixels.bgra.empty()) &&
        static_cast<std::uint64_t>(job.width) * job.height <= previewByteLimit / 4) {
        auto decoded = decode(request, latest);
        if (decoded.image.previewOnly()) return {RotateSaveStatus::Unavailable, {}};
        pixels = std::move(decoded.image.preview);
    }
    if (cancelled()) return {RotateSaveStatus::WriteFailed, {}};
    if (!currentFile()) return {RotateSaveStatus::SourceChanged, {}};
    if (pixels.width != job.width || pixels.height != job.height || pixels.bgra.empty())
        return {RotateSaveStatus::Unavailable, {}};
    if (job.orientation.turns) pixels = orientPixels(pixels, job.orientation);
    const auto canPublish = [&] {
        return !cancelled() && (!job.sourceFileRevision || fileRevision(job.input.path) == job.sourceFileRevision);
    };
    if (!savePicture(job.input.path, pixels, job.format, job.sourceRevision, true, 95, canPublish))
        return {currentFile() ? RotateSaveStatus::WriteFailed : RotateSaveStatus::SourceChanged, {}};
    std::optional<SourceRevision> saved;
    if (const auto picture = pictureRevision(job.input.path)) {
        if (const auto file = fileRevision(job.input.path)) saved = SourceRevision{*picture, *file};
    }
    return {RotateSaveStatus::Saved, saved};
}

ExportResult exportFullPicture(const FullPictureExport& job, const std::atomic<std::uint64_t>& latest) {
    const auto cancelled = [&] { return latest.load(std::memory_order_relaxed) != job.generation; };
    if (cancelled()) return ExportResult::WriteFailed;
    if (!exportSourceCurrent(job)) return ExportResult::SourceChanged;
    auto request = job.input;
    request.generation = job.generation;
#ifdef IPPVIEW_JXL
    auto rows = job.nativeRows;
    // An ordinary JXL can fit the decoder's canvas but exceed the full-picture budget.
    // Build its row cache only when a lossless, full-size export actually needs it.
    if (!rows && !job.compressionBytes && job.sourceRevision && !request.archive && !request.page &&
        std::uint64_t{job.width} * job.height > fullPictureByteLimit / 4 &&
        _wcsicmp(request.path.extension().c_str(), L".jxl") == 0) {
        if (const auto revision = fileRevision(request.path))
            rows = makeJxlRows(job.width, job.height, request.autoExif, *revision);
    }
    if (rows && !job.compressionBytes && job.sourceRevision) {
        const auto& view = job.orientation;
        const bool sideways = (view.turns & 1) != 0;
        const unsigned width = sideways ? job.height : job.width, height = sideways ? job.width : job.height;
        RegionRequest region{.path = request.path, .width = job.width, .height = job.height,
                             .fileBytes = job.sourceRevision->bytes, .decoder = RegionDecoder::Rows,
                             .generation = job.generation, .embeddedIcc = request.embeddedIcc, .nativeRows = std::move(rows)};
        const auto bands = [&](unsigned top, unsigned count) {
            const bool reverse = ((view.turns & 2) != 0) != view.flipY;
            const unsigned start = reverse ? height - top - count : top;
            region.region = sideways ? ImageRegion{start, 0, count, job.height} : ImageRegion{0, start, job.width, count};
            region.outputWidth = region.region.width;
            region.outputHeight = region.region.height;
            auto strip = readNativeRegion(region, latest, PixelAlpha::Straight);
            if (view.turns || view.flipX || view.flipY) return orientPixels(strip, view);
            return strip;
        };
        const auto current = [&] {
            return !cancelled() && exportSourceCurrent(job) &&
                   validDestination(request.path, job.target, job.targetRevision);
        };
        if (savePngBands(job.target, width, height, bands, job.targetRevision.has_value(), current))
            return ExportResult::Saved;
        return exportSourceCurrent(job) ? ExportResult::WriteFailed : ExportResult::SourceChanged;
    }
#endif
    PixelBuffer pixels;
    if (job.largeRegion) {
        auto region = *job.largeRegion;
        region.generation = job.generation;
        pixels = readImageRegion(region, latest).pixels;
    } else {
        pixels = readFullPicturePixels(request, latest, job.temp, PixelAlpha::Straight);
    }
    if (!job.largeRegion && (pixels.width != job.width || pixels.height != job.height || pixels.bgra.empty()) &&
        static_cast<std::uint64_t>(job.width) * job.height <= previewByteLimit / 4) {
        // Some formats use the application's own decoder and have no system codec.
        auto decoded = decode(request, latest);
        if (decoded.image.previewOnly()) return ExportResult::FullSizeUnavailable;
        pixels = std::move(decoded.image.preview);
    }
    if (cancelled()) return ExportResult::WriteFailed;
    if (!exportSourceCurrent(job)) return ExportResult::SourceChanged;
    if (pixels.width != job.width || pixels.height != job.height || pixels.bgra.empty())
        return ExportResult::FullSizeUnavailable;
    if (job.orientation.turns || job.orientation.flipX || job.orientation.flipY)
        pixels = orientPixels(pixels, job.orientation);
    const auto current = [&] { return !cancelled() && exportSourceCurrent(job); };
    if (job.compressionBytes) {
        const auto result = saveCompressedPicture(job.target, pixels, job.compressionBytes, current);
        if (result == CompressionResult::Saved) return ExportResult::Saved;
        if (result == CompressionResult::TooSmall) return ExportResult::TooSmall;
    } else if (saveExport(job.input.path, job.target, pixels, job.targetRevision, current)) return ExportResult::Saved;
    return cancelled() || exportSourceCurrent(job) ? ExportResult::WriteFailed : ExportResult::SourceChanged;
}

bool App::showingPreviewNotice() const {
    return prefs_.showImageInfo && image_.previewOnly() && hasImage() && !loading_ && !inWebtoon() &&
           !visionCrop_ && !visionOcrPending_ && !compareSdr_ && browseFeedback_.empty() &&
           !archiveScanning_ && !extractingArchive_;
}

void App::info() {
    if (!hasImage() && error_.empty()) return;
    PictureInfo details;
    details.diagnostic = diagnosticSummary();
    if (!hasImage()) {
        details.name = tr(L"图片加载失败");
        details.file.push_back({L"解码", details.name});
        details.display.push_back({L"预览", tr(L"不可用")});
        showImageInfo(window, details, darkMode_, highContrast_);
        return;
    }
    const auto sourceColor = [&]() -> std::wstring {
        if (renderer_->usingHdrOutput()) return L"HDR · scRGB FP16";
        if (renderer_->usingLinearImage()) return tr(L"广色域 · 线性浮点");
        if (image_.toneMapped || image_.gainMapPending || renderer_->sourcePeakNits() > 0) {
            if (windows10BaselineForced() || !nativeHdrDisplayAvailable) return tr(L"HDR → SDR · 兼容模式");
            if (!hdrRequested_ || compareSdr_) return tr(L"HDR → SDR · 应用已关闭 HDR");
            if (!renderer_->displayColor().hdr) return tr(L"HDR → SDR · 屏幕未启用 HDR");
            if (renderer_->hdrRenderFailed()) return tr(L"HDR → SDR · 浮点输出不可用");
            return tr(L"HDR → SDR · 当前格式或模式受限");
        }
        if (image_.colorManaged) return tr(L"源色彩配置 → sRGB");
        if (!prefs_.embeddedIcc) return tr(L"图片 ICC 已关闭");
        return image_.hasEmbeddedIcc ? tr(L"图片 ICC 转换失败") : tr(L"无可用的图片 ICC");
    }();
    const std::wstring displayColor = renderer_->displayColor().hdr ? tr(L"Windows HDR 已启用") :
        systemDisplayColor_ ? tr(L"由 Windows 高级色彩管理处理") : !prefs_.displayIcc ? tr(L"显示器 ICC 已关闭") :
        displayProfile_.empty() ? tr(L"Windows 未提供可读取的显示器配置") :
        displayProfile_.filename().wstring() + (renderer_->usingDisplayProfile() ? tr(L"（已应用）") : tr(L"（未应用）"));
    const auto dimensions = [](unsigned width, unsigned height) {
        return std::to_wstring(width) + L" × " + std::to_wstring(height) + L" px";
    };
    details.name = current_.empty() ? tr(L"剪贴板图片") :
        activeArchive_ ? current_.filename().native() + L" › " + pictureFilename() : pictureFilename();
    details.path = current_.native();
    if (activeArchive_) {
        details.file.push_back({L"所属压缩包", current_.filename().native()});
        details.file.push_back({L"包内路径", activeArchive_.item().name});
    }
    details.page = page_;
    details.file.push_back({image_.previewOnly() && !image_.scaledOnly ? L"实际像素" : L"尺寸",
                            dimensions(image_.width, image_.height)});
    if (image_.scaledOnly)
        details.file.push_back({L"仅预览", dimensions(image_.preview.width, image_.preview.height)});
    if (image_.photoshopSource != PhotoshopSource::None || image_.rawSource != RawSource::None) {
        details.file.push_back({L"文档尺寸", image_.documentWidth && image_.documentHeight
            ? dimensions(image_.documentWidth, image_.documentHeight) : tr(L"未知")});
        if (image_.photoshopSource != PhotoshopSource::None) {
            details.file.push_back({L"像素来源", tr(image_.photoshopSource == PhotoshopSource::Composite ? L"合成图" :
                image_.photoshopSource == PhotoshopSource::Layers ? L"栅格图层" : L"文档缩略图")});
            const auto& info = image_.photoshopInfo;
            const auto mode = [id = info.mode]() -> const wchar_t* {
                switch (id) {
                case 0: return tr(L"位图");
                case 1: return tr(L"灰度");
                case 2: return tr(L"索引色");
                case 3: return L"RGB";
                case 4: return L"CMYK";
                case 7: return tr(L"多通道");
                case 8: return tr(L"双色调");
                case 9: return L"Lab";
                default: return tr(L"未知");
                }
            }();
            details.file.push_back({L"文档颜色", std::wstring(mode) + L" · " + std::to_wstring(info.bits) +
                L" bit × " + std::to_wstring(info.channels)});
            details.file.push_back({L"图层记录", std::to_wstring(info.layers)});
            constexpr const wchar_t* compressions[]{L"Raw", L"RLE (PackBits)", L"ZIP", L"ZIP + Prediction"};
            if (info.compression < std::size(compressions))
                details.file.push_back({L"合成图压缩", compressions[info.compression]});
            if (info.dpiX && info.dpiY)
                details.file.push_back({L"文档分辨率", std::to_wstring(info.dpiX) + L" × " +
                    std::to_wstring(info.dpiY) + L" ppi"});
        } else {
            details.file.push_back({L"RAW 请求", tr(!activeArchive_ && prefs_.rawFull ? L"请求完整解码" : L"优先内嵌预览")});
            details.file.push_back({L"RAW 来源", tr(image_.rawSource == RawSource::Embedded ? L"相机内嵌预览" :
                image_.rawSource == RawSource::Full ? L"传感器完整解码" : L"来源未核实，仅供预览")});
        }
    }
    if (!current_.empty()) {
        auto format = fs::path(activeArchive_ ? archiveSaveName(pictureFilename()) : pictureFilename()).extension().native();
        if (!format.empty()) {
            format.erase(0, 1);
            for (auto& ch : format) ch = static_cast<wchar_t>(std::towupper(ch));
            details.file.push_back({L"格式", std::move(format)});
        }
        details.file.push_back({L"大小", fileSize(image_.fileBytes)});
    }
    if (!image_.detectedExtension.empty())
        details.file.push_back({L"实际格式与扩展名不符", image_.detectedExtension});
    details.display = {
        {L"解码", tr(image_.backend.c_str())},
        {L"预览", dimensions(image_.preview.width, image_.preview.height)},
        {L"渲染", renderer_->usesWarp() ? std::wstring(tr(L"WARP 软件渲染")) : renderer_->adapter()},
        {L"图片色彩", sourceColor + (!image_.colorManaged && prefs_.srgbFallback ? tr(L" · 假定 sRGB") : L""),
            renderer_->usingHdrOutput() || renderer_->usingLinearImage() || image_.colorManaged
                ? ImageInfoRow::Tag::Accent : ImageInfoRow::Tag::Muted},
        {L"显示器色彩", displayColor, renderer_->displayColor().hdr || systemDisplayColor_ || renderer_->usingDisplayProfile()
                ? ImageInfoRow::Tag::Accent : ImageInfoRow::Tag::Muted}
    };
    showImageInfo(window, details, darkMode_, highContrast_);
}

void App::save() {
    if (!hasSourceFile() && !canExtractArchiveItem()) return;
    const auto source = current_;
    const auto entry = activeArchive_;
    std::wstring buffer(32768, L'\0');
    const auto name = entry ? archiveSaveName(entry.item().name) : pictureFilename();
    const auto directory = source.parent_path();
    std::copy_n(name.begin(), std::min(name.size(), buffer.size() - 1), buffer.begin());
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = window;
    dialog.lpstrTitle = tr(entry ? L"提取原图…" : L"保存原文件副本");
    dialog.lpstrInitialDir = directory.c_str();
    std::wstring filter;
    std::wstring defExt;
    const auto extension = fs::path(name).extension().native();
    if (extension.size() > 1 && extension.front() == L'.') {
        defExt = extension.substr(1);
        std::wstring label = defExt;
        for (auto& ch : label) ch = static_cast<wchar_t>(std::towupper(ch));
        filter += label + L" (*" + extension + L")";
        filter.push_back(L'\0');
        filter += L"*" + extension;
        filter.push_back(L'\0');
    }
    filter += tr(L"所有文件");
    filter += L" (*.*)";
    filter.push_back(L'\0');
    filter += L"*.*";
    filter.push_back(L'\0');
    filter.push_back(L'\0');
    dialog.lpstrFilter = filter.c_str();
    if (!defExt.empty()) dialog.lpstrDefExt = defExt.c_str();
    dialog.lpstrFile = buffer.data();
    dialog.nMaxFile = static_cast<DWORD>(buffer.size());
    dialog.Flags = OFN_PATHMUSTEXIST | OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR;
    std::optional<FileRevision> targetRevision;
    const auto target = entry ? askProtectedSavePath(dialog, directory / name, darkMode_, highContrast_, targetRevision) :
        askSavePath(dialog, directory / name, darkMode_, highContrast_);
    if (!target) return;
    if (!entry) {
        if (copyOriginalPicture(source, *target)) showBrowseFeedback(L"已保存副本");
        else warn(L"无法保存副本。请检查目标位置是否可写。");
        return;
    }
    std::error_code error;
    if (samePath(target->lexically_normal(), entry.archive->path) || fs::equivalent(*target, entry.archive->path, error)) {
        warn(L"请选择与压缩包不同的保存位置。");
        return;
    }
    try {
        if (!archiveExtractWorker_) archiveExtractWorker_ =
            std::make_unique<ArchiveExtractWorker>(window, archiveExtracted, extractPicture);
        archiveExtractWorker_->submit({entry, *target, activeArchive_ == entry ? image_.archiveTemp : nullptr, targetRevision});
        extractingArchive_ = true;
        invalidateBar();
    } catch (const std::exception&) {
        warn(L"无法保存副本。请检查目标位置是否可写。");
    }
}

void App::applyArchiveExtract() {
    auto result = archiveExtractWorker_->take();
    if (!result) return;
    extractingArchive_ = false;
    if (result->second == ArchiveStatus::Ok) showBrowseFeedback(L"原图已提取");
    else if (result->second != ArchiveStatus::Cancelled)
        MessageBoxW(window, tr(result->second == ArchiveStatus::Invalid ?
            L"无法提取原图。请检查压缩包和目标位置。" : archiveStatusMessage(result->second)), appName, MB_ICONWARNING);
    invalidateBar();
}

void App::copy() {
    if (!hasSourceFile()) return;
    const size_t bytes = (current_.native().size() + 2) * sizeof(wchar_t);
    HGLOBAL block = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DROPFILES) + bytes);
    if (!block) return;
    auto* header = static_cast<DROPFILES*>(GlobalLock(block));
    if (!header) {
        GlobalFree(block);
        return;
    }
    header->pFiles = sizeof(DROPFILES);
    header->fWide = TRUE;
    std::copy(current_.native().begin(), current_.native().end(), reinterpret_cast<wchar_t*>(header + 1));
    GlobalUnlock(block);
    if (OpenClipboard(window)) {
        if (EmptyClipboard() && SetClipboardData(CF_HDROP, block)) block = nullptr;
        CloseClipboard();
    }
    if (block) GlobalFree(block);
}

void App::paste() {
    auto pasted = readClipboardPicture(window);
    if (!pasted.paths.empty()) {
        drop(std::move(pasted.paths));
        return;
    }
    if (pasted.pixels.bgra.empty()) {
        MessageBoxW(window, tr(L"剪贴板里没有可打开的图片，或位图超过 64 MiB。"), appName, MB_ICONINFORMATION);
        return;
    }
    compareSdr(0);
    resetSourceRevision();
    flushProgress();
    resetProgress();
    if (inWebtoon()) leaveWebtoon(false);
    skipAutoReading_ = false;
    dismissReadingHint();
    releaseReadingScrollbar();
    stopReadingScroll();
    beforeReading_.reset();
    readingLocked_ = false;
    clipboardSource_.reset();
    carryReading_ = false;
    readingCheckPending_ = true;
    resizeZoomStart_.reset();
    cancelQueuedBrowse();
    awaitingBrowseFrame_ = false;
    browseReadyAt_ = 0;
    stopAnimation();
    cancelPreviewWork();
    if (cachedPngWorker_) cachedPngWorker_->cancel();
    handoff_.clearWaiting();
    quickFitPreview_.reset();
    preparedGraphics_.reset();
    hideFirstFrame();
    folders_->cancel();
    clearSourceCaches();
    cancelArchiveScan();
    activeArchive_ = {};
    current_.clear();
    folder_.clear();
    picks_.restore(files_);
    files_.clear();
    thumbnailStrip_->reset();
    index_ = page_ = 0;
    loading_ = scanning_ = selectingFolder_ = folderScanDeferred_ = false;
    error_.clear();
    presentedMs_ = 1;
    clearVision();
    image_ = {};
    image_.width = pasted.pixels.width;
    image_.height = pasted.pixels.height;
    image_.preview = {image_.width, image_.height, {}};
    image_.backend = L"Windows 剪贴板";
    for (size_t i = 3; i < pasted.pixels.bgra.size(); i += 4) {
        if (pasted.pixels.bgra[i] != 255) { image_.alpha = true; break; }
    }
    decodedBytes_ = pasted.pixels.bgra.size();
    resetImageView();
    const auto maxSide = std::min(renderer_->bitmapLimit(), 8192u);
    if (maxSide && (pasted.pixels.width > maxSide || pasted.pixels.height > maxSide)) try {
        auto source = std::make_shared<PixelBuffer>(std::move(pasted.pixels));
        const auto [width, height] = previewSize(image_.width, image_.height, std::min(maxSide, 2560u), std::min(maxSide, 1440u));
        RegionRequest preview{};
        preview.width = image_.width;
        preview.height = image_.height;
        preview.region = {0, 0, image_.width, image_.height};
        preview.decoder = RegionDecoder::Memory;
        preview.outputWidth = width;
        preview.outputHeight = height;
        preview.memorySource = source;
        pasted.pixels = readImageRegion(preview, std::atomic<std::uint64_t>{0}).pixels;
        if (!pasted.pixels.bgra.empty()) {
            clipboardSource_ = std::move(source);
            image_.regionDecoder = RegionDecoder::Memory;
            image_.preview.width = width;
            image_.preview.height = height;
        }
    } catch (const std::bad_alloc&) {
        pasted.pixels = {};
    }
    if (!pasted.pixels.bgra.empty() && renderer_->setImage(pasted.pixels)) {
        navigator_->setThumbnail(pasted.pixels);
        visionPreview_ = std::make_shared<PixelBuffer>(std::move(pasted.pixels));
        scheduleVision();
        considerReading(image_, true);
    } else {
        readingCheckPending_ = false;
        clipboardSource_.reset();
        renderer_->clearImage();
        error_ = L"图形设备暂时无法显示剪贴板图片。";
    }
    syncButtons();
}

PixelBuffer App::snapshot() const {
    if (!hasImage()) return {};
    if (clipboardSource_) return orientPixels(*clipboardSource_, view_);
    if (image_.animationFrames < 2 && previewCache_.displayed) return orientPixels(*previewCache_.displayed, view_);
    auto pixels = renderer_->snapshot();
    if (view_.turns || view_.flipX || view_.flipY) return orientPixels(pixels, view_);
    return pixels;
}

void App::editPicture() {
    if (!hasImage() || editor_.activate()) return;
    try {
        EditorInput input;
        input.pixels = snapshot();
        input.orientation = view_;
        input.width = image_.width;
        input.height = image_.height;
        input.dark = darkMode_;
        input.highContrast = highContrast_;
        input.decode = currentRequest();
        input.decode.ippStillSingleFrame = image_.ippStillSingleFrame();
        input.decode.verifiedArchiveData = image_.archiveData;
        if (activeArchive_) input.sourceName = archiveSaveName(activeArchive_.item().name);
        input.previewOnly = image_.previewOnly();
        input.allowDecode = !input.previewOnly && (hasSourceFile() || activeArchive_) && image_.animationFrames < 2;
        input.allowOverwrite = hasSourceFile() && input.allowDecode && image_.pages < 2 && image_.animation == AnimationFormat::None;
        if (hasSourceFile()) input.revision = PictureRevision{image_.fileBytes, image_.modified};
        if (editor_.open(window, std::move(input), [this](const fs::path& saved) {
                if (!current_.empty() && samePath(current_, saved)) open(current_, {.buildFolder = false, .page = page_});
            })) return;
    } catch (const std::bad_alloc&) {
        warn(L"可用内存不足，无法完成编辑操作。");
        return;
    }
    warn(L"无法打开图片编辑器。");
}

FullPictureExport App::preparePictureExport() const {
    auto request = currentRequest();
    request.maxWidth = image_.width;
    request.maxHeight = image_.height;
    request.advancedColor = request.diskCache = request.cachePngRows = request.retainJxlRows = false;
    request.allowArchiveTemp = static_cast<bool>(activeArchive_);
    request.ippStillSingleFrame = image_.ippStillSingleFrame();
    request.verifiedArchiveData = image_.archiveData;
    return {.input = std::move(request), .temp = image_.archiveTemp,
            .nativeRows = image_.rawSource == RawSource::None ? image_.nativeRows : nullptr,
            .sourceRevision = activeArchive_ ? std::nullopt : std::optional(PictureRevision{image_.fileBytes, image_.modified}),
            .sourceFileRevision = image_.ippStillRevision, .orientation = view_, .width = image_.width, .height = image_.height};
}

void App::compressPicture() try {
    auto job = preparePictureExport();
    const auto bytes = image_.fileBytes;
    const auto percent = prefs_.compressionPercent;
    // Compute floor(bytes * percent / 100) without overflowing on large files.
    job.compressionBytes = percent ? bytes / 100 * percent + bytes % 100 * percent / 100 : bytes - 1;
    if (prefs_.compressionLimitKiB)
        job.compressionBytes = std::min(job.compressionBytes, std::uint64_t{prefs_.compressionLimitKiB} * 1024);
    if (!job.compressionBytes) {
        warn(L"目标体积太小，请调高压缩比例或大小上限。");
        return;
    }
    // Large posters are sampled from the full source within the region budget.
    if (std::uint64_t{job.width} * job.height > fullPictureByteLimit / 4) {
        auto region = regionRequest({0, 0, job.width, job.height});
        if (region.decoder == RegionDecoder::None) {
            warn(L"无法按原图读取，未生成压缩副本。");
            return;
        }
        const auto [w, h] = previewSize(job.width, job.height, 65535, 65535);
        job.width = region.outputWidth = w;
        job.height = region.outputHeight = h;
        job.largeRegion = std::move(region);
    }

    const auto directory = current_.parent_path();
    const auto name = fs::path(archiveSaveName(pictureFilename())).stem().native() + L" - IppView.jpg";
    std::wstring target(32768, L'\0');
    std::copy_n(name.begin(), std::min(name.size(), target.size() - 1), target.begin());
    OPENFILENAMEW dialog{sizeof(dialog)};
    dialog.hwndOwner = window;
    dialog.lpstrTitle = tr(L"压缩图片");
    dialog.lpstrInitialDir = directory.c_str();
    dialog.lpstrFilter = translateLiteral(L"JPEG 图片 (*.jpg;*.jpeg)\0*.jpg;*.jpeg\0").data();
    dialog.lpstrDefExt = L"jpg";
    dialog.lpstrFile = target.data();
    dialog.nMaxFile = static_cast<DWORD>(target.size());
    dialog.Flags = OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    const auto path = askSavePath(dialog, directory / name, darkMode_, highContrast_);
    if (!path) return;
    const auto ext = path->extension();
    if ((_wcsicmp(ext.c_str(), L".jpg") && _wcsicmp(ext.c_str(), L".jpeg")) ||
        GetFileAttributesW(path->c_str()) != INVALID_FILE_ATTRIBUTES || samePath(*path, job.input.path)) {
        warn(L"请选择新的 .jpg 或 .jpeg 文件名，压缩不会覆盖已有文件。");
        return;
    }
    auto message = path->filename().native() + L"\n" + fileSize(bytes) + L" → " +
                   tr(L"最多 ") + fileSize(job.compressionBytes) + L"\n\n" +
                   tr(L"另存为 JPEG，必要时缩小尺寸。透明区域将填充白色，原文件保持不变。");
    if (job.largeRegion) message += L"\n" + std::wstring(tr(L"大图采样尺寸上限 ")) +
        std::to_wstring(job.width) + L" × " + std::to_wstring(job.height);
    if (MessageBoxW(window, message.c_str(), dialog.lpstrTitle, MB_YESNO | MB_ICONINFORMATION) != IDYES) return;
    job.target = *path;
    exportWorker_ = std::make_unique<ExportWorker>(window, exportFinished, exportFullPicture);
    exportWorker_->submit(std::move(job));
    showBrowseFeedback(L"正在压缩图片…");
} catch (const std::exception&) {
    exportWorker_.reset();
    warn(L"无法压缩图片，请检查可用内存和保存位置。");
}

void App::outputPicture(Command id) {
    if (!hasImage()) return;
    const bool exporting = id == ExportPicture || id == ExportFrame;
    if (exporting && exportWorker_) return;
    auto pixels = snapshot();
    if (pixels.bgra.empty()) {
        warn(L"暂时无法读取当前画面。");
        return;
    }
    if (id == CopyPicture) {
        if (!copyPicture(window, pixels))
            warn(L"无法写入剪贴板。");
        return;
    }
    if (id == PrintPicture) {
        const std::wstring name = current_.empty() ? tr(L"IppView 剪贴板图片") : current_.filename().native();
        if (printPicture(window, std::move(pixels), name.c_str()) == PrintResult::Failed)
            warn(L"无法打印当前图片。");
        return;
    }
    if (id == DesktopPicture) {
        const auto cache = configPath_.parent_path();
        std::error_code error;
        fs::create_directories(cache, error);
        const auto path = cache / L"wallpaper.png";
        if (error || (!current_.empty() && samePath(current_, path)) ||
            !savePicture(path, pixels) || !setDesktopPicture(path, prefs_.wallpaperFit))
            warn(L"无法设置桌面壁纸。");
        return;
    }
    std::wstring target(32768, L'\0');
    const bool frame = id == ExportFrame;
    const auto source = current_;
    const bool sideways = view_.turns % 2 != 0;
    const bool reduced = pixels.width != (sideways ? image_.height : image_.width) ||
                         pixels.height != (sideways ? image_.width : image_.height);
    std::optional<FullPictureExport> full;
    const bool preserveHeifAlpha = image_.alpha && image_.regionDecoder == RegionDecoder::IppStill;
    if (!image_.previewOnly() && (reduced || preserveHeifAlpha) && !frame && image_.animationFrames < 2 && !source.empty()) {
        full = preparePictureExport();
    }
    const bool previewOnly = image_.previewOnly() || (reduced && !full);
    const auto basename = activeArchive_ ? fs::path(archiveSaveName(pictureFilename())).stem().native() : current_.stem().native();
    const std::wstring name = (current_.empty() ? tr(L"剪贴板图片") : basename) +
        (frame ? tr(L" - 第 ") + std::to_wstring(animationIndex_ + 1) + tr(L" 帧.png") : L" - IppView.png");
    const auto directory = current_.parent_path();
    std::copy_n(name.begin(), std::min(name.size(), target.size() - 1), target.begin());
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = window;
    dialog.lpstrTitle = frame ? tr(L"保存当前帧") : tr(L"导出当前图像");
    dialog.lpstrInitialDir = directory.empty() ? nullptr : directory.c_str();
    dialog.lpstrFilter = translateLiteral(L"PNG 图片 (*.png)\0*.png\0").data();
    dialog.lpstrDefExt = L"png";
    dialog.lpstrFile = target.data();
    dialog.nMaxFile = static_cast<DWORD>(target.size());
    dialog.Flags = OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    const auto path = askSavePath(dialog, directory / name, darkMode_, highContrast_);
    if (!path) return;
    if (_wcsicmp(path->extension().c_str(), L".png") != 0) {
        warn(L"请使用 .png 文件名。");
        return;
    }
    const auto targetRevision = fileRevision(*path);
    const auto width = full ? (sideways ? full->height : full->width) : pixels.width;
    const auto height = full ? (sideways ? full->width : full->height) : pixels.height;
    auto warning = path->filename().native() + L"\n";
    if (previewOnly) warning += std::wstring(tr(L"仅预览")) + L" · ";
    warning += pictureOutputSummary(width, height, PictureFormat::Png, full ? nullptr : &pixels) + L"\n\n";
    warning += tr(targetRevision ? L"目标文件已存在。替换它？" : L"继续保存？");
    if (MessageBoxW(window, warning.c_str(), dialog.lpstrTitle,
                    MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) return;
    if (full) {
        try {
            full->target = *path;
            full->targetRevision = targetRevision;
            full->preview = std::move(pixels);
            exportWorker_ = std::make_unique<ExportWorker>(window, exportFinished, exportFullPicture);
            exportWorker_->submit(std::move(*full));
            return;
        } catch (const std::exception&) {
            exportWorker_.reset();
        }
    } else if (saveExport(source, *path, pixels, targetRevision)) return;
    warn(L"无法导出 PNG。请选择可写的位置和不同于原文件的文件名。");
}

bool App::confirmPreviewExport(const PixelBuffer& pixels) {
    const auto message = std::wstring(tr(L"无法读取完整分辨率。要按以下预览尺寸导出 PNG 吗？")) +
        L"\n\n" + pictureOutputSummary(pixels.width, pixels.height, PictureFormat::Png, &pixels);
    return MessageBoxW(window, message.c_str(), tr(L"导出当前图像"),
                       MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2) == IDYES;
}

void App::applyPictureExport() {
    if (!exportWorker_) return;
    auto completed = exportWorker_->take();
    if (!completed) return;
    exportWorker_.reset();
    const auto& [job, result] = *completed;
    if (result == ExportResult::Saved) {
        if (job.compressionBytes) {
            const auto saved = pictureRevision(job.target);
            const auto message = std::wstring(tr(L"已保存压缩副本")) + (saved ? L" · " + fileSize(saved->bytes) : L"");
            showBrowseFeedback(message.c_str());
        }
        return;
    }
    if (result == ExportResult::SourceChanged) {
        warn(L"源图像已更改。请重新打开图片后再导出。");
        return;
    }
    if (job.compressionBytes) {
        if (result == ExportResult::TooSmall) warn(L"目标体积太小，请调高压缩比例或大小上限。");
        else if (result == ExportResult::FullSizeUnavailable) warn(L"无法按原图读取，未生成压缩副本。");
        else warn(L"无法压缩图片，请检查可用内存和保存位置。");
        return;
    }
    if (result == ExportResult::FullSizeUnavailable) {
        if (!confirmPreviewExport(job.preview)) return;
        if (saveExport(job.input.path, job.target, job.preview, job.targetRevision, [&] { return exportSourceCurrent(job); }))
            return;
        if (!exportSourceCurrent(job)) {
            warn(L"源图像已更改。请重新打开图片后再导出。");
            return;
        }
    }
    warn(L"无法导出 PNG。请选择可写的位置和不同于原文件的文件名。");
}

void App::scheduleRotateSave() {
    if (!prefs_.autoSaveRotate) return;
    if (view_.turns == 0) {
        cancelPendingRotateSave();
        retryRotateSaveAfterLoad_ = false;
        return;
    }
    const auto format = hasSourceFile() ? rotateSaveFormat(current_) : std::nullopt;
    const bool eligible = format && !inWebtoon() && !compareActive() && !loading_ && !image_.previewOnly() &&
                          image_.pages < 2 && image_.animationFrames < 2 &&
                          image_.animation == AnimationFormat::None && image_.detectedExtension.empty();
    if (!eligible) {
        cancelPendingRotateSave();
        showBrowseFeedback(L"当前格式不支持旋转后自动保存");
        return;
    }
    const bool activeForCurrent = (rotateSaveInFlight_ && samePath(rotateSaveActivePath_, current_)) ||
        std::ranges::any_of(rotateSaveQueue_, [&](const auto& item) { return samePath(item.input.path, current_); });
    if (activeForCurrent) {
        retryRotateSaveAfterLoad_ = true;
        return;
    }
    if (pendingRotateSave_ && samePath(pendingRotateSave_->input.path, current_)) {
        pendingRotateSave_->orientation.turns = view_.turns;
        SetTimer(window, rotateSaveTimer, 400, nullptr);
        return;
    }
    auto request = currentRequest();
    request.maxWidth = image_.width;
    request.maxHeight = image_.height;
    request.advancedColor = request.diskCache = request.cachePngRows = request.retainJxlRows = false;
    request.allowArchiveTemp = false;
    request.ippStillSingleFrame = image_.ippStillSingleFrame();
    pendingRotateSave_ = RotateSaveRequest{
        .input = std::move(request),
        .format = *format,
        .sourceRevision = PictureRevision{image_.fileBytes, image_.modified},
        .sourceFileRevision = fileRevision(current_),
        .orientation = View{.turns = view_.turns},
        .width = image_.width,
        .height = image_.height,
    };
    SetTimer(window, rotateSaveTimer, 400, nullptr);
}

void App::cancelPendingRotateSave() {
    KillTimer(window, rotateSaveTimer);
    pendingRotateSave_.reset();
}

void App::flushRotateSave() {
    KillTimer(window, rotateSaveTimer);
    if (!pendingRotateSave_) return;
    auto job = std::move(*pendingRotateSave_);
    pendingRotateSave_.reset();
    previewCache_.forgetFile(job.input.path);
    std::erase_if(rotateSaveQueue_, [&](const auto& item) {
        return samePath(item.input.path, job.input.path);
    });
    rotateSaveQueue_.push_back(std::move(job));
    submitNextRotateSave();
}

void App::submitNextRotateSave() {
    if (rotateSaveInFlight_ || rotateSaveQueue_.empty()) return;
    try {
        if (!rotateSaveWorker_)
            rotateSaveWorker_ = std::make_unique<RotateSaveWorker>(window, rotateSaved, saveRotatedPicture);
        auto job = std::move(rotateSaveQueue_.front());
        rotateSaveQueue_.pop_front();
        auto event = std::make_shared<WinHandle>(takeHandle(CreateEventW(nullptr, TRUE, FALSE, nullptr)));
        rotateSaveDone_ = event;
        job.doneEvent = std::move(event);
        rotateSaveActivePath_ = job.input.path;
        rotateSaveInFlight_ = true;
        if (samePath(rotateSaveActivePath_, current_)) showBrowseFeedback(L"正在保存旋转…");
        rotateSaveWorker_->submit(std::move(job));
    } catch (const std::exception&) {
        rotateSaveInFlight_ = false;
        rotateSaveDone_.reset();
        rotateSaveActivePath_.clear();
        showBrowseFeedback(L"无法自动保存旋转，请检查写入权限");
    }
}

void App::applyRotateSave() {
    if (!rotateSaveWorker_) return;
    auto completed = rotateSaveWorker_->take();
    if (!completed) return;
    rotateSaveInFlight_ = false;
    rotateSaveDone_.reset();
    rotateSaveActivePath_.clear();
    const auto& [job, result] = *completed;
    previewCache_.forgetFile(job.input.path);
    if (samePath(job.input.path, current_) && !activeArchive_ && !inWebtoon()) {
        if (result.status == RotateSaveStatus::Saved) {
            view_.turns = (view_.turns - job.orientation.turns + 4) % 4;
            retryRotateSaveAfterLoad_ = prefs_.autoSaveRotate && view_.turns != 0;
            open(current_, {.buildFolder = false, .page = page_, .preserveView = true, .skipAutoReading = true});
            if (result.savedRevision) sourceRevision_ = result.savedRevision;
            showBrowseFeedback(L"已自动保存旋转");
        } else {
            retryRotateSaveAfterLoad_ = false;
            showBrowseFeedback(result.status == RotateSaveStatus::SourceChanged ? L"原文件已更改，未自动保存旋转" :
                result.status == RotateSaveStatus::Unavailable ? L"无法读取原图，未自动保存旋转" :
                L"无法自动保存旋转，请检查写入权限");
        }
    }
    submitNextRotateSave();
}

void App::drainRotateSaves() {
    KillTimer(window, rotateSaveTimer);
    if (pendingRotateSave_) {
        auto job = std::move(*pendingRotateSave_);
        pendingRotateSave_.reset();
        previewCache_.forgetFile(job.input.path);
        std::erase_if(rotateSaveQueue_, [&](const auto& item) {
            return samePath(item.input.path, job.input.path);
        });
        rotateSaveQueue_.push_back(std::move(job));
    }
    if (rotateSaveInFlight_) {
        if (rotateSaveDone_ && *rotateSaveDone_) WaitForSingleObject(rotateSaveDone_->get(), 5000);
        if (rotateSaveWorker_) (void)rotateSaveWorker_->take();
        rotateSaveInFlight_ = false;
        rotateSaveDone_.reset();
        rotateSaveActivePath_.clear();
    }
    while (!rotateSaveQueue_.empty()) {
        auto job = std::move(rotateSaveQueue_.front());
        rotateSaveQueue_.pop_front();
        previewCache_.forgetFile(job.input.path);
        std::atomic<std::uint64_t> active{0};
        job.generation = 0;
        job.doneEvent.reset();
        (void)saveRotatedPicture(job, active);
    }
}

void App::prepareFileChange() {
    flushProgress();
    resetProgress();
    resetSourceRevision();
    resetLivePhoto();
    layoutReadingHint();
    cancelQueuedBrowse();
    stopAnimation();
    animationWorker_.reset();
    clearSourceCaches();
    if (details_) ippStillDetailStats_.staleDiscarded += details_->discardedResults();
    details_.reset();
    pngCache_.reset();
    image_.pngRows.reset();
    image_.pngViewportRows.reset();
    image_.ippStillSource.reset();
    cancelPreviewWork();
    folders_->cancel();
    scanning_ = selectingFolder_ = folderScanDeferred_ = false;
}

void App::resetSourceRevision() {
    if (sourceRevisionWorker_ && sourceRevisionPending_) sourceRevisionWorker_->cancel();
    sourceRevisionPending_ = false;
    sourceRevision_.reset();
    pendingSourceRevision_.reset();
}

void App::checkSourceRevision() {
    if (sourceRevisionPending_ || liveResize_ || loading_ || current_.empty() || activeArchive_ || inWebtoon() ||
        selectingFolder_ || archiveScanning_ || IsIconic(window)) return;
    if (!sourceRevisionWorker_) {
        try {
            sourceRevisionWorker_ = std::make_unique<SourceRevisionWorker>(window, sourceRevisionReady, readSourceRevision);
        } catch (const std::exception&) {
            return;
        }
    }
    sourceRevisionWorker_->submit({current_});
    sourceRevisionPending_ = true;
}

void App::applySourceRevision() {
    auto completed = sourceRevisionWorker_->take();
    if (!completed) return;
    sourceRevisionPending_ = false;
    const auto& [request, revision] = *completed;
    if (liveResize_ || loading_ || activeArchive_ || inWebtoon() || selectingFolder_ || archiveScanning_ ||
        !samePath(request.path, current_)) return;
    const PictureRevision displayed{image_.fileBytes, image_.modified};
    const bool matchesDisplayed = revision && revision->picture == displayed &&
        (!image_.ippStillRevision || revision->file == *image_.ippStillRevision);
    if (!revision || (matchesDisplayed && (!sourceRevision_ || *sourceRevision_ == *revision))) {
        if (revision) sourceRevision_ = revision;
        pendingSourceRevision_.reset();
        return;
    }
    // Editors may truncate or remove the old file while writing a replacement.
    if (std::exchange(pendingSourceRevision_, revision) != revision) return;
    auto source = current_;
    previewCache_.forget(currentRequest());
    open(std::move(source), {.buildFolder = false, .page = page_, .preserveView = true, .skipAutoReading = true});
    sourceRevision_ = revision;
}

void App::warn(const wchar_t* message) const {
    MessageBoxW(window, tr(message), appName, MB_ICONWARNING);
}

void App::reportFileError(std::wstring_view message, DWORD error) {
    wchar_t* description = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                   nullptr, error, 0, reinterpret_cast<wchar_t*>(&description), 0, nullptr);
    std::wstring text(message);
    if (description) text += std::wstring(L"\n\n") + description;
    if (description) LocalFree(description);
    MessageBoxW(window, text.c_str(), appName, MB_ICONWARNING);
}

void App::renamePicture() {
    if (!hasSourceFile()) return;
    const auto source = current_;
    const auto name = askImageName(window, source, darkMode_, highContrast_);
    if (!name || *name == source.filename().native()) return;
    const auto target = source.parent_path() / *name;
    if (!isImagePath(target)) {
        warn(L"请保留原扩展名，或使用 IppView 支持的图片扩展名。");
        return;
    }
    const DWORD attributes = GetFileAttributesW(source.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY)) {
        reportFileError(tr(L"找不到要重命名的图片文件。"), attributes == INVALID_FILE_ATTRIBUTES ? GetLastError() : ERROR_DIRECTORY);
        return;
    }
    drainRotateSaves();
    const bool resumeScan = scanning_ && !selectingFolder_;
    prepareFileChange();
    const bool renamed = MoveFileExW(source.c_str(), target.c_str(), 0) != FALSE;
    const DWORD error = renamed ? ERROR_SUCCESS : GetLastError();
    if (renamed) {
        const auto update = [&](Paths& paths) {
            for (auto& path : paths) if (samePath(path, source)) path = target;
        };
        update(files_);
        update(picks_.allFiles);
        const auto it = picks_.items.find(PickKey{source, {}});
        if (it != picks_.items.end()) {
            auto node = picks_.items.extract(it);
            node.value().path = target;
            if (const auto revision = fileRevision(target)) {
                const auto& old = node.value().revision;
                if (revision->id == old.id && revision->volume == old.volume &&
                    revision->bytes == old.bytes && revision->modified == old.modified)
                    node.value().revision = *revision;
            }
            picks_.items.insert(std::move(node));
        }
        thumbnailStrip_->reset();
    }
    if (resumeScan || (renamed && !folder_.empty())) scanning_ = folderScanDeferred_ = true;
    open(renamed ? target : source, {.buildFolder = false, .page = page_, .preserveView = true});
    if (!renamed) reportFileError(tr(L"无法重命名图片。"), error);
}

void App::removePicture() {
    if (!hasSourceFile()) return;
    const auto source = current_;
    const std::wstring name = source.filename().native();
    const bool permanent = prefs_.permanentDelete;
    if (prefs_.confirmDelete || permanent) {
        const auto prompt = tr(L"删除「") + name + tr(L"」？\n\n") +
            tr(permanent ? L"所选方式为永久删除。" : L"所选方式为移到回收站。");
        if (!confirmRemoval(window, darkMode_, highContrast_, tr(L"删除图片"), prompt.c_str(),
                            tr(permanent ? L"继续" : L"移到回收站"))) return;
        if (permanent) {
            const auto warning = tr(L"永久删除「") + name + tr(L"」后无法从回收站恢复。仍要删除吗？");
            if (!confirmRemoval(window, darkMode_, highContrast_, tr(L"永久删除"), warning.c_str(),
                                tr(L"永久删除"))) return;
        }
        // A modal dialog pumps messages and may outlive the displayed picture.
        if (shuttingDown_ || !hasSourceFile() || current_ != source || prefs_.permanentDelete != permanent) return;
    }
    const DWORD sourceAttributes = GetFileAttributesW(source.c_str());
    if (sourceAttributes == INVALID_FILE_ATTRIBUTES || (sourceAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
        reportFileError(tr(L"找不到要删除的图片文件。"), sourceAttributes == INVALID_FILE_ATTRIBUTES ? GetLastError() : ERROR_DIRECTORY);
        return;
    }
    if (pendingRotateSave_ && samePath(pendingRotateSave_->input.path, source)) cancelPendingRotateSave();
    std::erase_if(rotateSaveQueue_, [&](const auto& item) { return samePath(item.input.path, source); });
    if (rotateSaveInFlight_ && samePath(rotateSaveActivePath_, source)) {
        if (rotateSaveDone_ && *rotateSaveDone_) WaitForSingleObject(rotateSaveDone_->get(), 5000);
        if (rotateSaveWorker_) (void)rotateSaveWorker_->take();
        rotateSaveInFlight_ = false;
        rotateSaveDone_.reset();
        rotateSaveActivePath_.clear();
    }
    const bool resumeScan = scanning_ && !selectingFolder_;
    prepareFileChange();
    const HRESULT result = deletePicture(window, source, permanent);
    const DWORD attributes = GetFileAttributesW(source.c_str());
    const DWORD error = attributes == INVALID_FILE_ATTRIBUTES ? GetLastError() : ERROR_ACCESS_DENIED;
    const bool removed = attributes == INVALID_FILE_ATTRIBUTES && (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND);
    if (!removed) {
        if (resumeScan) scanning_ = folderScanDeferred_ = true;
        open(source, {.buildFolder = false, .page = page_, .preserveView = true});
        if (result != HRESULT_FROM_WIN32(ERROR_CANCELLED))
            reportFileError(tr(L"无法删除图片。"), FAILED(result) ? static_cast<DWORD>(result) : error);
        return;
    }
    if (const auto it = picks_.items.find(PickKey{source, {}}); it != picks_.items.end())
        picks_.items.erase(it);
    const auto deleted = [&](const auto& path) { return samePath(path, source); };
    std::erase_if(files_, deleted);
    std::erase_if(picks_.allFiles, deleted);
    if (picks_.filtered && files_.empty()) picks_.restore(files_);
    thumbnailStrip_->reset();
    if (!files_.empty()) {
        if (resumeScan) scanning_ = folderScanDeferred_ = true;
        open(files_[std::min(index_, files_.size() - 1)], {.buildFolder = false});
        return;
    }
    renderer_->clearImage();
    current_.clear();
    folder_.clear();
    image_ = {};
    error_.clear();
    index_ = page_ = 0;
    syncButtons();
    if (resumeScan) drop({source.parent_path()});
}

} // namespace ippview::viewer
