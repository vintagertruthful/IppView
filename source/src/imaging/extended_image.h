#pragma once

#include "image.h"
#include <wincodec.h>

namespace ippview {

enum class ExtendedFormat { None, Svg, Svgz, Jxl, Tga, Dds, Metafile };

inline constexpr std::wstring_view rawImageExtensions[]{
    L".cr2", L".cr3", L".nef", L".nrw", L".arw", L".sr2", L".srf", L".dng", L".raf",
    L".rw2", L".orf", L".pef", L".srw", L".ptx", L".rwl", L".3fr",
    L".kdc", L".erf", L".mef", L".iiq", L".fff",
};

inline constexpr std::uint64_t extendedPixelLimit = 90'000'000;
inline constexpr size_t extendedFileLimit = 256 << 20;

ExtendedFormat extendedFormat(std::wstring_view extension);
std::vector<std::uint8_t> readImageFile(const std::filesystem::path& file, size_t limit);
bool readExtendedPreview(ExtendedFormat format, const DecodeRequest& request,
                         const std::atomic<std::uint64_t>& latest, DecodeResult& result);
PixelBuffer readSvgRegion(const RegionRequest& request);

struct ExternalPixels {
    const std::uint8_t* data;
    unsigned width, height, stride;
    WICPixelFormatGUID format;
    std::span<const std::uint8_t> icc{};
    unsigned orientation{1};
};

bool copyExternalPixels(const ExternalPixels& pixels, const DecodeRequest& request, Image& image,
                        std::optional<PixelAlpha> full = {}, bool region = false);
bool readEmbeddedJpeg(std::span<std::uint8_t> jpeg, unsigned orientation, const DecodeRequest& request, Image& image);
bool readEmbeddedPng(std::span<const std::uint8_t> png, const DecodeRequest& request, Image& image);
#if defined(IPPVIEW_SYSTEM_CODECS) && defined(IPPVIEW_EXTENDED_CODECS)
bool readRawEmbeddedPreview(const DecodeRequest& request, const std::atomic<std::uint64_t>& latest, Image& image);
#endif

#ifdef IPPVIEW_JXL
bool readJxlPreview(const DecodeRequest& request, const std::atomic<std::uint64_t>& latest, DecodeResult& result);
PixelBuffer readJxlPicture(const DecodeRequest& request, const std::atomic<std::uint64_t>& latest, PixelAlpha alpha);
#endif

} // namespace ippview
