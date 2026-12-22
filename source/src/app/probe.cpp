#include "app_jobs.h"
#include "animation.h"
#include "linear_color.h"
#include "open_plan.h"
#include "windows_compat.h"
#include <cstdio>

namespace ippview::viewer {

namespace {
std::uint64_t probeDigest(std::span<const std::uint8_t> pixels) {
    std::uint64_t digest = 14695981039346656037ull;
    for (const auto byte : pixels) digest = (digest ^ byte) * 1099511628211ull;
    return digest;
}

bool probeAnimation(FILE* report, const fs::path& path, const Image& image, bool advancedColor) {
    if (image.animation != AnimationFormat::Heif || image.animationFrames < 2) return false;
    AnimationRequest request{path, image.fileBytes, image.modified, image.preview.width, image.preview.height,
        image.animation, 1, 0, 0, true, true, advancedColor, image.archiveData, true};
#ifdef IPPVIEW_IPPSTILL_SEQUENCE
    request.ippStillSequence = image.backend == ippStillSequenceBackend;
#endif
    std::atomic<std::uint64_t> generation{0};
    AnimationPlayback playback;
    const auto submit = [&](std::optional<unsigned> target) {
        request.target = target;
        request.generation = ++generation;
        return playback(request, generation);
    };
    struct Signature {
        AnimationSample sample;
        unsigned delayMs;
        std::uint64_t bgra;
        bool operator==(const Signature&) const = default;
    };
    const auto record = [&](const char* kind, const AnimationFrame& frame, unsigned index) -> std::optional<Signature> {
        if (frame.index != index || !frame.sample || !frame.delayMs || frame.pixels.bgra.empty()) return {};
        const Signature signature{*frame.sample, frame.delayMs, probeDigest(frame.pixels.bgra)};
        fprintf(report, "%s=%u,%lld,%llu,%u,%u,%016llx,%016llx\n", kind, index,
            static_cast<long long>(signature.sample.pts), static_cast<unsigned long long>(signature.sample.duration),
            signature.sample.timescale, signature.delayMs, static_cast<unsigned long long>(signature.sample.nativeDigest),
            static_cast<unsigned long long>(signature.bgra));
        return signature;
    };
    std::vector<Signature> frames;
    frames.reserve(image.animationFrames);
    for (unsigned i = 0; i < image.animationFrames; ++i) {
        const auto frame = record("animationPlay", submit(i ? std::nullopt : std::optional<unsigned>{0}), i);
        if (!frame) return false;
        frames.push_back(*frame);
    }
    if (frames.front().bgra != probeDigest(image.preview.bgra) || frames.front().delayMs != image.animationFirstDelay)
        return false;
    for (unsigned i = image.animationFrames; i > 0; --i) {
        const auto frame = record("animationSeek", submit(i - 1), i - 1);
        if (!frame || *frame != frames[i - 1]) return false;
    }
    const auto stopGeneration = ++generation;
    if (playback(AnimationRequest{.generation = stopGeneration}, generation).delayMs) return false;
    ++request.session;
    const auto restarted = record("animationRestart", submit(1), 1);
    return restarted && *restarted == frames[1];
}
} // namespace

int probe(const fs::path& file, const ProbeOptions& options) {
    std::error_code error;
    if (samePath(file.lexically_normal(), options.report.lexically_normal()) || fs::equivalent(file, options.report, error) ||
        (!options.exportPath.empty() &&
         (samePath(options.report.lexically_normal(), options.exportPath.lexically_normal()) ||
          fs::equivalent(options.report, options.exportPath, error)))) return 2;
    const std::atomic<std::uint64_t> generation{0};
    const auto revision = pictureRevision(file);
    DecodeRequest request{file, 2560, 1440, options.page};
    if (options.animation && _wcsicmp(file.extension().c_str(), L".mp4") == 0) request.formatHint = L".heics";
    if (options.rawFull) request.rawMode = RawMode::Full;
    request.advancedColor = options.linearColor;
    request.measureTiming = true;
    const bool archive = isArchivePath(file);
    const auto scanned = archive ? scanPictureArchive({file}, generation) : ArchiveScanResult{};
    const auto entries = scanned.archive ? scanned.archive->images.size() : 0;
    if (options.archiveIndex < entries) {
        request.archive = {scanned.archive, options.archiveIndex};
        request.allowArchiveTemp = true;
    }
    const auto result = !archive || request.archive ? decode(request, generation) :
        DecodeResult{.error = scanned.archive ? L"压缩包图片索引超出范围。" : archiveStatusMessage(scanned.status)};
    FILE* report{};
    if (_wfopen_s(&report, options.report.c_str(), L"wb") != 0) return 2;
    const auto& image = result.image;
    const bool ok = !image.preview.bgra.empty();
    const auto digest = probeDigest(image.preview.bgra);
    fprintf(report, "status=%s\nwidth=%u\nheight=%u\npreviewWidth=%u\npreviewHeight=%u\n"
                    "decodedBytes=%zu\ndecodeMs=%.2f\nbackend=%ls\nalpha=%d\ncolorManaged=%d\npages=%u\n"
                    "previewDigest=%016llx\nrawSource=%d\nanimationFrames=%u\ntoneMapped=%d\n",
            ok ? "ok" : "failed", image.width, image.height, image.preview.width, image.preview.height,
            image.preview.bgra.size(), result.elapsed.count(), image.backend.c_str(), image.alpha, image.colorManaged,
            image.pages, static_cast<unsigned long long>(digest), static_cast<int>(image.rawSource), image.animationFrames,
            image.toneMapped);
    if (result.timing.ippStillDirectPreview) {
        fprintf(report, "hasEmbeddedIcc=%d\n", image.hasEmbeddedIcc);
        const auto& timing = result.timing;
        fprintf(report, "ippStillDirectPreview=1\nippStillReadMs=%.3f\nippStillPrepareMs=%.3f\n"
                        "ippStillConvertMs=%.3f\nippStillPreviewMs=%.3f\nippStillLargestSourceCopy=%llu\n",
                timing.ippStillReadMs, timing.ippStillPrepareMs, timing.ippStillConvertMs,
                timing.ippStillPreviewMs, static_cast<unsigned long long>(timing.ippStillLargestSourceCopy));
        fprintf(report, "ippStillRangeReadBytes=%llu\n",
                static_cast<unsigned long long>(timing.ippStillRangeReadBytes));
    }
    fprintf(report, "page=%u\nforcedWin10Compat=%d\nippStillAv1WicAttempted=%d\n", options.page,
            windows10BaselineForced(), result.timing.ippStillAv1WicAttempted);
    if (archive) {
        const auto name = request.archive ? fs::path(request.archive.item().name).u8string() : std::u8string{};
        fprintf(report, "archiveIndex=%u\narchiveEntries=%zu\narchiveEntry=%s\n", options.archiveIndex, entries,
                reinterpret_cast<const char*>(name.c_str()));
    }
    if (options.source) {
        if (image.photoshopSource != PhotoshopSource::None) {
            const auto& ps = image.photoshopInfo;
            fprintf(report, "photoshopVersion=%u\nphotoshopMode=%u\nphotoshopBits=%u\nphotoshopChannels=%u\n"
                            "photoshopLayers=%u\nphotoshopCompression=%u\nphotoshopDpiX=%u\nphotoshopDpiY=%u\n",
                    ps.version, ps.mode, ps.bits, ps.channels, ps.layers, ps.compression, ps.dpiX, ps.dpiY);
        }
        const auto description = fs::path(result.error).u8string();
        fprintf(report, "rawMode=%d\nphotoshopSource=%d\ndocumentWidth=%u\ndocumentHeight=%u\npreviewOnly=%d\n"
                        "detectedExtension=%ls\nerror=%s\n", static_cast<int>(request.rawMode),
                static_cast<int>(image.photoshopSource), image.documentWidth, image.documentHeight, image.previewOnly(),
                image.detectedExtension.c_str(), reinterpret_cast<const char*>(description.c_str()));
    }
    bool exported = true;
    if (!options.exportPath.empty()) {
        auto status = ExportResult::FullSizeUnavailable;
        if (ok && !image.previewOnly()) {
            request.maxWidth = image.width;
            request.maxHeight = image.height;
            request.advancedColor = request.cachePngRows = false;
            request.verifiedArchiveData = image.archiveData;
            request.ippStillSingleFrame = image.ippStillSingleFrame();
            status = exportFullPicture({.input = std::move(request), .temp = image.archiveTemp,
                                       .nativeRows = image.nativeRows, .sourceRevision = revision,
                                       .sourceFileRevision = image.ippStillRevision, .target = options.exportPath,
                                       .width = image.width, .height = image.height}, generation);
        }
        exported = status == ExportResult::Saved;
        const auto* description = status == ExportResult::Saved ? "saved" :
            status == ExportResult::SourceChanged ? "source-changed" :
            status == ExportResult::FullSizeUnavailable ? "full-size-unavailable" : "write-failed";
        fprintf(report, "exportStatus=%s\n", description);
    }
    if (options.linearColor) {
        const auto& linear = image.preview.linear;
        fprintf(report, "animationFirstDelay=%u\nlinearImage=%d\nhdrImage=%d\n", image.animationFirstDelay,
                linear != nullptr, linear && linear->hdr);
        if (linear) {
            const auto* center = linear->rgba.data() +
                (static_cast<size_t>(linear->height / 2) * linear->width + linear->width / 2) * 4;
            fprintf(report, "linearPeakNits=%.2f\nlinearCenter=%.6f,%.6f,%.6f,%.6f\n", linear->peakNits,
                halfToFloat(center[0]), halfToFloat(center[1]), halfToFloat(center[2]), halfToFloat(center[3]));
            const auto bytes = std::span(reinterpret_cast<const std::uint8_t*>(linear->rgba.data()),
                                         linear->rgba.size()*sizeof(std::uint16_t));
            fprintf(report, "linearWidth=%u\nlinearHeight=%u\nlinearDigest=%016llx\n",
                linear->width, linear->height, static_cast<unsigned long long>(probeDigest(bytes)));
        }
    }
    const bool animationOk = !options.animation || (ok && probeAnimation(report, file, image, options.linearColor));
    if (options.animation) fprintf(report, "animationPlayback=%s\n", animationOk ? "ok" : "failed");
    fclose(report);
    return ok && exported && animationOk ? 0 : 1;
}

} // namespace ippview::viewer
