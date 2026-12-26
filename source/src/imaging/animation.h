#pragma once

#include "image.h"
#include <functional>
#include <optional>

struct IWICImagingFactory;
struct IWICBitmapDecoder;
struct IWICBitmapFrameDecode;

namespace ippview {

inline constexpr std::uint64_t animationPixelLimit = 16ull * 1024 * 1024;
inline constexpr std::uintmax_t animationFileLimit = 64ull * 1024 * 1024;

struct AnimationRequest {
    std::filesystem::path path;
    std::uintmax_t fileBytes{};
    std::filesystem::file_time_type modified{};
    unsigned width{}, height{};
    AnimationFormat format{};
    std::uint64_t session{}, generation{};
    std::optional<unsigned> target;
    bool autoExif{true};
    bool embeddedIcc{true};
    bool advancedColor{};
    std::shared_ptr<const ArchiveData> archiveData;
    bool captureNativeDigest{};
    bool ippStillSequence{};
    std::shared_ptr<const JxlTimeline> jxlTimeline;
};

struct AnimationSample {
    std::int64_t pts{};
    std::uint64_t duration{};
    std::uint32_t timescale{};
    std::uint64_t nativeDigest{};
    bool operator==(const AnimationSample&) const = default;
};

struct AnimationFrame {
    PixelBuffer pixels;
    unsigned delayMs{};
    bool alpha{true};
    bool colorManaged{};
    unsigned index{};
    bool hasEmbeddedIcc{};
    bool toneMapped{};
    std::optional<AnimationSample> sample;
};

class AnimationDecoder {
public:
    virtual ~AnimationDecoder() = default;
    virtual bool setOutputSize(unsigned width, unsigned height) = 0;
    virtual AnimationFrame next(bool copyPixels = true) = 0;
    virtual bool canSeek() const { return false; }
    virtual AnimationFrame decodeAt(unsigned, bool copyPixels, const std::function<bool()>&) { return next(copyPixels); }
    virtual const wchar_t* backend() const { return nullptr; }
    unsigned width{}, height{}, frameCount{}, exifOrientation{1};
};

std::unique_ptr<AnimationDecoder> openGifAnimation(IWICImagingFactory* factory, IWICBitmapDecoder* decoder);
std::unique_ptr<AnimationDecoder> openMngAnimation(const AnimationRequest& request);
std::unique_ptr<AnimationDecoder> openAniAnimation(const std::filesystem::path& path, std::uintmax_t fileBytes,
                                                   std::span<const std::uint8_t> bytes, bool embeddedIcc,
                                                   IWICImagingFactory* factory = nullptr);
std::unique_ptr<AnimationDecoder> openApngAnimation(const std::filesystem::path& path, std::uintmax_t fileBytes,
                                                    bool embeddedIcc = true, bool advancedColor = false);
std::unique_ptr<AnimationDecoder> openWebpAnimation(const std::filesystem::path& path, std::uintmax_t fileBytes,
                                                    bool autoExif = true, bool embeddedIcc = true,
                                                    std::shared_ptr<const ArchiveData> archiveData = {});
#ifdef IPPVIEW_JXL
unsigned jxlTimelineScans();
std::unique_ptr<AnimationDecoder> openJxlAnimation(const AnimationRequest& request,
                                                   const std::function<bool()>& cancelled);
#endif
#ifdef IPPVIEW_IPPSTILL_SEQUENCE
std::unique_ptr<AnimationDecoder> openIppStillMotion(const std::filesystem::path& path,
    std::uint64_t start, std::uint64_t length,
    const std::function<bool()>& cancelled);
std::unique_ptr<AnimationDecoder> openIppStillAnimation(const AnimationRequest& request,
    const std::function<bool()>& cancelled);
bool readIppStillAnimationPreview(const DecodeRequest& request, Image& image,
    const std::function<bool()>& cancelled);
#endif
bool hasApngControl(const std::filesystem::path& path, unsigned* orientation = nullptr);
std::vector<std::uint8_t> readAnimationFile(const std::filesystem::path& path, std::uintmax_t fileBytes);
bool readAnimationPreview(AnimationDecoder& decoder, AnimationFormat format, const DecodeRequest& request, Image& image,
    const std::function<bool()>& cancelled = {});
bool readPngColorFrame(std::span<const std::uint8_t> bytes, unsigned sourceW, unsigned sourceH,
                       unsigned w, unsigned h, bool advanced, PixelBuffer& pixels, bool& hdr);
void blendAnimationRow(std::uint8_t* dst, const std::uint8_t* src, unsigned width);

bool readAnimationPixels(IWICImagingFactory* factory, IWICBitmapFrameDecode* frame,
                         unsigned width, unsigned height, PixelBuffer& pixels, bool& colorManaged,
                         bool embeddedIcc, bool& hasEmbeddedIcc);

class AnimationPlayback {
public:
    AnimationFrame operator()(const AnimationRequest& request, const std::atomic<std::uint64_t>& latest);
private:
    std::shared_ptr<const ArchiveData> backing_;
    std::unique_ptr<AnimationDecoder> decoder_;
    std::uint64_t session_{};
    unsigned nextIndex_{};
};

} // namespace ippview
