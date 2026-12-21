#include "animation.h"

#include <wincodec.h>
#include <wrl/client.h>

#include <array>
#include <cstring>
#include <optional>
#include <string_view>

namespace ippview {
namespace {

using Microsoft::WRL::ComPtr;

struct MetadataValue {
    PROPVARIANT value{};
    ~MetadataValue() { PropVariantClear(&value); }
};

unsigned number(IWICMetadataQueryReader* reader, const wchar_t* name, unsigned fallback = 0) {
    MetadataValue entry;
    if (!reader || FAILED(reader->GetMetadataByName(name, &entry.value))) return fallback;
    switch (entry.value.vt) {
    case VT_UI1: return entry.value.bVal;
    case VT_UI2: return entry.value.uiVal;
    case VT_BOOL: return entry.value.boolVal != VARIANT_FALSE;
    default: return fallback;
    }
}

std::optional<unsigned> loopExtension(IWICMetadataQueryReader* reader, const std::wstring& path) {
    MetadataValue app, data;
    if (FAILED(reader->GetMetadataByName((path + L"/Application").c_str(), &app.value)) ||
        app.value.vt != (VT_VECTOR | VT_UI1) || app.value.caub.cElems != 11) return {};
    const std::string_view name(reinterpret_cast<const char*>(app.value.caub.pElems), 11);
    if (name != "NETSCAPE2.0" && name != "ANIMEXTS1.0") return {};
    if (FAILED(reader->GetMetadataByName((path + L"/Data").c_str(), &data.value)) ||
        data.value.vt != (VT_VECTOR | VT_UI1) || data.value.caub.cElems < 4) return {};
    const auto* bytes = data.value.caub.pElems;
    if (bytes[0] != 3 || bytes[1] != 1) return {};
    const unsigned repeats = bytes[2] | (static_cast<unsigned>(bytes[3]) << 8);
    return repeats ? repeats + 1 : 0;
}

unsigned totalPlays(IWICMetadataQueryReader* reader) {
    if (!reader) return 1;
    if (const auto standard = loopExtension(reader, L"/appext")) return *standard;
    ComPtr<IEnumString> paths;
    if (FAILED(reader->GetEnumerator(&paths))) return 1;
    LPOLESTR path{};
    while (paths->Next(1, &path, nullptr) == S_OK) {
        const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> owned(path, CoTaskMemFree);
        if (std::wstring_view(path).ends_with(L"appext")) {
            if (const auto extended = loopExtension(reader, path)) return *extended;
        }
    }
    return 1;
}

using Color = std::array<std::uint8_t, 4>;

Color backgroundColor(IWICImagingFactory* factory, IWICBitmapDecoder* decoder, IWICMetadataQueryReader* reader) {
    if (!number(reader, L"/logscrdesc/GlobalColorTableFlag")) return {};
    ComPtr<IWICPalette> palette;
    std::array<WICColor, 256> colors{};
    UINT count{};
    const unsigned index = number(reader, L"/logscrdesc/BackgroundColorIndex", 256);
    if (FAILED(factory->CreatePalette(&palette)) || FAILED(decoder->CopyPalette(palette.Get())) ||
        FAILED(palette->GetColors(static_cast<UINT>(colors.size()), colors.data(), &count)) || index >= count) return {};
    const auto color = colors[index];
    return {static_cast<std::uint8_t>(color), static_cast<std::uint8_t>(color >> 8),
            static_cast<std::uint8_t>(color >> 16), 255};
}

class GifCanvas {
public:
    bool open(IWICImagingFactory* factory, IWICBitmapDecoder* decoder);
    bool setOutputSize(unsigned outputWidth, unsigned outputHeight);
    bool compose(unsigned index, unsigned& delayMs, bool& transparent);

