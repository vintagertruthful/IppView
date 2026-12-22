#pragma once

#include "detail_plan.h"

#include <chrono>

namespace ippview {

enum class PendingAction { Keep, Submit, RefreshAfterCompletion, Update, Cancel };

struct PendingDetail {
    using Time = std::chrono::steady_clock::time_point;
    DetailRegion region;
    Time queuedAt;
    std::optional<Time> submittedAt;
    bool refreshAfterCompletion{};

    [[nodiscard]] PendingAction action(DetailRegion needed, ImageRegion visible,
                                       bool moving, unsigned delayMs) const {
        if (region.canServe(needed, moving))
            return !moving && !delayMs && !submittedAt ? PendingAction::Submit : PendingAction::Keep;
        if (!submittedAt) return PendingAction::Update;
        // An in-flight region is immutable. Let a sufficiently dense overlap finish.
        if (detailOverlapsView(region.source, visible) && region.density() >= needed.density() * .75f)
            return PendingAction::RefreshAfterCompletion;
        return PendingAction::Cancel;
    }
};

struct DetailTiming {
    DetailPlanFlags flags;
    bool reading{};
    bool retainedNative{};
    bool cachedRows{};
    bool expensivePng{};

    // No value preserves the existing deadline. Zero requests immediate dispatch.
    // Only a pending wheel burst needs a clock read. The pan path keeps its timer.
    [[nodiscard]] std::optional<unsigned> delay(unsigned requestedMs, bool waiting, auto elapsed) const {
        const bool wheel = flags.ippStill && requestedMs && !flags.dragging && !reading;
        unsigned ms = requestedMs;
        if (flags.moving && !wheel) {
            if (flags.dragging && (flags.scaledPan || (flags.ippStill && retainedNative))) ms = 0;
            else if (flags.dragging && cachedRows) ms = 12;
            else ms = !cachedRows && expensivePng ? 50 : 24;
        } else if (cachedRows) ms = 0;
        if (waiting && ms) {
            if (!wheel) return std::nullopt;
            if (elapsed() >= std::chrono::milliseconds(64)) return 0;
        }
        return ms;
    }
};

// Keep an existing timer, or let the caller submit synchronously if arming failed.
[[nodiscard]] inline bool deferDetail(std::optional<unsigned> ms, auto armTimer) {
    return !ms || (*ms && armTimer(*ms));
}

[[nodiscard]] inline bool supportsLinearDetail(const Image& image) {
    return image.regionDecoder == RegionDecoder::IppStill || image.regionDecoder == RegionDecoder::Photoshop ||
           (image.regionDecoder == RegionDecoder::Png && image.decodedColor) ||
           ((image.regionDecoder == RegionDecoder::TiffBlocks || image.regionDecoder == RegionDecoder::Jpeg) &&
            image.toneMapped);
}

struct DetailIdentity {
    const std::filesystem::path& path;
    unsigned page;
    std::uint64_t epoch, generation;
    bool embeddedIcc, advancedColor;

    [[nodiscard]] bool matches(const RegionRequest& request) const {
        return request.ippStillEpoch == epoch && request.generation == generation &&
               request.path == path && request.page == page && request.embeddedIcc == embeddedIcc &&
               request.advancedColor == advancedColor;
    }
};

enum class DetailRetry { None, Refresh, Smaller };

[[nodiscard]] constexpr DetailRetry detailRetry(std::uint64_t bytes, bool refresh) {
    if (bytes > regionByteLimit) return DetailRetry::Smaller;
    return refresh ? DetailRetry::Refresh : DetailRetry::None;
}

} // namespace ippview
