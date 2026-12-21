#pragma once

#include "open_plan.h"

namespace ippview {

inline bool samePath(const std::filesystem::path& a, const std::filesystem::path& b) {
    return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL;
}

// Eviction uses item identity even when decode settings or requested dimensions changed.
[[nodiscard]] inline bool samePreviewItem(const DecodeRequest& existing, const DecodeRequest& request) {
    return existing.page == request.page && existing.archive == request.archive &&
           samePath(existing.path, request.path);
}

// Coverage is directional. Source revision is checked separately on the decoder thread.
[[nodiscard]] inline bool coversPreview(const DecodeRequest& existing, const DecodeRequest& request,
                                        const Image* decoded = nullptr) {
    // A larger viewport cannot recover more detail from a complete raster.
    // A speculative request has no decoded dimensions yet.
    const bool fits = existing.maxWidth >= request.maxWidth && existing.maxHeight >= request.maxHeight;
    const bool complete = decoded && decoded->width && decoded->height && !decoded->previewOnly() &&
        decoded->pages == 1 && decoded->animationFrames < 2 && !decoded->svgDocument &&
        decoded->preview.width == decoded->width && decoded->preview.height == decoded->height &&
        decoded->width <= request.maxWidth && decoded->height <= request.maxHeight;
    return existing.autoExif == request.autoExif && existing.embeddedIcc == request.embeddedIcc &&
           existing.advancedColor == request.advancedColor && existing.deferGainMap == request.deferGainMap &&
           existing.sdrWhiteNits == request.sdrWhiteNits &&
           existing.displayPeakNits == request.displayPeakNits && existing.rawMode == request.rawMode &&
           existing.diskCache == request.diskCache && existing.cachePngRows == request.cachePngRows &&
           (fits || complete) &&
           existing.jpegFitWidth == request.jpegFitWidth && existing.jpegFitHeight == request.jpegFitHeight &&
           samePreviewItem(existing, request);
}

using ReadPreviewRevision = std::optional<FileRevision>(const std::filesystem::path&);
using CheckPreviewArchive = bool(const PictureArchive&);

[[nodiscard]] inline bool previewFileUnchanged(const std::filesystem::path& path, const Image& image,
                                              ReadPreviewRevision& readRevision = fileRevision) {
    if (image.regionDecoder == RegionDecoder::IppStill && image.ippStillRevision)
        return readRevision(path) == image.ippStillRevision;
    std::error_code error;
    return std::filesystem::file_size(path, error) == image.fileBytes && !error &&
           std::filesystem::last_write_time(path, error) == image.modified && !error;
}

[[nodiscard]] inline bool previewSourceUnchanged(const DecodeRequest& request, const Image& image,
                                                ReadPreviewRevision& readRevision = fileRevision,
                                                CheckPreviewArchive& checkArchive = archiveUnchanged) {
    return request.archive ? checkArchive(*request.archive.archive) :
                             previewFileUnchanged(request.path, image, readRevision);
}

enum class PreviewCompletion { CachePreload, RetryForeground, CompleteForeground };

[[nodiscard]] inline PreviewCompletion previewCompletion(const CompletedPreview& completed, bool loading) {
    if (completed.first.preloadFileLimit) {
        if (!loading) return PreviewCompletion::CachePreload;
        if (!completed.second.pixels) return PreviewCompletion::RetryForeground;
    }
    return PreviewCompletion::CompleteForeground;
}

} // namespace ippview
