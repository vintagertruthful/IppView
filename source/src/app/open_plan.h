#pragma once

#include "image.h"
#include "view.h"

#include <optional>
#include <utility>

namespace ippview {

struct OpenOptions {
    bool buildFolder{true};
    unsigned page{};
    bool preserveView{};
    bool skipAutoReading{};
    ArchiveImage entry;
    std::optional<size_t> folderIndex;
    bool wholeChapter{};
};

struct DecodedPreview {
    Image image;
    std::shared_ptr<const PixelBuffer> pixels;
    std::wstring error;
    std::chrono::duration<double, std::milli> elapsed{};
    DecodeTiming timing{};
    bool reused{};
    ArchiveStatus archiveStatus{ArchiveStatus::Invalid};
    std::optional<DiskCacheKey> diskKey;
    bool diskHit{};
    std::shared_ptr<const PixelBuffer> startupFit;
};

struct PreviewRequest {
    DecodeRequest decode;
    std::optional<DecodedPreview> cached;
    std::uintmax_t preloadFileLimit{};
    std::uint64_t generation{};
    bool quickFit{};
    Point startupCanvas{};
};

using CompletedPreview = std::pair<PreviewRequest, DecodedPreview>;

enum class QuickFallback { KeepFirstFrame, HideFirstFrame, UseQuickImage };

// The caller checks the file on disk only when full decoding failed.
[[nodiscard]] inline QuickFallback quickFallback(const DecodedPreview& full, const Image& quick,
                                                  bool sourceUnchanged) {
    if (!full.pixels && sourceUnchanged) return QuickFallback::UseQuickImage;
    if (quick.fileBytes != full.image.fileBytes || quick.modified != full.image.modified)
        return QuickFallback::HideFirstFrame;
    return QuickFallback::KeepFirstFrame;
}

struct GraphicsState {
    bool loading{};
    bool ready{};
    bool monitorChanged{};
    bool deferForPreview{};
    bool hoverOrDialog{};
};

enum class GraphicsAction { Restart, Wait, Discard, Prepare };

// UI thread only. Keep the full result until its quick fallback or device arrives.
// Taking a slot also clears it, so repeated ready messages cannot resubmit the image.
class PreviewHandoff {
public:
    void startQuick() { quickPending_ = true; }
    [[nodiscard]] bool quickPending() const { return quickPending_; }
    [[nodiscard]] bool cancelQuick() {
        failedFull_.reset();
        return std::exchange(quickPending_, false);
    }
    [[nodiscard]] bool holdFailure(CompletedPreview&& completed) {
        if (!quickPending_ || completed.second.pixels) return false;
        failedFull_ = std::move(completed);
        return true;
    }
    void finishQuick() { quickPending_ = false; }
    [[nodiscard]] std::optional<CompletedPreview> takeFailure() {
        return std::exchange(failedFull_, std::nullopt);
    }

    [[nodiscard]] bool waiting() const { return waiting_.has_value(); }
    void holdForGraphics(CompletedPreview&& completed) { waiting_ = std::move(completed); }
    void clearWaiting() { waiting_.reset(); }
    [[nodiscard]] std::optional<CompletedPreview> takeWaiting() {
        return std::exchange(waiting_, std::nullopt);
    }
    [[nodiscard]] GraphicsAction graphicsAction(GraphicsState state) const {
        if (state.loading && !state.ready && state.monitorChanged) return GraphicsAction::Restart;
        if (state.loading && !waiting_ && state.deferForPreview) return GraphicsAction::Wait;
        if (!state.loading && !state.ready)
            return state.hoverOrDialog ? GraphicsAction::Wait : GraphicsAction::Discard;
        return GraphicsAction::Prepare;
    }

private:
    bool quickPending_{};
    std::optional<CompletedPreview> failedFull_, waiting_;
};

struct DeviceAvailability {
    bool pending{};
    bool prepared{};
    bool ready{};
};

[[nodiscard]] inline bool shouldWaitForDevice(const DecodedPreview& preview, DeviceAvailability device) {
    return preview.pixels && (device.pending || device.prepared) && !device.ready;
}

} // namespace ippview
