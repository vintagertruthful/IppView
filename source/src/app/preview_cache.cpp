#include "preview_cache.h"

namespace ippview {

struct PreviewCache::Entry {
    DecodeRequest request;
    DecodedPreview preview;
    std::optional<PreviewTexture> texture;

    bool covers(const DecodeRequest& wanted) const {
        return coversPreview(request, wanted, &preview.image);
    }
};

std::shared_ptr<PreviewCache::Entry> PreviewCache::find(const DecodeRequest& request) const {
    const auto match = std::ranges::find_if(entries_, [&](const auto& entry) {
        return entry->covers(request);
    });
    return match == entries_.end() ? nullptr : *match;
}

bool PreviewCache::contains(const DecodeRequest& request) const {
    return find(request) != nullptr;
}

std::optional<DecodedPreview> PreviewCache::beginValidation(const DecodeRequest& request) {
    validating_ = find(request);
    if (!validating_) return {};
    // A new open can evict this slot while the worker checks the file revision.
    // Pin both UI resources together without copying the thumbnail or taking
    // it from an entry that an interrupted open may still need.
    return validating_->preview;
}

std::optional<PreviewTexture> PreviewCache::finishValidation(const DecodeRequest& request, bool reused) {
    auto held = std::exchange(validating_, {});
    forget(request);
    if (!reused || !held || !samePreviewItem(held->request, request)) return {};
    return std::move(held->texture);
}

void PreviewCache::forget(const DecodeRequest& request) {
    std::erase_if(entries_, [&](const auto& entry) {
        return samePreviewItem(entry->request, request);
    });
}

void PreviewCache::forgetFile(const std::filesystem::path& path) {
    std::erase_if(entries_, [&](const auto& entry) {
        return !entry->request.archive && samePath(entry->request.path, path);
    });
}

void PreviewCache::remember(DecodeRequest request, DecodedPreview preview,
                            std::optional<PreviewTexture> texture, bool preload) {
    forget(request);
    if (!availableSlots_) return;
    auto entry = std::make_shared<Entry>(std::move(request), std::move(preview), std::move(texture));
    if (entries_.size() == availableSlots_) {
        // The incoming preview already has a strong reference until
        // finishValidation(). Reuse its slot when parking the outgoing
        // image, otherwise stepping back evicts both previous neighbours.
        const auto held = std::ranges::find(entries_, validating_);
        entries_.erase(held == entries_.end() ? entries_.begin() : held);
    }
    if (preload) entries_.insert(entries_.begin(), std::move(entry));
    else entries_.push_back(std::move(entry));
}

void PreviewCache::reserveReference(std::uint64_t bytes) {
    availableSlots_ = bytes > previewByteLimit ? 0 : bytes ? 1 : 2;
    while (entries_.size() > availableSlots_) entries_.erase(entries_.begin());
}

void PreviewCache::releaseNative() {
    for (auto& entry : entries_) entry->preview.image.ippStillSource.reset();
}

void PreviewCache::clearEntries() {
    entries_.clear();
}

} // namespace ippview
