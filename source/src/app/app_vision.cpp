#include "app.h"
#include "vision_dialogs.h"
#include "windows_compat.h"
#include <shellapi.h>

namespace ippview::viewer {
namespace {
const wchar_t* ocrSetupError(const std::filesystem::path& external) {
    if (external.empty()) return L"请在「设置 → 高级与扩展 → 离线 OCR」选择 IppOCR 便携包或程序。";
    return localOcrAvailable(external) ? nullptr : L"OCR 程序不可用。请在「设置 → 高级与扩展」重新选择。";
}
} // namespace

int App::ocrPaneWidth(int width) const {
    return std::max(0, std::min(width - dip(180), std::clamp(width / 3, dip(174), dip(306))));
}

void App::queueOcrLayout() {
    if (!ocrLayoutQueued_) ocrLayoutQueued_ = PostMessageW(window, ocrPaneUpdate, 0, 0) != FALSE;
}

void App::hideOcrPane() {
    const auto foreground = GetForegroundWindow();
    const bool restoreFocus = ocrPane_.owns(GetFocus()) && (foreground == window || ocrPane_.owns(foreground));
    if (!ocrPane_.hide()) return;
    if (restoreFocus && IsWindowVisible(window)) {
        SetActiveWindow(window);
        SetFocus(canvasWindow());
    }
    queueOcrLayout();
}

void App::placeOcrPane() {
    if (!ocrPane_.active()) return;
    RECT client{};
    GetClientRect(window, &client);
    const bool floating = renderer_ && renderer_->transparent();
    RECT box{client.right - ocrPaneWidth(client.right), captionHeight_, client.right,
             thumbnailStripVisible() ? std::max(captionHeight_, toolbarTop_ - dip(ui::stripHeight)) :
                                      borderless_ ? client.bottom : toolbarTop_};
    if (floating) {
        MapWindowPoints(window, nullptr, reinterpret_cast<POINT*>(&box), 2);
        MONITORINFO info{sizeof(info)};
        const auto width = box.right - box.left;
        if (GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &info) &&
            box.right + dip(8) + width <= info.rcWork.right) {
            OffsetRect(&box, width + dip(8), 0);
        }
    }
    if (IsIconic(window) || !IsWindowVisible(window)) SetRectEmpty(&box);
    ocrPane_.layout(window, box, floating, ocrPaneClose, windowDpi(window), font_, headingFont_, darkMode_, highContrast_);
}

void App::clearVision(bool retainPreview) {
    closeZoomInput(false, false);
    resetLivePhoto();
    cancelVisionCrop();
    hideOcrPane();
    KillTimer(window, visionScanTimer);
    if (qrWorker_) qrWorker_->cancel();
    if (ocrWorker_) ocrWorker_->cancel();
    qrResults_.clear();
    ocrWords_.clear();
    qrVisible_.reset();
    visionAnchor_.reset();
    visionEnd_.reset();
    if (!retainPreview) visionPreview_.reset();
    if (visionSelecting_ && GetCapture() == canvasWindow()) ReleaseCapture();
    visionChapterPage_.reset();
    ocrChapterPage_.reset();
    visionQrArea_ = {};
    visionQrPreview_.reset();
    visionSelecting_ = visionOcrPending_ = visionOpenQr_ = false;
}

void App::scheduleVision() {
    if (prefs_.qrAutoScan && hasImage() && !loading_ && (!inWebtoon() || webtoon_->ready()))
        SetTimer(window, visionScanTimer, 170, nullptr);
}

Rect App::visionRect(Rect source, const WebtoonVisionPage* chapter) const {
    if (chapter) {
        const auto& target = chapter->destination;
        const auto x = [&](float value) { return target.left + value * target.width() / chapter->source.width; };
        const auto y = [&](float value) { return target.top + value * target.height() / chapter->source.height; };
        return {x(source.left), y(source.top), x(source.right), y(source.bottom)};
    }
    const auto size = imageSize();
    const auto viewport = canvasSize();
    const auto frame = displayView().bounds(viewport, size);
    const auto scale = displayView().scale(viewport, size);
    const auto local = view_.mirror(orientRect(source, size, view_.turns), view_.orientedSize(size));
    return {frame.left + scale * local.left, frame.top + scale * local.top,
            frame.left + scale * local.right, frame.top + scale * local.bottom};
}

std::optional<size_t> App::visionWordAt(Point position) const {
    if (ocrWords_.empty()) return {};
    const auto chapter = inWebtoon() ? webtoon_->visionPage(ocrChapterPage_) : std::optional<WebtoonVisionPage>{};
    if (inWebtoon() && !chapter) return {};
    for (size_t index = 0; index < ocrWords_.size(); ++index)
        if (visionRect(ocrWords_[index].source, chapter ? &*chapter : nullptr).contains(position)) return index;
    return {};
}

std::wstring App::selectedVisionText() const {
    auto words = std::span<const VisionItem>(ocrWords_);
    if (visionAnchor_ && visionEnd_) {
        const auto [first, last] = std::minmax(*visionAnchor_, *visionEnd_);
        words = words.subspan(first, last - first + 1);
    } else return {};
    return visionText(words, ocrPane_.joinLines());
}

