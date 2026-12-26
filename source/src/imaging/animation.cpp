#include "animation.h"

#include <cstring>
#include <fstream>
#include <wincodec.h>
#include <wrl/client.h>

namespace ippview {
namespace {

std::unique_ptr<AnimationDecoder> openAnimation(const AnimationRequest& request,
    [[maybe_unused]] const std::function<bool()>& cancelled) {
    switch (request.format) {
    case AnimationFormat::Mng: return openMngAnimation(request);
    case AnimationFormat::Ani: {
        const auto bytes = request.archiveData ? std::span<const std::uint8_t>(*request.archiveData) : std::span<const std::uint8_t>{};
        return openAniAnimation(request.path, request.fileBytes, bytes, request.embeddedIcc);
    }
    case AnimationFormat::Apng:
        return openApngAnimation(request.path, request.fileBytes, request.embeddedIcc, request.advancedColor);
    case AnimationFormat::Webp: return openWebpAnimation(request.path, request.fileBytes, request.autoExif,
                                                         request.embeddedIcc, request.archiveData);
#ifdef IPPVIEW_JXL
    case AnimationFormat::Jxl: return openJxlAnimation(request, cancelled);
#endif
    case AnimationFormat::Heif:
#ifdef IPPVIEW_IPPSTILL_SEQUENCE
        if (request.ippStillSequence) return openIppStillAnimation(request, cancelled);
#endif
        return {};
    case AnimationFormat::Gif: {
        Microsoft::WRL::ComPtr<IWICImagingFactory> factory;
        Microsoft::WRL::ComPtr<IWICBitmapDecoder> decoder;
        const auto bytes = request.archiveData ? std::span<const std::uint8_t>(*request.archiveData) : std::span<const std::uint8_t>{};
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) ||
            FAILED(openWicDecoder(factory.Get(), request.path, bytes, &decoder))) return {};
        GUID format{};
        if (FAILED(decoder->GetContainerFormat(&format)) || !IsEqualGUID(format, GUID_ContainerFormatGif)) return {};
        return openGifAnimation(factory.Get(), decoder.Get());
    }
    default: return {};
    }
}

} // namespace

void blendAnimationRow(std::uint8_t* dst, const std::uint8_t* src, unsigned width) {
    for (unsigned x = 0; x < width; ++x, src += 4, dst += 4) {
        if (src[3] == 255) std::memcpy(dst, src, 4);
        else if (src[3]) {
            for (unsigned channel = 0; channel < 4; ++channel)
                dst[channel] = static_cast<std::uint8_t>(src[channel] + (dst[channel] * (255 - src[3]) + 127) / 255);
        }
    }
}

std::vector<std::uint8_t> readAnimationFile(const std::filesystem::path& path, std::uintmax_t fileBytes) {
    if (!fileBytes || fileBytes > animationFileLimit) return {};
    std::ifstream file(path, std::ios::binary);
    if (!file) return {};
    std::vector<std::uint8_t> bytes(static_cast<size_t>(fileBytes));
    if (!file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) return {};
    return bytes;
}

bool readAnimationPreview(AnimationDecoder& decoder, AnimationFormat format, const DecodeRequest& request, Image& image,
    const std::function<bool()>& cancelled) {
    const auto [width, height] = previewSize(decoder.width, decoder.height, request.maxWidth, request.maxHeight);
    if (!decoder.setOutputSize(width, height)) return false;
    auto first = decoder.decodeAt(0, true, cancelled);
    if (first.pixels.bgra.empty()) return false;
    image.width = decoder.width;
    image.height = decoder.height;
    image.alpha = first.alpha;
    image.colorManaged = first.colorManaged;
    image.hasEmbeddedIcc = first.hasEmbeddedIcc;
    image.toneMapped = first.toneMapped;
    image.exifOrientation = decoder.exifOrientation;
    image.animation = format;
    image.animationFrames = decoder.frameCount;
    image.animationFirstDelay = first.delayMs;
    image.preview = std::move(first.pixels);
    image.backend = decoder.backend() ? decoder.backend() : format == AnimationFormat::Webp ? L"libwebp" :
                    format == AnimationFormat::Mng ? L"IppView MNG" :
                    format == AnimationFormat::Ani ? L"Windows Imaging Component (ANI)" :
                    L"Windows Imaging Component";
    return true;
}

AnimationFrame AnimationPlayback::operator()(const AnimationRequest& request, const std::atomic<std::uint64_t>& latest) {
    const auto cancelled = [&] { return latest.load(std::memory_order_relaxed) != request.generation; };
    if (!request.session || session_ != request.session || !decoder_ ||
        (request.target && !decoder_->canSeek() && *request.target < nextIndex_)) {
        decoder_.reset();
        backing_.reset();
        session_ = 0;
        nextIndex_ = 0;
        if (!request.session || cancelled()) return {};
        std::error_code error;
        if (!request.archiveData && (std::filesystem::file_size(request.path, error) != request.fileBytes || error ||
            std::filesystem::last_write_time(request.path, error) != request.modified || error)) return {};
        auto decoder = openAnimation(request, cancelled);
        if (!decoder || decoder->frameCount < 2 || !decoder->setOutputSize(request.width, request.height) ||
            cancelled()) return {};
        if (!request.target) {
            if (!decoder->canSeek() && !decoder->decodeAt(0, false, cancelled).delayMs) return {};
            nextIndex_ = 1;
        }
        backing_ = request.archiveData;
        decoder_ = std::move(decoder);
        session_ = request.session;
    }
    if (!decoder_ || (request.target && *request.target >= decoder_->frameCount)) return {};
    if (request.target && decoder_->canSeek()) nextIndex_ = *request.target;
    if (nextIndex_ == decoder_->frameCount) nextIndex_ = 0;
    // Disposal and blending may depend on every intervening frame. Only copy the requested image.
    while (!cancelled()) {
        const bool capture = !request.target || nextIndex_ == *request.target;
        AnimationFrame frame;
        try {
            frame = decoder_->decodeAt(nextIndex_, capture, cancelled);
        } catch (...) {
            decoder_.reset();
            backing_.reset();
            throw;
        }
        if (decoder_->canSeek() && cancelled()) return {};
        if (!frame.delayMs || (capture && frame.pixels.bgra.empty())) {
            decoder_.reset();
            backing_.reset();
            return {};
        }
        frame.index = nextIndex_++;
        if (capture) return frame;
    }
    return {};
}

} // namespace ippview
