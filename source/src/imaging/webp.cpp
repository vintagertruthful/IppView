#include "animation.h"
#include <cstring>

#ifdef IPPVIEW_WEBP
#include "wic_color.h"
#include <webp/demux.h>
#endif

namespace ippview {
unsigned readExifOrientation(std::span<const std::uint8_t> bytes) {
    if (bytes.size() >= 6 && std::memcmp(bytes.data(), "Exif\0\0", 6) == 0) bytes = bytes.subspan(6);
    if (bytes.size() < 8) return 1;
    const bool little = bytes[0] == 'I' && bytes[1] == 'I';
    if (!little && (bytes[0] != 'M' || bytes[1] != 'M')) return 1;
    const auto word = [&](size_t i) -> unsigned {
        return little ? bytes[i] | (bytes[i + 1] << 8) : (bytes[i] << 8) | bytes[i + 1];
    };
    const auto dword = [&](size_t i) -> std::uint32_t {
        return little ? word(i) | (word(i + 2) << 16) : (word(i) << 16) | word(i + 2);
    };
    if (word(2) != 42) return 1;
    const size_t offset = dword(4);
    if (offset < 8 || offset > bytes.size() - 2) return 1;
    const unsigned count = word(offset);
    if (count > (bytes.size() - offset - 2) / 12) return 1;
    for (unsigned n = 0; n < count; ++n) {
        const size_t i = offset + 2 + 12 * n;
        if (word(i) != 274 || word(i + 2) != 3 || dword(i + 4) != 1) continue;
        const unsigned value = word(i + 8);
        return value >= 1 && value <= 8 ? value : 1;
    }
    return 1;
}

#ifdef IPPVIEW_WEBP
namespace {

using Microsoft::WRL::ComPtr;

class WebpDecoder final : public AnimationDecoder {
public:
    bool open(const std::filesystem::path& path, std::uintmax_t fileBytes, bool autoExif, bool embeddedIcc,
              std::shared_ptr<const ArchiveData> archive = {});
    bool setOutputSize(unsigned w, unsigned h) override;
    AnimationFrame next(bool copyPixels) override;
private:
    bool copy(std::uint8_t* pixels, AnimationFrame& frame);

    // libwebp borrows the compressed data until the decoder is destroyed.
    std::shared_ptr<const ArchiveData> file_;
    std::unique_ptr<WebPAnimDecoder, decltype(&WebPAnimDecoderDelete)> decoder_{nullptr, WebPAnimDecoderDelete};
    ComPtr<IWICImagingFactory> factory_;
    ComPtr<IWICColorContext> profile_;
    unsigned sourceWidth_{}, sourceHeight_{};
    unsigned outputWidth_{}, outputHeight_{}, index_{}, plays_{};
    std::uint32_t timestamp_{};
    bool alpha_{};
    bool hasEmbeddedIcc_{};
};

bool WebpDecoder::open(const std::filesystem::path& path, std::uintmax_t fileBytes, bool autoExif, bool embeddedIcc,
                       std::shared_ptr<const ArchiveData> archive) {
    file_ = archive ? std::move(archive) : std::make_shared<ArchiveData>(readAnimationFile(path, fileBytes));
    if (file_->empty() || file_->size() != fileBytes || fileBytes > archiveEntryLimit) return false;
    WebPBitstreamFeatures features{};
    if (WebPGetFeatures(file_->data(), file_->size(), &features) != VP8_STATUS_OK ||
        features.width <= 0 || features.height <= 0 ||
        static_cast<std::uint64_t>(features.width) * features.height > animationPixelLimit) return false;
    WebPAnimDecoderOptions options;
    if (!WebPAnimDecoderOptionsInit(&options)) return false;
    options.color_mode = MODE_bgrA;
    const WebPData data{file_->data(), file_->size()};
    decoder_.reset(WebPAnimDecoderNew(&data, &options));
    WebPAnimInfo info{};
    if (!decoder_ || !WebPAnimDecoderGetInfo(decoder_.get(), &info) || !info.frame_count ||
        info.canvas_width != static_cast<unsigned>(features.width) ||
        info.canvas_height != static_cast<unsigned>(features.height)) return false;
    sourceWidth_ = info.canvas_width;
    sourceHeight_ = info.canvas_height;
    frameCount = info.frame_count;
    plays_ = features.has_animation ? info.loop_count : 1;
    alpha_ = features.has_alpha || features.has_animation;
    const auto* demux = WebPAnimDecoderGetDemuxer(decoder_.get());
    WebPChunkIterator exif{};
    if (autoExif && WebPDemuxGetChunk(demux, "EXIF", 1, &exif)) {
        exifOrientation = readExifOrientation({exif.chunk.bytes, exif.chunk.size});
        WebPDemuxReleaseChunkIterator(&exif);
    }
    width = exifOrientation >= 5 ? sourceHeight_ : sourceWidth_;
    height = exifOrientation >= 5 ? sourceWidth_ : sourceHeight_;
    WebPChunkIterator icc{};
    if (WebPDemuxGetChunk(demux, "ICCP", 1, &icc)) {
        hasEmbeddedIcc_ = icc.chunk.size != 0;
        if (embeddedIcc && hasEmbeddedIcc_ && icc.chunk.size <= 1024 * 1024 &&
            SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory_))) &&
            SUCCEEDED(factory_->CreateColorContext(&profile_)) &&
            FAILED(profile_->InitializeFromMemory(icc.chunk.bytes, static_cast<UINT>(icc.chunk.size))))
            profile_.Reset();
        WebPDemuxReleaseChunkIterator(&icc);
    }
    return true;
}

