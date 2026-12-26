#pragma once

#include "image_archive.h"
#include "disk_cache.h"
#include "file_interaction.h"
#include "win_handle.h"

#include <windows.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

struct IWICImagingFactory;
struct IWICBitmapDecoder;
struct IppViewSvg;
struct JpegRead;

namespace ippview {

inline constexpr std::uint64_t previewByteLimit = 16ull * 1024 * 1024;
inline constexpr std::uint64_t fullPictureByteLimit = 192ull * 1024 * 1024;
// One chapter's decoded WebP/AVIF pages share this CPU-side budget.
inline constexpr std::uint64_t webtoonPageByteLimit = 64ull * 1024 * 1024;
inline constexpr std::uint64_t smallRegionByteLimit = 6ull * 1024 * 1024;
inline constexpr std::uint64_t regionByteLimit = 16ull * 1024 * 1024;
inline constexpr std::uint64_t nativeRegionByteLimit = 32ull * 1024 * 1024;
inline constexpr std::uint64_t ippStillNativeCacheBudget = 96ull * 1024 * 1024;

enum class RegionDecoder { None, Jpeg, Png, Tiff, TiffBlocks, Memory, Svg, Bmp, IppStill, Rows, Webp, Photoshop };
enum class IppStillDetailStatus { None, Ready, Budget, Unavailable };
enum class AnimationFormat { None, Gif, Apng, Webp, Avif, Jxl, Mng, Heif, Ani };
enum class RawMode { Embedded, Full, EmbeddedOnly };
enum class RawSource { None, Embedded, Full, Unverified };
enum class PhotoshopSource { None, Composite, Layers, Thumbnail };
enum class PixelAlpha { Premultiplied, Straight };
class PngRowCache;
class NativeRows;
struct JxlTimeline;
struct LinearPixels;
namespace heif_view { class BgraSource; }
struct HeifGainMap;

// The serial detail worker can rerender buffered progressive scans. Do
// not share this mutable decoder with read-ahead or auxiliary workers.
struct JpegScans {
    std::optional<FileRevision> revision;
    WinHandle scratch;
    std::unique_ptr<JpegRead, void(*)(JpegRead*)> decoder;
};

struct PixelBuffer {
    unsigned width{};
    unsigned height{};
    std::vector<std::uint8_t> bgra;
    std::shared_ptr<const LinearPixels> linear;
    PixelAlpha alpha = PixelAlpha::Premultiplied;
};

struct ImageRegion {
    unsigned x{}, y{}, width{}, height{};
    bool operator==(const ImageRegion&) const = default;
    bool contains(ImageRegion other) const {
        return x <= other.x && y <= other.y && x + width >= other.x + other.width &&
               y + height >= other.y + other.height;
    }
};

struct DetailRegion {
    ImageRegion source;
    unsigned width{}, height{};