std::vector<VisionMark> App::visionMarks() const {
    std::vector<VisionMark> result;
    if (visionCropStart_ && visionCropBox_.width() > 0 && visionCropBox_.height() > 0)
        result.push_back({visionCropBox_, false, false, true});
    if (ocrWords_.empty() && !qrVisible_) return result;
    const auto chapter = inWebtoon() && !ocrWords_.empty() ? webtoon_->visionPage(ocrChapterPage_) : std::optional<WebtoonVisionPage>{};
    const auto viewport = canvasSize();
    result.reserve(ocrWords_.size() + 1);
    for (size_t i = 0; (!inWebtoon() || chapter) && i < ocrWords_.size(); ++i) {
        const bool selected = visionAnchor_ && visionEnd_ &&
            i >= std::min(*visionAnchor_, *visionEnd_) && i <= std::max(*visionAnchor_, *visionEnd_);
        const auto rect = visionRect(ocrWords_[i].source, chapter ? &*chapter : nullptr);
        if (rect.right > 0 && rect.bottom > 0 && rect.left < viewport.x && rect.top < viewport.y) result.push_back({rect, selected, false});
    }
    if (qrVisible_ && *qrVisible_ < qrResults_.size()) {
        const auto page = inWebtoon() ? webtoon_->visionPage() : std::optional<WebtoonVisionPage>{};
        if (!inWebtoon() || page)
            result.push_back({visionRect(qrResults_[*qrVisible_].source, page ? &*page : nullptr), true, true});
    }
    return result;
}

std::optional<VisionRequest> App::visionInput(std::optional<ImageRegion> regionArea, bool preferRegion,
                                              std::optional<size_t> page) const {
    if (!hasImage() || loading_) return {};
    const auto chapter = inWebtoon() ? webtoon_->visionPage(page) : std::optional<WebtoonVisionPage>{};
    if (inWebtoon() && !chapter) return {};
    const bool tall = reading() || image_.height >= static_cast<std::uint64_t>(image_.width) * 5 / 2;
    const ImageRegion area = regionArea.value_or(chapter ? chapter->visible : tall ? visibleSource(canvasSize()) :
        ImageRegion{0, 0, image_.width, image_.height});
    if (!area.width || !area.height) return {};
    VisionRequest request;
    request.area = area;
    if (chapter) {
        request.width = chapter->source.width;
        request.height = chapter->source.height;
        request.region = chapter->source;
        request.archive = chapter->archive;
        request.chapterPage = chapter->index;
    } else {
        request.width = image_.width;
        request.height = image_.height;
        request.orientation = view_;
        request.preview = clipboardSource_ ? clipboardSource_ : visionPreview_;
        if ((tall || preferRegion || !request.preview) && image_.animationFrames < 2 &&
            image_.regionDecoder != RegionDecoder::None)
            request.region = regionRequest(area);
    }
    return request;
}

void App::startVision(bool ocr, bool manual, std::optional<ImageRegion> region, std::optional<size_t> page) {
    if (!ocr && !manual && !prefs_.qrAutoScan) return;
    auto input = visionInput(region, ocr || manual, page);
    if (!input || (!ocr && !manual && input->area == visionQrArea_)) return;
    input->ocr = ocr;
    input->manual = manual;
    if (ocr) {
        input->external = prefs_.ocrExternal;
        input->ocrLanguage = prefs_.ocrLanguage;
        if (const auto error = ocrSetupError(input->external)) {
            showBrowseFeedback(error);
            return;
        }
    }
    auto& worker = ocr ? ocrWorker_ : qrWorker_;
    if (!worker) worker = std::make_unique<VisionWorker>(window, ocr ? ocrReady : qrReady, recognizeImage);
    if (ocr) {
        visionOcrPending_ = true;
        showBrowseFeedback(L"正在识别文字…");
    } else {
        // Opening a file or switching chapter pages clears vision state. A scroll
        // or animation frame change can also change the pixels within one page.
        if (input->area != visionQrArea_ || input->preview != visionQrPreview_.lock())
            qrResults_.clear();
        visionQrArea_ = input->area;
        visionQrPreview_ = input->preview;
        visionOpenQr_ = manual;
    }
    worker->submit(std::move(*input));
    layoutReadingHint();
    invalidateReadingOverlay();
}

void App::beginVisionCrop() {
    if (!hasImage() || loading_ || (inWebtoon() && !webtoon_->visionPage())) return;
    if (const auto error = ocrSetupError(prefs_.ocrExternal)) {
        showBrowseFeedback(error);
        return;
    }
    cancelVisionCrop();
    endVisionSelection();
    visionCrop_ = true;
    suppressReadingReveal();
    SetFocus(canvasWindow());
    invalidateBar();
    invalidateCanvas();
}

bool App::cancelVisionCrop() {
    if (!std::exchange(visionCrop_, false)) return false;
    layoutReadingHint();
    visionCropStart_.reset();
    visionCropPage_.reset();
    visionCropBox_ = {};
    if (GetCapture() == canvasWindow()) ReleaseCapture();
    updateReadingUi();
    invalidateBar();
    invalidateCanvas();
    return true;
}