bool WebpDecoder::setOutputSize(unsigned w, unsigned h) {
    const auto bytes = static_cast<std::uint64_t>(w) * h * 4;
    const auto limit = frameCount == 1 ? webtoonPageByteLimit : previewByteLimit;
    if (!bytes || bytes > limit || w > width || h > height) return false;
    outputWidth_ = w;
    outputHeight_ = h;
    if ((w == width && h == height && exifOrientation == 1) || factory_) return true;
    return SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory_)));
}

bool WebpDecoder::copy(std::uint8_t* pixels, AnimationFrame& frame) {
    auto& output = frame.pixels;
    const bool scaled = outputWidth_ != width || outputHeight_ != height;
    if (!scaled && !profile_ && exifOrientation == 1) {
        output.bgra.assign(pixels, pixels + static_cast<size_t>(width) * height * 4);
        return true;
    }
    ComPtr<IWICBitmap> bitmap;
    if (FAILED(factory_->CreateBitmapFromMemory(sourceWidth_, sourceHeight_, GUID_WICPixelFormat32bppPBGRA,
                   sourceWidth_ * 4, sourceWidth_ * sourceHeight_ * 4, pixels, &bitmap))) return false;
    ComPtr<IWICBitmapSource> source = bitmap;
    if (scaled) {
        ComPtr<IWICBitmapScaler> scaler;
        const unsigned w = exifOrientation >= 5 ? outputHeight_ : outputWidth_;
        const unsigned h = exifOrientation >= 5 ? outputWidth_ : outputHeight_;
        if (FAILED(factory_->CreateBitmapScaler(&scaler)) ||
            FAILED(scaler->Initialize(source.Get(), w, h, WICBitmapInterpolationModeFant))) return false;
        source = scaler;
    }
    if (!applyOrientation(factory_.Get(), source, exifOrientation)) return false;
    output.bgra.resize(static_cast<size_t>(outputWidth_) * outputHeight_ * 4);
    const auto copyPixels = [&](IWICBitmapSource* input) {
        return SUCCEEDED(input->CopyPixels(nullptr, outputWidth_ * 4, static_cast<UINT>(output.bgra.size()), output.bgra.data()));
    };
    if (profile_) {
        auto managed = source;
        if (applyColor(factory_.Get(), managed, profile_.Get()) && copyPixels(managed.Get())) {
            frame.colorManaged = true;
            return true;
        }
    }
    return copyPixels(source.Get());
}

AnimationFrame WebpDecoder::next(bool copyPixels) {
    if (index_ == frameCount) {
        if (plays_ && --plays_ == 0) return {};
        WebPAnimDecoderReset(decoder_.get());
        index_ = 0;
        timestamp_ = 0;
    }
    std::uint8_t* pixels{};
    int timestamp{};
    if (!WebPAnimDecoderGetNext(decoder_.get(), &pixels, &timestamp)) return {};
    AnimationFrame result{{outputWidth_, outputHeight_, {}}, 0, alpha_};
    result.hasEmbeddedIcc = hasEmbeddedIcc_;
    if (copyPixels && !copy(pixels, result)) return {};
    const auto time = static_cast<std::uint32_t>(timestamp);
    result.delayMs = std::clamp(time - timestamp_, 20u, 0xffffffu);
    timestamp_ = time;
    ++index_;
    return result;
}

} // namespace
#endif

std::unique_ptr<AnimationDecoder> openWebpAnimation(const std::filesystem::path& path, std::uintmax_t fileBytes,
                                                    bool autoExif, bool embeddedIcc,
                                                    std::shared_ptr<const ArchiveData> archiveData) {
#ifdef IPPVIEW_WEBP
    auto result = std::make_unique<WebpDecoder>();
    if (result->open(path, fileBytes, autoExif, embeddedIcc, std::move(archiveData))) return result;
#else
    (void)archiveData;
    (void)path;
    (void)fileBytes;
    (void)autoExif;
    (void)embeddedIcc;
#endif
    return {};
}
} // namespace ippview
