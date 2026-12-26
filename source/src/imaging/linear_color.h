#pragma once

#include "image.h"
#include "sdr_color.h"

#include <array>

namespace ippview {

struct LinearPixels {
    unsigned width{}, height{};
    bool hdr{};
    bool displayAdaptive{};
    // Only verified CICP PQ/HLG inputs carry a code. HDR samples are premultiplied scRGB, 1 = 80 nits.
    unsigned hdrTransfer{};
    float peakNits{80};
    std::vector<std::uint16_t> rgba;
};

std::uint16_t floatToHalf(float value);
float halfToFloat(std::uint16_t value);
void storeLinear(LinearPixels& pixels, size_t index, std::array<float, 3> rgb, float alpha);
std::pair<unsigned, unsigned> linearPreviewSize(unsigned w, unsigned h, unsigned maxWidth, unsigned maxHeight);
std::array<unsigned, 2> orientedSourcePixel(unsigned x, unsigned y, unsigned width, unsigned height, unsigned orientation);
inline unsigned sampleCenter(unsigned index, unsigned source, unsigned dest) {
    return static_cast<unsigned>((static_cast<std::uint64_t>(index) * source + source / 2) / dest);
}
std::shared_ptr<const LinearPixels> orientLinear(std::shared_ptr<const LinearPixels> pixels, unsigned orientation);

// Region requests already have a bounded output grid. Keep the linear plane
// aligned with the SDR pixels instead of applying the whole-image budget again.
inline std::pair<unsigned, unsigned> linearRasterSize(unsigned w, unsigned h, const DecodeRequest& request) {
    if (!request.exactPreviewSize) return linearPreviewSize(w, h, request.maxWidth, request.maxHeight);
    if (request.maxWidth > w || request.maxHeight > h ||
        static_cast<std::uint64_t>(request.maxWidth) * request.maxHeight > nativeRegionByteLimit / 4) return {};
    return {request.maxWidth, request.maxHeight};
}

template<class Sample>
std::shared_ptr<const LinearPixels> makeLinearPreview(unsigned width, unsigned height, unsigned orientation,
                                                      const DecodeRequest& request, bool hdr, Sample sample,
                                                      bool displayAdaptive = false, unsigned hdrTransfer = 0) {
    if (!request.advancedColor) return {};
    try {
        const bool transposed = orientation >= 5;
        const unsigned displayW = transposed ? height : width, displayH = transposed ? width : height;
        const auto [w, h] = linearRasterSize(displayW, displayH, request);
        if (!w || !h) return {};
        auto out = std::make_shared<LinearPixels>();
        out->width = w;
        out->height = h;
        out->hdr = hdr;
        out->displayAdaptive = displayAdaptive;
        out->hdrTransfer = hdrTransfer;
        out->rgba.resize(static_cast<size_t>(w) * h * 4);
        for (unsigned y = 0; y < h; ++y) {
            const unsigned sy = sampleCenter(y, displayH, h);
            for (unsigned x = 0; x < w; ++x) {
                const auto [sx, srcY] = orientedSourcePixel(sampleCenter(x, displayW, w), sy, width, height, orientation);
                const auto rgba = sample(sx, srcY);
                storeLinear(*out, static_cast<size_t>(y) * w + x, {rgba[0], rgba[1], rgba[2]}, rgba[3]);
            }
        }
        return out;
    } catch (const std::bad_alloc&) {
        return {};
    }
}

inline std::array<float, 4> nativeCicp(const SdrColorTransform& transform, unsigned r, unsigned g, unsigned b,
                                      unsigned alpha, unsigned maxCode) {
    const auto rgb = transform.linearPixel(r, g, b, maxCode);
    const float factor = transform.hdr() ? 203.0f / 80 : 1;
    return {rgb[0] * factor, rgb[1] * factor, rgb[2] * factor, static_cast<float>(alpha) / maxCode};
}

} // namespace ippview