    unsigned width{}, height{}, frames{}, plays{1};
    PixelBuffer pixels;

private:
    struct Region {
        unsigned x{}, y{}, width{}, height{};
    };
    static unsigned mapEdge(unsigned edge, unsigned output, unsigned input) {
        return static_cast<unsigned>((static_cast<std::uint64_t>(edge) * output + input / 2) / input);
    }
    std::uint8_t* row(Region region, unsigned y) {
        return pixels.bgra.data() + (static_cast<size_t>(region.y + y) * pixels.width + region.x) * 4;
    }
    void fill(Region region, Color color);
    bool readPatch(IWICBitmapFrameDecode* frame, unsigned sourceWidth, unsigned sourceHeight, Region area, bool cropped);

    ComPtr<IWICImagingFactory> factory_;
    ComPtr<IWICBitmapDecoder> decoder_;
    Color background_{}, previousBackground_{};
    Region previousRegion_{};
    unsigned previousDisposal_{};
    std::vector<std::uint8_t> restore_, patch_;
};

bool GifCanvas::open(IWICImagingFactory* factory, IWICBitmapDecoder* decoder) {
    factory_ = factory;
    decoder_ = decoder;
    if (FAILED(decoder->GetFrameCount(&frames)) || !frames) return false;
    ComPtr<IWICMetadataQueryReader> meta;
    decoder->GetMetadataQueryReader(&meta);
    width = number(meta.Get(), L"/logscrdesc/Width");
    height = number(meta.Get(), L"/logscrdesc/Height");
    if (!width || !height) {
        ComPtr<IWICBitmapFrameDecode> first;
        if (FAILED(decoder->GetFrame(0, &first)) || FAILED(first->GetSize(&width, &height))) return false;
    }
    if (!width || !height || static_cast<std::uint64_t>(width) * height > animationPixelLimit) return false;
    background_ = backgroundColor(factory, decoder, meta.Get());
    if (frames > 1) plays = totalPlays(meta.Get());
    return true;
}

bool GifCanvas::setOutputSize(unsigned outputWidth, unsigned outputHeight) {
    const auto bytes = static_cast<std::uint64_t>(outputWidth) * outputHeight * 4;
    if (!bytes || bytes > previewByteLimit || outputWidth > width || outputHeight > height) return false;
    pixels = {outputWidth, outputHeight, std::vector<std::uint8_t>(static_cast<size_t>(bytes))};
    return true;
}

void GifCanvas::fill(Region region, Color color) {
    if (!region.width) return;
    for (unsigned y = 0; y < region.height; ++y) {
        auto* dst = row(region, y);
        if (color[3] == 0) {
            std::memset(dst, 0, region.width * 4);
        } else {
            for (unsigned x = 0; x < region.width; ++x, dst += 4) std::memcpy(dst, color.data(), 4);
        }
    }
}

bool GifCanvas::readPatch(IWICBitmapFrameDecode* frame, unsigned sourceWidth, unsigned sourceHeight, Region area, bool cropped) {
    ComPtr<IWICBitmapSource> source = frame;
    if (cropped) {
        const WICRect crop{0, 0, static_cast<INT>(sourceWidth), static_cast<INT>(sourceHeight)};
        ComPtr<IWICBitmapClipper> clipper;
        if (FAILED(factory_->CreateBitmapClipper(&clipper)) ||
            FAILED(clipper->Initialize(source.Get(), &crop))) return false;
        source = clipper;
    }
    ComPtr<IWICFormatConverter> converter;
    if (FAILED(factory_->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(source.Get(), GUID_WICPixelFormat32bppPBGRA,
                   WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom))) return false;
    source = converter;
    if (sourceWidth != area.width || sourceHeight != area.height) {
        ComPtr<IWICBitmapScaler> scaler;
        if (FAILED(factory_->CreateBitmapScaler(&scaler)) ||
            FAILED(scaler->Initialize(source.Get(), area.width, area.height, WICBitmapInterpolationModeFant))) return false;
        source = scaler;
    }
    patch_.resize(static_cast<size_t>(area.width) * area.height * 4);
    return SUCCEEDED(source->CopyPixels(nullptr, area.width * 4, static_cast<UINT>(patch_.size()), patch_.data()));
}

bool GifCanvas::compose(unsigned index, unsigned& delayMs, bool& transparent) {
    ComPtr<IWICBitmapFrameDecode> frame;
    unsigned frameWidth{}, frameHeight{};
    if (FAILED(decoder_->GetFrame(index, &frame)) || FAILED(frame->GetSize(&frameWidth, &frameHeight)) ||
        static_cast<std::uint64_t>(frameWidth) * frameHeight > animationPixelLimit) return false;
    ComPtr<IWICMetadataQueryReader> meta;
    frame->GetMetadataQueryReader(&meta);
    const unsigned x = std::min(width, number(meta.Get(), L"/imgdesc/Left"));
    const unsigned y = std::min(height, number(meta.Get(), L"/imgdesc/Top"));
    const unsigned takeWidth = std::min(frameWidth, width - x);
    const unsigned takeHeight = std::min(frameHeight, height - y);
    const unsigned left = mapEdge(x, pixels.width, width), top = mapEdge(y, pixels.height, height);
    const Region area{left, top, mapEdge(x + takeWidth, pixels.width, width) - left,
                                  mapEdge(y + takeHeight, pixels.height, height) - top};
    if (area.width && area.height && !readPatch(frame.Get(), takeWidth, takeHeight, area,
                                               takeWidth != frameWidth || takeHeight != frameHeight)) return false;

    const bool hasTransparency = number(meta.Get(), L"/grctlext/TransparencyFlag") != 0;
    const Color clear = hasTransparency ? Color{} : background_;
    if (index == 0) {
        fill({0, 0, pixels.width, pixels.height}, clear);
    } else if (previousDisposal_ == 2) {
        fill(previousRegion_, previousBackground_);
    } else if (previousDisposal_ == 3 && previousRegion_.width) {
        const size_t bytes = static_cast<size_t>(previousRegion_.width) * 4;
        for (unsigned line = 0; line < previousRegion_.height; ++line)
            std::memcpy(row(previousRegion_, line), restore_.data() + line * bytes, bytes);
    }

    previousDisposal_ = number(meta.Get(), L"/grctlext/Disposal");
    previousRegion_ = area;
    previousBackground_ = clear;
    const size_t stride = static_cast<size_t>(area.width) * 4;
    if (area.width && area.height) {
        if (previousDisposal_ == 3) restore_.resize(stride * area.height);
        for (unsigned line = 0; line < area.height; ++line) {
            auto* dst = row(area, line);
            const auto* src = patch_.data() + line * stride;
            if (previousDisposal_ == 3) std::memcpy(restore_.data() + line * stride, dst, stride);
            if (hasTransparency) blendAnimationRow(dst, src, area.width);
            else std::memcpy(dst, src, stride);
        }
    }
    const unsigned delay = number(meta.Get(), L"/grctlext/Delay");
    delayMs = delay <= 1 ? 100 : delay * 10;
    transparent = hasTransparency || background_[3] == 0;
    return true;
}
class GifDecoder final : public AnimationDecoder {
public:
    bool open(IWICImagingFactory* factory, IWICBitmapDecoder* decoder) {
        if (!canvas_.open(factory, decoder)) return false;
        width = canvas_.width;
        height = canvas_.height;
        frameCount = canvas_.frames;
        return true;
    }
    bool setOutputSize(unsigned w, unsigned h) override { return canvas_.setOutputSize(w, h); }
    AnimationFrame next(bool copyPixels) override {
        if (index_ == frameCount) {
            if (canvas_.plays && --canvas_.plays == 0) return {};
            index_ = 0;
        }
        unsigned delay{};
        bool transparent{};
        if (!canvas_.compose(index_++, delay, transparent)) return {};
        return {copyPixels ? canvas_.pixels : PixelBuffer{}, delay, transparent || frameCount > 1};
    }
private:
    GifCanvas canvas_;
    unsigned index_{};
};
} // namespace

std::unique_ptr<AnimationDecoder> openGifAnimation(IWICImagingFactory* factory, IWICBitmapDecoder* decoder) {
    auto result = std::make_unique<GifDecoder>();
    if (!result->open(factory, decoder)) return {};
    return result;
}

} // namespace ippview