Rect App::visionCropBounds() const {
    const auto viewport = canvasSize();
    Rect picture = view_.bounds(viewport, imageSize());
    if (inWebtoon()) {
        const auto chapter = webtoon_->visionPage(visionCropPage_);
        if (!chapter) return {};
        picture = chapter->destination;
    }
    return {std::max(0.0f, picture.left), std::max(0.0f, picture.top),
            std::min(viewport.x, picture.right), std::min(viewport.y, picture.bottom)};
}

bool App::pressVisionCrop(Point point) {
    if (!visionCrop_) return false;
    if (inWebtoon()) {
        const auto page = webtoon_->visionPageAt(point);
        if (!page) return true;
        visionCropPage_ = page->index;
    }
    if (!visionCropBounds().contains(point)) return true;
    stopReadingScroll();
    SetFocus(canvasWindow());
    SetCapture(canvasWindow());
    if (GetCapture() != canvasWindow()) return true;
    visionCropStart_ = point;
    visionCropBox_ = {};
    return true;
}

void App::moveVisionCrop(Point point) {
    const auto bounds = visionCropBounds();
    if (!visionCropStart_ || bounds.width() <= 0 || bounds.height() <= 0) return;
    const auto start = *visionCropStart_;
    point.x = std::clamp(point.x, bounds.left, bounds.right);
    point.y = std::clamp(point.y, bounds.top, bounds.bottom);
    visionCropBox_ = {std::min(start.x, point.x), std::min(start.y, point.y),
                      std::max(start.x, point.x), std::max(start.y, point.y)};
    invalidateCanvas();
}

void App::finishVisionCrop(Point point) {
    moveVisionCrop(point);
    const auto box = visionCropBox_;
    if (box.width() < dip(6) || box.height() < dip(6)) {
        visionCropStart_.reset();
        visionCropPage_.reset();
        visionCropBox_ = {};
        ReleaseCapture();
        invalidateCanvas();
        return;
    }
    const auto index = visionCropPage_;
    const auto chapter = index ? webtoon_->visionPage(index) : std::optional<WebtoonVisionPage>{};
    cancelVisionCrop();
    if (index && !chapter) return;
    const auto area = sourceRegion(box, canvasSize(), chapter ? &*chapter : nullptr);
    if (!area.width || !area.height) return;
    startVision(true, true, area, index);
}

void App::showQr() {
    if (qrResults_.empty() || presentingVision_) return;
    presentingVision_ = true;
    if (qrWorker_) qrWorker_->cancel();
    visionOpenQr_ = false;
    const auto codes = qrResults_;
    hideReadingTooltip();
    showQrResult(window, codes, darkMode_, highContrast_, [this](size_t index) {
        qrVisible_ = index;
        invalidateCanvas();
    });
    qrVisible_.reset();
    presentingVision_ = false;
    invalidateCanvas();
}

void App::applyVision(bool ocr) {
    auto& worker = ocr ? ocrWorker_ : qrWorker_;
    if (!worker) return;
    auto completed = worker->take();
    if (!completed || !hasImage()) return;
    auto& result = completed->second;
    if (ocr) {
        visionOcrPending_ = false;
        ocrWords_ = std::move(result.items);
        ocrChapterPage_ = completed->first.chapterPage;
        visionAnchor_.reset();
        visionEnd_.reset();
        if (ocrWords_.empty()) showBrowseFeedback(result.error.empty() ? L"未识别到文字。" : result.error.c_str());
        else {
            ocrPane_.show(ocrWords_);
            queueOcrLayout();
            showBrowseFeedback(L"拖选文字，按 Ctrl+C 复制");
        }
    } else {
        const auto& request = completed->first;
        const bool open = std::exchange(visionOpenQr_, false);
        const auto current = visionInput({}, false);
        const bool sameArea = current && current->area == request.area && current->chapterPage == request.chapterPage;
        if (!sameArea) {
            visionQrArea_ = {};
            qrResults_.clear();
        } else if (!request.manual || result.items.size() >= qrResults_.size()) {
            qrResults_ = std::move(result.items);
        }
        if (open && sameArea) {
            if (qrResults_.empty()) showBrowseFeedback(result.error.empty() ? L"未识别到二维码。" : result.error.c_str());
            else showQr();
        }
    }
    layoutReadingHint();
    invalidateCanvas();
}

bool App::endVisionSelection() {
    if (!visionOcrPending_ && ocrWords_.empty()) return false;
    hideOcrPane();
    if (ocrWorker_) ocrWorker_->cancel();
    visionOcrPending_ = visionSelecting_ = false;
    ocrWords_.clear();
    ocrChapterPage_.reset();
    visionAnchor_.reset();
    visionEnd_.reset();
    if (GetCapture() == canvasWindow()) ReleaseCapture();
    browseFeedback_.clear();
    invalidateBar();
    invalidateCanvas();
    layoutReadingHint();
    invalidateReadingOverlay();
    return true;
}

} // namespace ippview::viewer
