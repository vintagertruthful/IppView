#include "icc_linear.h"
#include "extended_image.h"
#include "linear_color.h"
#include "wic_color.h"
#include <cmath>
#include <cstring>

#ifdef IPPVIEW_LCMS
#include <lcms2.h>
#endif

namespace ippview {
#ifdef IPPVIEW_LCMS
namespace {
using Microsoft::WRL::ComPtr;
using Profile = std::unique_ptr<void, decltype(&cmsCloseProfile)>;
using Transform = std::unique_ptr<void, decltype(&cmsDeleteTransform)>;

Profile linearSrgbProfile() {
    const cmsCIExyY white{0.3127, 0.3290, 1};
    const cmsCIExyYTRIPLE primaries{{0.64, 0.33, 1}, {0.30, 0.60, 1}, {0.15, 0.06, 1}};
    const std::unique_ptr<cmsToneCurve, decltype(&cmsFreeToneCurve)> curve(cmsBuildGamma(nullptr, 1.0), cmsFreeToneCurve);
    cmsToneCurve* curves[]{curve.get(), curve.get(), curve.get()};
    return Profile(curve ? cmsCreateRGBProfile(&white, &primaries, curves) : nullptr, cmsCloseProfile);
}

bool ordinarySrgb(cmsHPROFILE profile, cmsHPROFILE linear) {
    if (!cmsIsMatrixShaper(profile)) return false;
    constexpr cmsTagSignature primaries[]{cmsSigRedColorantTag, cmsSigGreenColorantTag, cmsSigBlueColorantTag};
    for (const auto tag : primaries) {
        const auto* a = static_cast<const cmsCIEXYZ*>(cmsReadTag(profile, tag));
        const auto* b = static_cast<const cmsCIEXYZ*>(cmsReadTag(linear, tag));
        if (!a || !b || std::abs(a->X - b->X) > 0.001 || std::abs(a->Y - b->Y) > 0.001 ||
            std::abs(a->Z - b->Z) > 0.001) return false;
    }
    constexpr cmsTagSignature curves[]{cmsSigRedTRCTag, cmsSigGreenTRCTag, cmsSigBlueTRCTag};
    for (const auto tag : curves) {
        const auto* curve = static_cast<const cmsToneCurve*>(cmsReadTag(profile, tag));
        if (!curve) return false;
        for (const float value : {0.04f, 0.13f, 0.33f, 0.61f, 0.87f})
            if (std::abs(cmsEvalToneCurveFloat(curve, value) - srgbToLinear(value)) > 0.001f) return false;
    }
    return true;
}

Transform makeTransform(std::span<const std::uint8_t> bytes) {
    auto input = Profile(cmsOpenProfileFromMem(bytes.data(), static_cast<cmsUInt32Number>(bytes.size())), cmsCloseProfile);
    auto target = linearSrgbProfile();
    if (!input || !target || cmsGetColorSpace(input.get()) != cmsSigRgbData || ordinarySrgb(input.get(), target.get()))
        return Transform(nullptr, cmsDeleteTransform);
    return Transform(cmsCreateTransform(input.get(), TYPE_RGBA_16, target.get(), TYPE_RGBA_FLT,
                                       INTENT_RELATIVE_COLORIMETRIC, cmsFLAGS_NOOPTIMIZE | cmsFLAGS_COPY_ALPHA),
                     cmsDeleteTransform);
}

template<class ReadRow>
std::shared_ptr<const LinearPixels> convertRows(cmsHTRANSFORM transform, unsigned w, unsigned h, ReadRow read) {
    auto output = std::make_shared<LinearPixels>();
    output->width = w;
    output->height = h;
    output->rgba.resize(static_cast<size_t>(w) * h * 4);
    std::vector<std::uint16_t> words(static_cast<size_t>(w) * 4);
    std::vector<float> values(static_cast<size_t>(w) * 4);
    for (unsigned y = 0; y < h; ++y) {
        if (!read(y, words.data())) return {};
        cmsDoTransform(transform, words.data(), values.data(), w);
        for (unsigned x = 0; x < w; ++x) {
            const auto* p = values.data() + x * 4;
            storeLinear(*output, static_cast<size_t>(y) * w + x, {p[0], p[1], p[2]}, p[3]);
        }
    }
    return output;
}
} // namespace
#endif

std::shared_ptr<const LinearPixels> readLinearProfile(IWICImagingFactory* factory, IWICBitmapSource* source,
                                                      IWICColorContext* context, unsigned orientation,
                                                      const DecodeRequest& request, bool exactSize) {
#ifdef IPPVIEW_LCMS
    if (!request.advancedColor || !request.embeddedIcc || request.jpegQuickOnly || !context) return {};
    try {
        UINT size{};
        if (FAILED(context->GetProfileBytes(0, nullptr, &size)) || size < 128 || size > 4 * 1024 * 1024) return {};
        std::vector<std::uint8_t> icc(size);
        if (FAILED(context->GetProfileBytes(size, icc.data(), &size))) return {};
        const auto transform = makeTransform(icc);
        if (!transform) return {};
        ComPtr<IWICBitmapSource> oriented(source);
        if (!applyOrientation(factory, oriented, orientation)) return {};
        UINT sourceWidth{}, sourceHeight{};
        if (FAILED(oriented->GetSize(&sourceWidth, &sourceHeight))) return {};
        if (static_cast<std::uint64_t>(sourceWidth) * sourceHeight > 36'000'000u)
            return {};
        const auto [w, h] = exactSize ? std::pair{request.maxWidth, request.maxHeight} :
            linearPreviewSize(sourceWidth, sourceHeight, request.maxWidth, request.maxHeight);
        if (!w || !h || w > sourceWidth || h > sourceHeight ||
            (exactSize && static_cast<std::uint64_t>(w) * h > nativeRegionByteLimit / 4)) return {};
        ComPtr<IWICFormatConverter> converter;
        if (FAILED(factory->CreateFormatConverter(&converter)) ||
            FAILED(converter->Initialize(oriented.Get(), GUID_WICPixelFormat64bppRGBA, WICBitmapDitherTypeNone,
                                         nullptr, 0, WICBitmapPaletteTypeCustom))) return {};
        oriented = converter;
        if (w != sourceWidth || h != sourceHeight) {
            ComPtr<IWICBitmapScaler> scaler;
            if (FAILED(factory->CreateBitmapScaler(&scaler)) ||
                FAILED(scaler->Initialize(oriented.Get(), w, h, WICBitmapInterpolationModeFant))) return {};
            oriented = scaler;
        }
        WICPixelFormatGUID format{};
        if (FAILED(oriented->GetPixelFormat(&format)) || format != GUID_WICPixelFormat64bppRGBA) return {};
        return convertRows(transform.get(), w, h, [&](unsigned y, std::uint16_t* words) {
            const WICRect row{0, static_cast<INT>(y), static_cast<INT>(w), 1};
            return SUCCEEDED(oriented->CopyPixels(&row, w * 8, w * 8, reinterpret_cast<BYTE*>(words)));
        });
    } catch (const std::bad_alloc&) {
        return {};
    }
#else
    (void)factory;
    (void)source;
    (void)context;
    (void)orientation;
    (void)request;
    (void)exactSize;
    return {};
#endif
}

std::shared_ptr<const LinearPixels> readLinearProfile(const ExternalPixels& source, const DecodeRequest& request) {
#ifdef IPPVIEW_LCMS
    if (!request.advancedColor || !request.embeddedIcc || source.icc.size() < 128 || source.icc.size() > 4 * 1024 * 1024)
        return {};
    const bool words = source.format == GUID_WICPixelFormat64bppRGBA;
    const bool bgra = source.format == GUID_WICPixelFormat32bppBGRA;
    const bool rgb = source.format == GUID_WICPixelFormat24bppRGB;
    const bool premultiplied = source.format == GUID_WICPixelFormat32bppPRGBA;
    if (!(words || bgra || rgb || premultiplied || source.format == GUID_WICPixelFormat32bppRGBA)) return {};
    try {
        const auto transform = makeTransform(source.icc);
        if (!transform) return {};
        const bool transpose = source.orientation >= 5;
        const unsigned displayW = transpose ? source.height : source.width;
        const unsigned displayH = transpose ? source.width : source.height;
        const auto [w, h] = linearPreviewSize(displayW, displayH, request.maxWidth, request.maxHeight);
        const unsigned step = words ? 8 : rgb ? 3 : 4;
        if (!w || !h || static_cast<std::uint64_t>(source.width) * step > source.stride) return {};
        return convertRows(transform.get(), w, h, [&](unsigned y, std::uint16_t* input) {
            const unsigned dy = sampleCenter(y, displayH, h);
            for (unsigned x = 0; x < w; ++x) {
                const auto [sx, sy] = orientedSourcePixel(sampleCenter(x, displayW, w), dy,
                                                          source.width, source.height, source.orientation);
                const auto* p = source.data + static_cast<size_t>(sy) * source.stride + static_cast<size_t>(sx) * step;
                auto* q = input + x * 4;
                if (words) {
                    std::memcpy(q, p, 8);
                } else {
                    const unsigned alpha = rgb ? 255 : p[3];
                    q[3] = static_cast<std::uint16_t>(alpha * 257);
                    for (unsigned c = 0; c < 3; ++c) {
                        const unsigned v = p[bgra ? 2 - c : c];
                        q[c] = static_cast<std::uint16_t>(premultiplied && alpha
                            ? std::min(65535u, (v * 65535 + alpha / 2) / alpha) : v * 257);
                    }
                }
            }
            return true;
        });
    } catch (const std::bad_alloc&) {
        return {};
    }
#else
    (void)source;
    (void)request;
    return {};
#endif
}
} // namespace ippview
