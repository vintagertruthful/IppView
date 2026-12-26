#pragma once

#include "linear_color.h"
#include "preview_plan.h"
#include "renderer.h"
#include "worker.h"

namespace ippview {

struct PreviewTexture {
    Renderer::Bitmap bitmap;
    PixelBuffer thumbnail;
};

[[nodiscard]] inline bool canCachePreview(const DecodedPreview& preview, bool hasTexture) {
    if (preview.image.rawSource == RawSource::Full || preview.image.archiveTemp || (!preview.pixels && !hasTexture)) return false;
    // Archive bytes share the same two preview slots, never a separate cache.
    const auto& image = preview.image;
    std::uint64_t bytes = image.archiveData ? image.archiveData->capacity() : 0;
    if (preview.pixels) {
        bytes += preview.pixels->bgra.capacity();
        if (preview.pixels->linear) bytes += preview.pixels->linear->rgba.capacity() * sizeof(std::uint16_t);
    } else bytes += std::uint64_t{image.preview.width} * image.preview.height * 4;
    return bytes <= previewByteLimit;
}

// All textures and cache mutations stay on the UI thread. The shared worker gets
// only an owning decode request and, on a cache hit, the validation candidate.
class PreviewCache {
public:
    using Worker = LatestWorker<PreviewRequest, DecodedPreview>;

    std::shared_ptr<const PixelBuffer> displayed;
    DecodeRequest displayedRequest;
    PreviewCache() = default;
    PreviewCache(const PreviewCache&) = delete;
    PreviewCache& operator=(const PreviewCache&) = delete;

    [[nodiscard]] bool contains(const DecodeRequest& request) const;
    [[nodiscard]] std::optional<DecodedPreview> beginValidation(const DecodeRequest& request);
    [[nodiscard]] std::optional<PreviewTexture> finishValidation(const DecodeRequest& request, bool reused);
    void forget(const DecodeRequest& request);
    void forgetFile(const std::filesystem::path& path);
    void remember(DecodeRequest request, DecodedPreview preview, std::optional<PreviewTexture> texture, bool preload);
    void reserveReference(std::uint64_t bytes);
    void releaseNative();
    void clearEntries();
    void resetCollection() { validating_.reset(); clearEntries(); }

    [[nodiscard]] bool preloading() const { return preloading_.has_value(); }
    [[nodiscard]] bool preloadingFile(const std::filesystem::path& path) const {
        return preloading_ && !preloading_->archive && samePath(preloading_->path, path);
    }

    void submitPreload(Worker& worker, DecodeRequest request, std::uintmax_t limit) {
        preloading_ = request;
        worker.submit({std::move(request), {}, limit});
    }

    // Retain the request across repeated opens of the same in-flight image.
    [[nodiscard]] bool adopt(const DecodeRequest& request, bool hasCachedPreview) {
        if (!hasCachedPreview && preloading_ && coversPreview(*preloading_, request)) return true;
        preloading_.reset();
        return false;
    }

    [[nodiscard]] PreviewCompletion finish(const CompletedPreview& completed, bool loading) {
        if (completed.first.preloadFileLimit) preloading_.reset();
        return previewCompletion(completed, loading);
    }

    // loading is authoritative after adoption. A speculative cancellation must
    // leave the generation and completion slot of a foreground open intact.
    void cancelPreload(Worker& worker, bool loading) {
        if (loading || !preloading_) return;
        worker.cancel();
        preloading_.reset();
    }

    void cancelAll(Worker& worker) {
        worker.cancel();
        preloading_.reset();
        resetCollection();
        displayed.reset();
        displayedRequest = {};
    }

private:
    size_t availableSlots_{2};
    std::optional<DecodeRequest> preloading_;
    struct Entry;
    [[nodiscard]] std::shared_ptr<Entry> find(const DecodeRequest& request) const;
    std::vector<std::shared_ptr<Entry>> entries_;
    std::shared_ptr<Entry> validating_;
};

} // namespace ippview
