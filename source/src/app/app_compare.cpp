#include "app.h"
#include "localization.h"

namespace ippview::viewer {
namespace {

std::wstring sideLabel(const wchar_t* side, const View& view, Point viewport, Point source, bool preview) {
    std::wstring text = side;
    if (view.mode == ZoomMode::Fit) text += std::wstring(L"  ") + tr(L"适窗");
    wchar_t scale[32]{};
    swprintf_s(scale, L"  %.1f%%", view.scale(viewport, source) * 100);
    text += scale;
    if (preview) text += std::wstring(L"  ") + tr(L"预览");
    return text;
}

} // namespace

void CompareState::align(View& current, Point currentSize, Point viewport, bool fromA) {
    if (!linked || viewport.x <= 0 || viewport.y <= 0) return;
    const View& driving = fromA ? reference : current;
    auto& other = fromA ? current : reference;
    const auto bounds = driving.bounds(viewport, fromA ? source : currentSize);
    if (bounds.width() <= 0 || bounds.height() <= 0) return;
    // EXIF is already baked into the decoded image. Use the displayed axes
    // after any manual rotation, and never propagate clamping back to the driver.
    const double u = (viewport.x / 2 - bounds.left) / bounds.width();
    const double v = (viewport.y / 2 - bounds.top) / bounds.height();
    const Point size = fromA ? currentSize : source;
    other.mode = driving.mode;
    other.manualScale = driving.manualScale;
    const float scale = other.scale(viewport, size);
    const Point oriented = other.orientedSize(size);
    other.pan = {(0.5 - u) * oriented.x * scale, (0.5 - v) * oriented.y * scale};
    other.clamp(viewport, size);
}

bool App::compareActive() const {
    return compare_.bitmap && !loading_ && hasImage() && !reading() && !liveVideo_ &&
           compare_.deviceGeneration == renderer_->deviceGeneration();
}

void App::endCompare() {
    if (!compare_.bitmap) return;
    KillTimer(window, compareTimer);
    compare_ = {};
    previewCache_.reserveReference(0);
    if (hasImage() && !loading_) view_.clamp(canvasSize(), imageSize());
    syncButtons();
}

void App::checkCompare() {
    if (!compare_.bitmap) return;
    if (!renderer_ || compare_.deviceGeneration != renderer_->deviceGeneration()) {
        endCompare();
        showBrowseFeedback(L"图形设备暂时无法显示图片。");
    } else if (fileRevision(compare_.path) != compare_.revision) {
        previewCache_.forgetFile(compare_.path);
        endCompare();
        showBrowseFeedback(L"参考图已变化，已解除对比");
    }
}

void App::compareCommand(Command id) {
    if (id == CompareClear) { endCompare(); return; }
    if (reading() || visionCrop_ || visionCropStart_) {
        showBrowseFeedback(L"请先退出阅读或选区模式");
        return;
    }
    if (!hasImage() || loading_ || current_.empty() || liveVideo_ || image_.pages > 1 ||
        image_.animationFrames > 1 || image_.gainMapPending || renderer_->sourcePeakNits() > 0) {
        showBrowseFeedback(L"对比仅支持单页 SDR 静图");
        return;
    }
    if (id == ComparePin) {
        const auto revision = fileRevision(current_);
        if (!revision || (activeArchive_ ? !archiveUnchanged(*activeArchive_.archive) :
            revision->bytes != image_.fileBytes ||
            revision->modified != static_cast<std::uint64_t>(image_.modified.time_since_epoch().count()) ||
            (image_.ippStillRevision && image_.ippStillRevision != revision))) {
            showBrowseFeedback(L"文件已变化，请重新打开");
            return;
        }
        auto bitmap = renderer_->shareStillBitmap();
        if (!bitmap || !renderer_->ready()) {
            showBrowseFeedback(L"图形设备暂时无法显示图片。");
            return;
        }
        const auto size = bitmap->GetPixelSize();
        const auto bytes = std::uint64_t{size.width} * size.height * 4;
        if (bytes > 2 * previewByteLimit) {
            showBrowseFeedback(L"参考图超过预览缓存上限");
            return;
        }
        if (!SetTimer(window, compareTimer, 1000, nullptr)) {
            endCompare();
            showBrowseFeedback(L"无法监测参考图变化");
            return;
        }
        if (slideshow_) setSlideshow(false);
        beforeWidth_.reset();
        cancelViewMotion();
        previewCache_.reserveReference(bytes);
        compare_ = {.bitmap = std::move(bitmap), .deviceGeneration = renderer_->deviceGeneration(),
                    .source = imageSize(), .reference = view_,
                    .path = current_, .revision = *revision, .name = pictureFilename(),
                    .alpha = image_.alpha, .managed = image_.colorManaged};
        view_.clamp(canvasSize(), imageSize());
        showBrowseFeedback(L"已固定 A，翻页选择 B");
    } else {
        if (!compare_.bitmap) { showBrowseFeedback(L"请先固定参考图 A"); return; }
        checkCompare();
        if (!compare_.bitmap) return;
        const bool fromA = compare_.activeA();
        if (id == CompareSwitch) {
            compare_.showA = !fromA;
            compare_.split = compare_.leftActive = false;
        } else if (id == CompareSplit) {
            compare_.split = !compare_.split;
            compare_.leftActive = compare_.split && fromA;
            compare_.showA = false;
        } else if (id == CompareSync) {
            compare_.linked = !compare_.linked;
            showBrowseFeedback(compare_.linked ? L"已联动缩放和平移" : L"两侧可独立缩放和平移");
        }
        const auto pane = compareViewport(canvasSize(), compare_.split);
        view_.clamp(pane, imageSize());
        compare_.reference.clamp(pane, compare_.source);
        compare_.align(view_, imageSize(), pane, fromA);
    }
    syncButtons();
}

std::wstring App::compareTitle() const {
    if (compare_.showA) return L"A  " + compare_.name;
    std::wstring title = compare_.split ? L"A | B  " : L"B  ";
    if (compare_.split) title += std::wstring(tr(compare_.linked ? L"联动" : L"独立")) + L"  " + compare_.name + L"  |  ";
    return title + pictureFilename();
}

void App::prepareCompare(CanvasAppearance& appearance) {
    const auto pane = compareViewport(canvasSize(), compare_.split);
    const auto pixels = compare_.bitmap->GetPixelSize();
    const bool reduced = pixels.width < compare_.source.x || pixels.height < compare_.source.y;
    appearance.comparison = ComparisonDraw{
        .reference = compare_.bitmap.Get(), .view = compare_.reference, .source = compare_.source,
        .split = compare_.split, .showA = compare_.showA, .leftActive = compare_.leftActive,
        .checker = prefs_.checker && compare_.alpha && !highContrast_ && !renderer_->transparent(),
        .managed = compare_.managed || prefs_.srgbFallback,
        .leftLabel = sideLabel(L"A", compare_.reference, pane, compare_.source, reduced),
        .rightLabel = sideLabel(L"B", view_, pane, imageSize(), false)
    };
    appearance.visionMarks = {};
}

void App::compareZoom(float multiplier, Point point, bool wheelInput) {
    const auto canvasSizePx = canvasSize();
    const auto pane = compareViewport(canvasSizePx, compare_.split);
    const bool previous = compare_.leftActive;
    if (compare_.split) {
        if (wheelInput) {
            compare_.leftActive = point.x < pane.x;
            if (!compare_.leftActive) point.x -= canvasSizePx.x - pane.x;
        } else point = {pane.x / 2, pane.y / 2};
    }
    const bool left = compare_.activeA();
    auto& active = left ? compare_.reference : view_;
    active.zoom(pane, left ? compare_.source : imageSize(), point, multiplier);
    compare_.align(view_, imageSize(), pane, left);
    beginViewMotion();
    if (previous != compare_.leftActive) syncButtons();
    else refresh();
}

void App::compareMode(ZoomMode mode) {
    const auto pane = compareViewport(canvasSize(), compare_.split);
    const bool left = compare_.activeA();
    auto& active = left ? compare_.reference : view_;
    if (mode == ZoomMode::Width && active.mode == mode) mode = ZoomMode::Fit;
    active.setMode(mode, pane, left ? compare_.source : imageSize());
    compare_.align(view_, imageSize(), pane, left);
    refresh();
}

void App::comparePan(Point delta) {
    const auto pane = compareViewport(canvasSize(), compare_.split);
    const bool left = compare_.activeA();
    auto& active = left ? compare_.reference : view_;
    active.pan.x += delta.x;
    active.pan.y += delta.y;
    active.clamp(pane, left ? compare_.source : imageSize());
    compare_.align(view_, imageSize(), pane, left);
    beginViewMotion();
    scheduleDetail();
    invalidateCanvas();
}

} // namespace ippview::viewer
