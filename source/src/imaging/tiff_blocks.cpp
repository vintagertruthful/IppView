#include "tiff.h"
#include "tiff_area.h"
#include "linear_color.h"

#include <tiffio.h>
#ifdef IPPVIEW_LCMS
#include <lcms2.h>
#endif
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>

namespace ippview {
namespace {

constexpr unsigned maxDimension = 1048576;
constexpr tmsize_t blockByteLimit = 2 * 1024 * 1024;
constexpr tmsize_t libraryByteLimit = 8 * 1024 * 1024;

bool hasTiffSignature(const std::filesystem::path& path) {
    FILE* raw{};
    if (_wfopen_s(&raw, path.c_str(), L"rb") != 0) return false;
    const std::unique_ptr<FILE, decltype(&fclose)> file(raw, fclose);
    std::array<unsigned char, 4> header{};
    if (std::fread(header.data(), 1, header.size(), file.get()) != header.size()) return false;
    return (header[0] == 'I' && header[1] == 'I' && (header[2] == 42 || header[2] == 43) && header[3] == 0) ||
           (header[0] == 'M' && header[1] == 'M' && header[2] == 0 && (header[3] == 42 || header[3] == 43));
}

int quietTiff(TIFF*, void*, const char*, const char*, va_list) { return 1; }

// An 8-bit sRGB matrix profile maps identically to the display buffer. Check
// the D50-adapted colorants and all three curves, never the profile name.
bool isSrgbMatrixProfile(const void* profile, std::uint32_t size) {
    if (!profile || size < 132 || size > blockByteLimit) return false;
    const auto* bytes = static_cast<const std::uint8_t*>(profile);
    const auto word = [](const std::uint8_t* p) {
        return (static_cast<std::uint32_t>(p[0]) << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
    };
    if (word(bytes) != size || bytes[8] != 4 || std::memcmp(bytes + 12, "mntrRGB XYZ ", 12) ||
        std::memcmp(bytes + 36, "acsp", 4)) return false;
    const unsigned count = word(bytes + 128);
    if (count > 128 || count > (size - 132) / 12) return false;

    constexpr std::array<std::string_view, 7> names{"wtpt", "rXYZ", "gXYZ", "bXYZ", "rTRC", "gTRC", "bTRC"};
    constexpr double xyz[][3]{{0.9642, 1.0, 0.8249}, {0.43604, 0.22249, 0.01392},
                              {0.38512, 0.71690, 0.09706}, {0.14305, 0.06061, 0.71393}};
    constexpr double curve[]{2.4, 1 / 1.055, 0.055 / 1.055, 1 / 12.92, 0.04045};
    const auto matches = [&](const std::uint8_t* data, std::span<const double> values) {
        for (size_t i = 0; i < values.size(); ++i)
            if (std::abs(word(data + 4 * i) - values[i] * 65536.0) > 1.0) return false;
        return true;
    };
    std::array<bool, names.size()> seen{};
    for (unsigned i = 0; i < count; ++i) {
        const auto* entry = bytes + 132 + i * 12;
        const std::string_view name(reinterpret_cast<const char*>(entry), 4);
        const unsigned offset = word(entry + 4), length = word(entry + 8);
        if (offset < 132 + count * 12 || offset % 4 || offset > size || length < 8 || length > size - offset ||
            name.starts_with("A2B") || name.starts_with("D2B")) return false;
        const auto it = std::ranges::find(names, name);
        if (it == names.end()) continue;
        const size_t index = it - names.begin();
        if (seen[index]) return false;
        seen[index] = true;
        const auto* data = bytes + offset;
        if (index < 4) {
            if (length != 20 || std::memcmp(data, "XYZ ", 4) || !matches(data + 8, xyz[index])) return false;
        } else if (length != 32 || std::memcmp(data, "para", 4) || word(data + 8) != 0x00030000 ||
                   !matches(data + 12, curve)) return false;
    }
    return std::ranges::find(seen, false) == seen.end();
}

using ColorTable = std::array<std::array<std::uint8_t, 4>, 256>;

template <unsigned channels, unsigned sampleBytes, bool premultiplied = false>
void convertRow(const unsigned* offsets, const unsigned* end, const std::uint8_t* row,
                std::uint8_t* dest, std::uint8_t grayMask, size_t channelOffset, const ColorTable&) {
    const auto sample = [](const std::uint8_t* src) -> std::uint8_t {
        if constexpr (sampleBytes == 1) {
            return *src;
        } else {
            std::uint16_t value{};
            // libtiff returns 16-bit samples in native byte order.
            std::memcpy(&value, src, sizeof(value));
            return static_cast<std::uint8_t>((static_cast<unsigned>(value) + 128) / 257);
        }
    };
    for (; offsets != end; ++offsets, dest += 4) {
        const auto* src = row + *offsets;
        if constexpr (channels == 1) {
            const auto gray = static_cast<std::uint8_t>(sample(src) ^ grayMask);
            dest[0] = dest[1] = dest[2] = gray;
        } else {
            dest[0] = sample(src + 2 * channelOffset);
            dest[1] = sample(src + channelOffset);
            dest[2] = sample(src);
            if constexpr (channels == 4) {
                const unsigned k = 255 - sample(src + 3 * channelOffset);
                for (unsigned c = 0; c < 3; ++c)
                    dest[c] = static_cast<std::uint8_t>(((255 - dest[c]) * k + 127) / 255);
            }
        }
        if constexpr (premultiplied) {
            dest[3] = sample(src + 3 * channelOffset);
            for (unsigned c = 0; c < 3; ++c) dest[c] = std::min(dest[c], dest[3]);
        } else dest[3] = 255;
    }
}

template <unsigned bits, bool msbFirst>
void convertIndexedRow(const unsigned* offsets, const unsigned* end, const std::uint8_t* row,
                       std::uint8_t* dest, std::uint8_t, size_t, const ColorTable& colors) {
    for (; offsets != end; ++offsets, dest += 4) {
        constexpr unsigned perByte = 8 / bits;
        const unsigned bit = (*offsets % perByte) * bits;
        const unsigned shift = msbFirst ? 8 - bits - bit : bit;
        const unsigned index = (row[*offsets / perByte] >> shift) & ((1u << bits) - 1);
        std::memcpy(dest, colors[index].data(), 4);
    }
}

struct BlockSource {
    std::unique_ptr<TIFF, decltype(&TIFFClose)> file{nullptr, TIFFClose};
    unsigned width{}, height{}, pages{}, blockWidth{}, blockHeight{};
    unsigned pixelBytes{};
    unsigned stride{};
    unsigned planes{1}, sampleBytes{}, samples{};
    std::uint8_t grayMask{};
    ColorTable colors{};
    decltype(&convertRow<1, 1>) convert{};
    bool tiled{}, floating{}, alpha{}, associatedAlpha{}, hasProfile{}, srgbProfile{}, cmykManaged{};
#ifdef IPPVIEW_LCMS
    std::unique_ptr<void, decltype(&cmsDeleteTransform)> cmyk{nullptr, cmsDeleteTransform};
#endif

    bool open(const std::filesystem::path& path, unsigned page, bool embeddedIcc, const auto& cancelled);
    bool selectPage(unsigned page, const auto& cancelled);
    PixelBuffer read(ImageRegion region, unsigned outWidth, unsigned outHeight, bool nativeColor, const auto& cancelled) const;
};

bool BlockSource::selectPage(unsigned page, const auto& cancelled) {
    std::uint64_t selected{};
    for (unsigned visited = 0; visited < 256 && !cancelled(); ++visited) {
        std::uint32_t type{};
        TIFFGetField(file.get(), TIFFTAG_SUBFILETYPE, &type);
        if (!(type & (FILETYPE_REDUCEDIMAGE | FILETYPE_MASK))) {
            if (pages == page) selected = TIFFCurrentDirOffset(file.get());
            ++pages;
        }
        if (TIFFLastDirectory(file.get())) {
            return selected && (TIFFCurrentDirOffset(file.get()) == selected || TIFFSetSubDirectory(file.get(), selected));
        }
        if (!TIFFReadDirectory(file.get())) return false;
    }
    return false;
}

bool BlockSource::open(const std::filesystem::path& path, unsigned page, bool embeddedIcc, const auto& cancelled) {
    const std::unique_ptr<TIFFOpenOptions, decltype(&TIFFOpenOptionsFree)> options(TIFFOpenOptionsAlloc(), TIFFOpenOptionsFree);
    if (!options || cancelled()) return false;
    TIFFOpenOptionsSetMaxSingleMemAlloc(options.get(), blockByteLimit);
    TIFFOpenOptionsSetMaxCumulatedMemAlloc(options.get(), libraryByteLimit);
    TIFFOpenOptionsSetErrorHandlerExtR(options.get(), quietTiff, nullptr);
    TIFFOpenOptionsSetWarningHandlerExtR(options.get(), quietTiff, nullptr);
    // Disable file mapping and defer block table reads.
    file.reset(TIFFOpenWExt(path.c_str(), "rOm", options.get()));
    if (!file || !selectPage(page, cancelled)) return false;

    auto* tiff = file.get();
    std::uint16_t bits{}, fileSamples{}, planar{}, compression{}, color{}, orientation{}, sampleFormat{}, extras{};
    std::uint16_t* extraInfo{};
    std::uint32_t profileSize{};
    void* profile{};
    TIFFGetFieldDefaulted(tiff, TIFFTAG_BITSPERSAMPLE, &bits);
    TIFFGetFieldDefaulted(tiff, TIFFTAG_SAMPLESPERPIXEL, &fileSamples);
    TIFFGetFieldDefaulted(tiff, TIFFTAG_PLANARCONFIG, &planar);
    TIFFGetFieldDefaulted(tiff, TIFFTAG_COMPRESSION, &compression);
    TIFFGetFieldDefaulted(tiff, TIFFTAG_ORIENTATION, &orientation);
    TIFFGetFieldDefaulted(tiff, TIFFTAG_SAMPLEFORMAT, &sampleFormat);
    if (!TIFFGetField(tiff, TIFFTAG_PHOTOMETRIC, &color) ||
        (planar != PLANARCONFIG_CONTIG && planar != PLANARCONFIG_SEPARATE) || orientation != ORIENTATION_TOPLEFT ||
        (sampleFormat != SAMPLEFORMAT_UINT && sampleFormat != SAMPLEFORMAT_IEEEFP) ||
        !TIFFGetField(tiff, TIFFTAG_IMAGEWIDTH, &width) || !TIFFGetField(tiff, TIFFTAG_IMAGELENGTH, &height) ||
        !width || !height || width > maxDimension || height > maxDimension) return false;
    samples = fileSamples;
    TIFFGetField(tiff, TIFFTAG_EXTRASAMPLES, &extras, &extraInfo);
    hasProfile = TIFFGetField(tiff, TIFFTAG_ICCPROFILE, &profileSize, &profile) != 0;
    const bool rgba = bits == 8 && color == PHOTOMETRIC_RGB && samples == 4 && extras == 1 &&
        extraInfo && extraInfo[0] == EXTRASAMPLE_ASSOCALPHA && TIFFIsBigTIFF(tiff);
    if (hasProfile && embeddedIcc && color != PHOTOMETRIC_SEPARATED) {
        if (!TIFFIsBigTIFF(tiff) || color != PHOTOMETRIC_RGB || (samples != 3 && !rgba) || bits != 8 ||
            !isSrgbMatrixProfile(profile, profileSize)) return false;
        srgbProfile = true;
    }
    const bool gray = samples == 1 && (color == PHOTOMETRIC_MINISBLACK || color == PHOTOMETRIC_MINISWHITE);
    const bool bilevel = gray && bits == 1;
    const bool packedGray = gray && (bits == 1 || bits == 2 || bits == 4);
    if (sampleFormat == SAMPLEFORMAT_IEEEFP) {
        if ((bits != 16 && bits != 32) || (hasProfile && embeddedIcc)) return false;
        const unsigned channels = color == PHOTOMETRIC_RGB ? 3 : color == PHOTOMETRIC_MINISBLACK ? 1 : 0;
        if (!channels || (extras && (extras != 1 || !extraInfo ||
            (extraInfo[0] != EXTRASAMPLE_ASSOCALPHA && extraInfo[0] != EXTRASAMPLE_UNASSALPHA))) ||
            samples != channels + extras) return false;
        floating = true;
        alpha = extras != 0;
        associatedAlpha = alpha && extraInfo[0] == EXTRASAMPLE_ASSOCALPHA;
    } else if (rgba) {
        alpha = true;
        convert = convertRow<3, 1, true>;
    } else if (extras) {
        return false;
    } else if (packedGray || (samples == 1 && color == PHOTOMETRIC_PALETTE &&
                    (bits == 1 || bits == 2 || bits == 4 || bits == 8))) {
        const bool msb = TIFFIsMSB2LSB(tiff) != 0;
        switch (bits) {
        case 1: convert = msb ? convertIndexedRow<1, true> : convertIndexedRow<1, false>; break;
        case 2: convert = msb ? convertIndexedRow<2, true> : convertIndexedRow<2, false>; break;
        case 4: convert = msb ? convertIndexedRow<4, true> : convertIndexedRow<4, false>; break;
        default: convert = convertIndexedRow<8, true>; break;
        }
        if (packedGray) {
            const unsigned levels = 1u << bits;
            const unsigned invert = color == PHOTOMETRIC_MINISWHITE ? 255u : 0u;
            for (unsigned i = 0; i < levels; ++i) {
                const auto value = static_cast<std::uint8_t>((i * 255 / (levels - 1)) ^ invert);
                colors[i] = {value, value, value, 255};
            }
        } else {
            const std::uint16_t *red{}, *green{}, *blue{};
            if (!TIFFGetField(tiff, TIFFTAG_COLORMAP, &red, &green, &blue) || !red || !green || !blue) return false;
            const auto byte = [](std::uint16_t v) { return static_cast<std::uint8_t>((v + 128u) / 257u); };
            for (unsigned i = 0; i < (1u << bits); ++i)
                colors[i] = {byte(blue[i]), byte(green[i]), byte(red[i]), 255};
        }
    } else if (gray && (bits == 8 || bits == 16)) {
        convert = bits == 8 ? convertRow<1, 1> : convertRow<1, 2>;
        grayMask = color == PHOTOMETRIC_MINISWHITE ? 255 : 0;
    } else if (samples == 3 && color == PHOTOMETRIC_RGB && (bits == 8 || bits == 16)) {
        convert = bits == 8 ? convertRow<3, 1> : convertRow<3, 2>;
    } else if (samples == 4 && color == PHOTOMETRIC_SEPARATED && (bits == 8 || bits == 16)) {
        std::uint16_t inkSet{};
        TIFFGetFieldDefaulted(tiff, TIFFTAG_INKSET, &inkSet);
        if (inkSet != INKSET_CMYK) return false;
        convert = bits == 8 ? convertRow<4, 1> : convertRow<4, 2>;
        if (hasProfile && embeddedIcc) {
#ifdef IPPVIEW_LCMS
            if (!profile || !profileSize || profileSize > 4 * 1024 * 1024) return false;
            const std::unique_ptr<void, decltype(&cmsCloseProfile)> input(cmsOpenProfileFromMem(profile, profileSize), cmsCloseProfile);
            const std::unique_ptr<void, decltype(&cmsCloseProfile)> output(cmsCreate_sRGBProfile(), cmsCloseProfile);
            if (!input || !output || cmsGetColorSpace(input.get()) != cmsSigCmykData) return false;
            cmyk.reset(cmsCreateTransform(input.get(), bits == 8 ? TYPE_CMYK_8 : TYPE_CMYK_16,
                                          output.get(), TYPE_BGR_8, INTENT_RELATIVE_COLORIMETRIC, 0));
            if (!cmyk) return false;
            cmykManaged = true;
#else
            return false;
#endif
        }
    } else {
        return false;
    }
    planes = planar == PLANARCONFIG_SEPARATE ? samples : 1;
    sampleBytes = bits / 8u;
    pixelBytes = samples / planes * sampleBytes;
    const bool fax = bilevel && (compression == COMPRESSION_CCITTRLE ||
        compression == COMPRESSION_CCITTFAX3 || compression == COMPRESSION_CCITTFAX4);
    if (!fax && compression != COMPRESSION_NONE && compression != COMPRESSION_LZW &&
        compression != COMPRESSION_PACKBITS && compression != COMPRESSION_ADOBE_DEFLATE &&
        compression != COMPRESSION_DEFLATE) return false;
    if (!TIFFIsCODECConfigured(compression)) return false;

    tiled = TIFFIsTiled(tiff) != 0;
    if (tiled) {
        if (!TIFFGetField(tiff, TIFFTAG_TILEWIDTH, &blockWidth) || !TIFFGetField(tiff, TIFFTAG_TILELENGTH, &blockHeight))
            return false;
    } else {
        TIFFGetFieldDefaulted(tiff, TIFFTAG_ROWSPERSTRIP, &blockHeight);
        blockWidth = width;
        blockHeight = std::min(blockHeight, height);
    }
    if (!blockWidth || !blockHeight || blockWidth > maxDimension || blockHeight > maxDimension) return false;
    stride = bits < 8 ? (blockWidth * bits + 7) / 8 : blockWidth * pixelBytes;
    return static_cast<std::uint64_t>(stride) * blockHeight * planes <= static_cast<std::uint64_t>(blockByteLimit);
}

PixelBuffer BlockSource::read(ImageRegion region, unsigned outWidth, unsigned outHeight,
                              bool nativeColor, const auto& cancelled) const {
    if (!outWidth || !outHeight || region.x >= width || region.y >= height ||
        region.width > width - region.x || region.height > height - region.y ||
        outWidth > region.width || outHeight > region.height) return {};
    PixelBuffer result{outWidth, outHeight, {}};
    result.bgra.resize(static_cast<size_t>(outWidth) * outHeight * 4);
    const size_t planeBytes = static_cast<size_t>(stride) * blockHeight;
    const size_t channelOffset = planes == 1 ? sampleBytes : planeBytes;
    std::vector<unsigned char> block(planeBytes * planes);
    std::vector<unsigned> columnOffsets(std::min(region.width, blockWidth));
    std::vector<std::uint8_t> cmykInput, bgr;
    if (cmykManaged) {
        cmykInput.resize(columnOffsets.size() * 4 * sampleBytes);
        bgr.resize(columnOffsets.size() * 3);
    }
    auto* tiff = file.get();
    const auto readBand = [&](unsigned first, unsigned last, const auto& select, const auto& rowTarget) {
        const unsigned top = region.y + first, bottom = region.y + last;
        const unsigned right = region.x + region.width;
        for (unsigned blockY = top / blockHeight * blockHeight; blockY < bottom; blockY += blockHeight) {
            const unsigned rows = tiled ? blockHeight : std::min(blockHeight, height - blockY);
            const auto bytes = static_cast<tmsize_t>(stride * rows);
            for (unsigned blockX = region.x / blockWidth * blockWidth; blockX < right; blockX += blockWidth) {
                for (std::uint16_t plane = 0; plane < planes; ++plane) {
                    if (cancelled()) return false;
                    const auto index = tiled ? TIFFComputeTile(tiff, blockX, blockY, 0, plane) :
                                               TIFFComputeStrip(tiff, blockY, plane);
                    int invalid{};
                    const auto rawSize = TIFFGetStrileByteCountWithErr(tiff, index, &invalid);
                    if (invalid || !rawSize || rawSize > static_cast<std::uint64_t>(blockByteLimit)) return false;
                    auto* data = block.data() + plane * planeBytes;
                    const auto read = tiled ? TIFFReadEncodedTile(tiff, index, data, bytes) :
                                              TIFFReadEncodedStrip(tiff, index, data, bytes);
                    if (read != bytes) return false;
                }
                const unsigned left = std::max(region.x, blockX);
                const unsigned count = std::min(right, blockX + blockWidth) - left;
                const unsigned pixelStride = std::max(1u, pixelBytes);
                for (unsigned i = 0; i < count; ++i) columnOffsets[i] = (left - blockX + i) * pixelStride;
                select(left - region.x, count);
                for (unsigned y = std::max(top, blockY); y < std::min(bottom, blockY + rows); ++y) {
                    if (cancelled()) return false;
                    const auto* row = block.data() + (y - blockY) * stride;
                    rowTarget(y - region.y, left - region.x, count, row);
                }
            }
        }
        return true;
    };
    const auto convertRow = [&](const std::uint8_t* row, std::uint8_t* dest, unsigned count) {
#ifdef IPPVIEW_LCMS
        if (cmyk) {
            for (unsigned i = 0; i < count; ++i)
                for (unsigned c = 0; c < 4; ++c)
                    std::memcpy(cmykInput.data() + (i * 4 + c) * sampleBytes,
                        row + columnOffsets[i] + c * channelOffset, sampleBytes);
            cmsDoTransform(cmyk.get(), cmykInput.data(), bgr.data(), count);
            for (unsigned i = 0; i < count; ++i) {
                std::memcpy(dest + i * 4, bgr.data() + i * 3, 3);
                dest[i * 4 + 3] = 255;
            }
            return;
        }
#endif
        convert(columnOffsets.data(), columnOffsets.data() + count, row, dest, grayMask, channelOffset, colors);
    };
    if (floating) {
        std::shared_ptr<LinearPixels> linear;
        if (nativeColor) {
            linear = std::make_shared<LinearPixels>();
            linear->width = outWidth;
            linear->height = outHeight;
            linear->hdr = true;
            linear->rgba.resize(static_cast<size_t>(outWidth) * outHeight * 4);
        }
        std::vector<unsigned> xs(outWidth), ys(outHeight);
        for (unsigned x = 0; x < outWidth; ++x) xs[x] = sampleCenter(x, region.width, outWidth);
        for (unsigned y = 0; y < outHeight; ++y) ys[y] = sampleCenter(y, region.height, outHeight);
        unsigned firstX{}, lastX{};
        const auto ok = readBand(0, region.height, [&](unsigned x, unsigned count) {
            firstX = static_cast<unsigned>(std::lower_bound(xs.begin(), xs.end(), x) - xs.begin());
            lastX = static_cast<unsigned>(std::lower_bound(xs.begin() + firstX, xs.end(), x + count) - xs.begin());
        }, [&](unsigned y, unsigned x, unsigned, const std::uint8_t* row) {
            const auto it = std::lower_bound(ys.begin(), ys.end(), y);
            if (it == ys.end() || *it != y) return;
            const auto yOffset = static_cast<size_t>(it - ys.begin()) * outWidth;
            for (unsigned outX = firstX; outX < lastX; ++outX) {
                const auto* pixel = row + columnOffsets[xs[outX] - x];
                const auto sample = [&](unsigned c) {
                    const auto* p = pixel + c * channelOffset;
                    if (sampleBytes == 2) {
                        std::uint16_t value{};
                        std::memcpy(&value, p, sizeof(value));
                        return halfToFloat(value);
                    }
                    float value{};
                    std::memcpy(&value, p, sizeof(value));
                    return value;
                };
                float a = alpha ? sample(samples - 1) : 1.0f;
                a = std::isfinite(a) ? std::clamp(a, 0.0f, 1.0f) : 0.0f;
                const float r = sample(0);
                std::array rgb = samples - static_cast<unsigned>(alpha) == 1 ?
                    std::array{r, r, r} : std::array{r, sample(1), sample(2)};
                for (auto& value : rgb)
                    value = std::isfinite(value) && a > 0 ? value / (associatedAlpha ? a : 1.0f) : 0.0f;
                const size_t index = yOffset + outX;
                if (linear) {
                    constexpr float referenceWhite = 203.0f / 80;
                    storeLinear(*linear, index, {rgb[0] * referenceWhite, rgb[1] * referenceWhite, rgb[2] * referenceWhite}, a);
                }
                std::uint8_t sdr[3]{};
                SdrColorTransform::sceneLinear(rgb[0], rgb[1], rgb[2], sdr);
                auto* dest = result.bgra.data() + index * 4;
                for (unsigned c = 0; c < 3; ++c) dest[c] = static_cast<std::uint8_t>(std::lround(sdr[2 - c] * a));
                dest[3] = static_cast<std::uint8_t>(std::lround(255 * a));
            }
        });
        if (!ok) return {};
        result.linear = std::move(linear);
        return result;
    }
    if (region.width == outWidth && region.height == outHeight) {
        const bool ok = readBand(0, outHeight, [](unsigned, unsigned) {},
            [&](unsigned y, unsigned x, unsigned count, const std::uint8_t* row) {
                convertRow(row, result.bgra.data() + (static_cast<size_t>(y) * outWidth + x) * 4, count);
            });
        if (!ok) return {};
        return result;
    }
    std::vector<std::uint8_t> pixels(columnOffsets.size() * 4);
    const auto scale = [&](auto filter) {
        for (unsigned y = 0; y < outHeight; y = filter.outputBottom()) {
            filter.beginBand(y, outHeight);
            if (!readBand(filter.sourceTop(), filter.sourceBottom(),
                    [&](unsigned x, unsigned count) { filter.selectColumns(x, count); },
                    [&](unsigned row, unsigned, unsigned count, const std::uint8_t* raw) {
                        convertRow(raw, pixels.data(), count);
                        filter.template addRow<4>(row, pixels.data());
                    })) return false;
            filter.finishBand(result);
        }
        return true;
    };
    const bool ok = alpha ? scale(TiffAreaFilter<true>(region.width, region.height, outWidth, outHeight)) :
                            scale(TiffAreaFilter<>(region.width, region.height, outWidth, outHeight));
    if (!ok) return {};
    return result;
}

} // namespace

bool readTiffBlockPreview(const DecodeRequest& request, const std::atomic<std::uint64_t>& latest, Image& image) {
    const auto cancelled = [&] { return latest.load(std::memory_order_relaxed) != request.generation; };
    BlockSource source;
    if (!hasTiffSignature(request.path) || !source.open(request.path, request.page, request.embeddedIcc, cancelled)) return false;
    const unsigned w = source.width, h = source.height;
    const bool nativeColor = source.floating && request.advancedColor;
    const auto [outWidth, outHeight] = nativeColor ? linearPreviewSize(w, h, request.maxWidth, request.maxHeight) :
        previewSize(w, h, request.maxWidth, request.maxHeight);
    auto preview = source.read({0, 0, w, h}, outWidth, outHeight, nativeColor, cancelled);
    if (preview.bgra.empty()) return false;
    image.width = w;
    image.height = h;
    image.pages = source.pages;
    image.alpha = source.alpha;
    image.toneMapped = source.floating;
    image.hasEmbeddedIcc = source.hasProfile;
    image.colorManaged = source.srgbProfile || source.cmykManaged || source.floating;
    image.regionDecoder = RegionDecoder::TiffBlocks;
    image.backend = TIFFIsBigTIFF(source.file.get()) ? L"libtiff (BigTIFF)" : L"libtiff";
    image.preview = std::move(preview);
    return true;
}

PixelBuffer readTiffBlockRegion(const RegionRequest& request, const std::atomic<std::uint64_t>& latest) {
    const auto cancelled = [&] { return latest.load(std::memory_order_relaxed) != request.generation; };
    BlockSource source;
    if (!source.open(request.path, request.page, request.embeddedIcc, cancelled) ||
        source.width != request.width || source.height != request.height)
        return {};
    return source.read(request.region, request.outputWidth, request.outputHeight, request.advancedColor, cancelled);
}

} // namespace ippview