    bool operator==(const DetailRegion&) const = default;
    bool native() const { return width == source.width && height == source.height; }
    std::uint64_t bytes() const { return static_cast<std::uint64_t>(width) * height * 4; }
    float density() const {
        return std::min(static_cast<float>(width) / source.width, static_cast<float>(height) / source.height);
    }
    bool canServe(const DetailRegion& target, bool moving) const {
        // A resampled bitmap's grid depends on both its crop and its output size.
        // Only native pixels keep the same phase across different crops.
        if (!moving && !target.native()) return *this == target;
        const auto denseEnough = [](unsigned samples, unsigned span, unsigned needed, unsigned targetSpan) {
            // Each request rounds its output size to a whole pixel.
            return needed <= 1 || static_cast<std::uint64_t>(samples) * targetSpan >=
                                  static_cast<std::uint64_t>(needed - 1) * span;
        };
        return source.contains(target.source) && (!target.native() || native()) &&
               denseEnough(width, source.width, target.width, target.source.width) &&
               denseEnough(height, source.height, target.height, target.source.height);
    }
};

inline constexpr wchar_t ippStillSequenceBackend[] = L"IppStill (sequence)";

struct PhotoshopInfo {
    std::uint16_t version{}, mode{}, bits{}, channels{}, layers{}, compression{0xffff};
    std::uint16_t dpiX{}, dpiY{};
    std::uint16_t whiteMatte{}; // Decide once for the document, never independently per tile.
};

struct Image {
    // The view and detail coordinates refer to available source pixels, never a thumbnail's parent canvas.
    unsigned width{};
    unsigned height{};
    unsigned pages{1};
    unsigned animationFrames{};
    unsigned animationFirstDelay{};
    AnimationFormat animation{};
    std::shared_ptr<const JxlTimeline> jxlTimeline;
    bool alpha{};
    bool colorManaged{};
    bool hasEmbeddedIcc{};
    bool quarterJpegPreview{};
    bool progressiveJpeg{};
    bool jpegScansUnavailable{};
    bool scaledOnly{};
    RegionDecoder regionDecoder{};
    unsigned exifOrientation{1};
    std::uintmax_t fileBytes{};
    std::filesystem::file_time_type modified{};
    std::wstring backend, detectedExtension;
    RawSource rawSource{};
    PhotoshopSource photoshopSource{};
    PhotoshopInfo photoshopInfo{};
    unsigned documentWidth{}, documentHeight{}; // Both zero when no document dimensions were verified.
    bool previewOnly() const {
        return scaledOnly || rawSource == RawSource::Embedded || rawSource == RawSource::Unverified ||
               photoshopSource == PhotoshopSource::Thumbnail;
    }
    PixelBuffer preview;
    std::shared_ptr<PngRowCache> pngRows;
    std::shared_ptr<PngRowCache> pngViewportRows;
    std::shared_ptr<JpegScans> jpegScans;
    bool decodedColor{};
    bool toneMapped{};
    bool hdrScaleUnknown{};
    bool gainMapPending{};
    std::shared_ptr<const HeifGainMap> heifGainMap;
    std::shared_ptr<const ArchiveData> archiveData;
    std::shared_ptr<const ArchiveTempImage> archiveTemp;
    std::shared_ptr<const NativeRows> nativeRows;
    std::shared_ptr<IppViewSvg> svgDocument;
    std::shared_ptr<const heif_view::BgraSource> ippStillSource;
    std::optional<FileRevision> ippStillRevision;
    // A preview can outlive its native planes. Only a known, non-grid source is eligible for rebuilding.
    std::uint64_t ippStillRebuildBytes{};
    bool ippStillSingleFrame() const { return animationFrames == 1 && backend == ippStillSequenceBackend; }
    std::shared_ptr<PngRowCache> pngCacheFor(ImageRegion area) const;
    bool hasCachedPngRegion(ImageRegion area) const;
};

inline constexpr UINT archiveThumbnailReady = WM_APP + 22;

struct ArchivePreviewNotice {
    HWND window{};
    std::mutex mutex;
    std::shared_ptr<const PixelBuffer> thumbnail;
};

struct DecodeRequest {
    std::filesystem::path path;
    unsigned maxWidth{};
    unsigned maxHeight{};
    unsigned page{};
    std::uint64_t generation{};
    bool autoExif{true};
    bool diskCache{};
    bool cachePngRows{true};
    unsigned jpegFitWidth{}, jpegFitHeight{};
    bool measureTiming{};
    bool jpegResizeQuickPreview{};
    bool jpegQuickOnly{};
    bool photoshopQuickOnly{};
    RawMode rawMode{};
    bool embeddedIcc{true};
    bool advancedColor{};
    float sdrWhiteNits{203};
    float displayPeakNits{};
    bool exactPreviewSize{};
    ArchiveImage archive;
    std::shared_ptr<const ArchiveData> verifiedArchiveData;
    bool allowArchiveTemp{};
    bool archivePreRender{};
    bool archiveReadAhead{};
    std::shared_ptr<ArchivePreviewNotice> archivePreview;
    DiskCacheOptions diskOptions;
    std::wstring_view formatHint;
    bool retainIppStillSource{};
    bool retainRawRows{};
    bool retainJxlRows{};
    bool speculative{}; // No full sensor or oversized still decode for read-ahead and thumbnails.
    bool deferGainMap{};
    bool ippStillSingleFrame{}; // Reopen the presentation track for full-size output, not its cover item.
    bool thumbnail{}; // A visible strip item can request a bounded JPEG coefficient pass.
    bool retainJpegScans{};
};

struct DecodeTiming {
    double metadataMs{}, streamOpenMs{}, jpegSetupMs{}, jpegScanlinesMs{}, jpegFilterMs{}, transformMs{};
    unsigned jpegScaleDenominator{};
    bool jpegDirectPreview{};
    double pngScanlinesMs{}, pngFilterMs{}, pngColorMs{}, pngLinearMs{}, pngCacheMs{}, linearProfileMs{};
    double archiveStageMs{}, archiveParallelMs{};
    bool archiveParallelUsed{};
    double ippStillReadMs{}, ippStillPrepareMs{}, ippStillConvertMs{}, ippStillPreviewMs{};
    std::uint64_t ippStillLargestSourceCopy{}, ippStillRangeReadBytes{};
    bool ippStillDirectPreview{}, ippStillAv1WicAttempted{};
};

struct DecodeResult {
    Image image;
    std::wstring error;
    std::chrono::duration<double, std::milli> elapsed{};
    DecodeTiming timing{};
    ArchiveStatus archiveStatus{ArchiveStatus::Invalid};
};

struct RegionRequest {
    std::filesystem::path path;
    unsigned page{}, width{}, height{};
    std::uintmax_t fileBytes{};
    ImageRegion region;
    std::filesystem::file_time_type modified;
    RegionDecoder decoder{};
    unsigned exifOrientation{1};
    bool colorManaged{};
    std::uint64_t generation{};
    unsigned outputWidth{}, outputHeight{};
    std::shared_ptr<PngRowCache> pngRows;
    bool retainPngRows{};
    bool embeddedIcc{};
    bool advancedColor{};
    bool mapJpegCmyk{};
    std::shared_ptr<const PixelBuffer> memorySource;
    std::shared_ptr<const ArchiveData> archiveData;
    std::shared_ptr<const ArchiveTempImage> archiveTemp;
    DiskCacheOptions diskOptions;
    std::shared_ptr<const NativeRows> nativeRows;
    std::shared_ptr<IppViewSvg> svgDocument;
    std::shared_ptr<const heif_view::BgraSource> ippStillSource;
    std::optional<FileRevision> ippStillRevision;
    std::uint64_t ippStillEpoch{};
    bool ippStillSingleFrame{};
    std::shared_ptr<const HeifGainMap> heifGainMap;
    std::uint64_t ippStillRebuildBytes{};
    // Optional immutable 1:1 crop from the same display epoch.
    ImageRegion previousRegion{};
    std::shared_ptr<const PixelBuffer> previousPixels;
    bool webtoonLimited{};
    PhotoshopSource photoshopSource{};
    bool photoshopWhiteMatte{};
    bool photoshopWebtoon{};
    bool retainJpegScans{};
    std::shared_ptr<JpegScans> jpegScans;
};

struct RegionResult {
    PixelBuffer pixels;
    std::shared_ptr<PngRowCache> pngRows;
    std::optional<DiskCacheKey> diskKey;
    bool diskHit{};
    double decodeMs{};
    IppStillDetailStatus ippStillStatus{};
    bool ippStillReusedSource{};
    std::shared_ptr<const heif_view::BgraSource> ippStillSource;
    PhotoshopSource photoshopSource{};
    bool photoshopWhiteMatte{};
    std::shared_ptr<JpegScans> jpegScans;
};

struct PngCacheRequest {
    std::filesystem::path path;
    unsigned width{}, height{};
    std::uintmax_t fileBytes{};
    std::filesystem::file_time_type modified;
    bool colorManaged{};
    std::shared_ptr<PngRowCache> source;
    std::uint64_t generation{};
    bool mapPngColor{};
    DiskCacheOptions diskOptions;
};

HRESULT openWicDecoder(IWICImagingFactory* factory, const std::filesystem::path& path,
                       std::span<const std::uint8_t> bytes, IWICBitmapDecoder** decoder,
                       const std::shared_ptr<const ArchiveTempImage>& temp = {});
DecodeResult decode(const DecodeRequest& request, const std::atomic<std::uint64_t>& latest);
PixelBuffer readFullPicturePixels(const DecodeRequest& request, const std::atomic<std::uint64_t>& latest,
                                  const std::shared_ptr<const ArchiveTempImage>& temp = {},
                                  PixelAlpha alpha = PixelAlpha::Premultiplied);
std::uint64_t ippStillNativeCacheBytes();
std::uint64_t ippStillNativeCachePeakBytes();
RegionResult readImageRegion(const RegionRequest& request, const std::atomic<std::uint64_t>& latest);
std::optional<RegionRequest> inspectWebtoonPage(const std::filesystem::path& path, bool autoExif, bool embeddedIcc,
                                               std::span<const std::uint8_t> bytes = {},
                                               std::uint64_t memberSize = 0);
inline bool usesWebtoonRaster(RegionDecoder decoder) {
    return decoder == RegionDecoder::Webp || decoder == RegionDecoder::IppStill;
}
inline unsigned webtoonRasterRow(unsigned y, unsigned width, unsigned rasterWidth) {
    return static_cast<unsigned>(static_cast<std::uint64_t>(y) * rasterWidth / width);
}
PixelBuffer readWebtoonPixels(const RegionRequest& request, const std::atomic<std::uint64_t>& latest);
bool wantsPngDiskCache(unsigned width, unsigned height, const DiskCacheOptions& options);
std::uint64_t pngDiskCacheReservedBytes();
std::uint64_t pngDiskCacheWrittenBytes();
std::shared_ptr<PngRowCache> buildPngDiskCache(const PngCacheRequest& request, const std::atomic<std::uint64_t>& latest);
std::pair<unsigned, unsigned> previewSize(unsigned width, unsigned height, unsigned maxWidth, unsigned maxHeight);
bool isImagePath(const std::filesystem::path& path);
bool isRawPath(const std::filesystem::path& path);
unsigned readExifOrientation(std::span<const std::uint8_t> bytes);
std::span<const std::wstring_view> supportedImageExtensions();

} // namespace ippview
