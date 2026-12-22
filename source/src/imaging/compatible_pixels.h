#pragma once

#include "extended_image.h"

namespace ippview {

inline constexpr std::uint64_t compatiblePixelLimit = 48'000'000;

struct CompatiblePixels {
    bool resize(unsigned width, unsigned height) {
        const auto count = static_cast<std::uint64_t>(width) * height;
        if (!count || count > compatiblePixelLimit) return false;
        w = width;
        h = height;
        bgra.resize(static_cast<size_t>(count) * 4, 255);
        return true;
    }

    void put(size_t index, unsigned red, unsigned green, unsigned blue, unsigned a = 255) {
        auto* pixel = bgra.data() + 4 * index;
        pixel[0] = static_cast<std::uint8_t>(blue);
        pixel[1] = static_cast<std::uint8_t>(green);
        pixel[2] = static_cast<std::uint8_t>(red);
        pixel[3] = static_cast<std::uint8_t>(a);
        alpha |= a != 255;
    }

    unsigned w{}, h{}, pages{1};
    bool alpha{}, managed{}, hdr{}, hasEmbeddedIcc{};
    WICPixelFormatGUID format{GUID_WICPixelFormat32bppBGRA};
    std::vector<std::uint8_t> bgra;
    std::vector<std::uint8_t> icc;
    std::shared_ptr<const LinearPixels> linear;
};

bool finishCompatiblePicture(CompatiblePixels& pixels, const DecodeRequest& request, Image& image,
                             std::optional<PixelAlpha> full, const wchar_t* backend);

bool readNetworkPreview(std::span<const std::uint8_t> bytes, bool mng, const DecodeRequest& request, Image& image);

#ifdef IPPVIEW_EXTRA_CODECS
bool readJpeg2000(std::span<const std::uint8_t> bytes, CompatiblePixels& image, std::wstring& error);
bool readFloatImage(std::span<const std::uint8_t> bytes, bool exr, const DecodeRequest& request, CompatiblePixels& image);
#endif

} // namespace ippview
