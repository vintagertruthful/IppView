#include "linear_color.h"

#include <DirectXPackedVector.h>
#include <cmath>

namespace ippview {

std::uint16_t floatToHalf(float value) { return DirectX::PackedVector::XMConvertFloatToHalf(value); }
float halfToFloat(std::uint16_t value) { return DirectX::PackedVector::XMConvertHalfToFloat(value); }

void storeLinear(LinearPixels& pixels, size_t index, std::array<float, 3> rgb, float alpha) {
    alpha = std::isfinite(alpha) ? std::clamp(alpha, 0.0f, 1.0f) : 0;
    auto* output = pixels.rgba.data() + index * 4;
    if (!alpha) {
        // Negative wide-gamut channels would otherwise retain a signed zero through premultiplication.
        std::fill_n(output, 4, std::uint16_t{});
        return;
    }
    for (size_t i = 0; i < 3; ++i) {
        rgb[i] = std::isfinite(rgb[i]) ? std::clamp(rgb[i], -256.0f, 1024.0f) : 0;
        output[i] = floatToHalf(rgb[i] * alpha);
    }
    output[3] = floatToHalf(alpha);
    if (pixels.hdr) {
        const float luminance = (0.2126f * rgb[0] + 0.7152f * rgb[1] + 0.0722f * rgb[2]) * 80;
        pixels.peakNits = std::max(pixels.peakNits, luminance);
    }
}

std::pair<unsigned, unsigned> linearPreviewSize(unsigned w, unsigned h, unsigned maxWidth, unsigned maxHeight) {
    const auto [pw, ph] = previewSize(w, h, maxWidth, maxHeight);
    constexpr double pixelBudget = 3'000'000;
    if (static_cast<std::uint64_t>(pw) * ph <= pixelBudget) return {pw, ph};
    const auto factor = std::sqrt(pixelBudget / (static_cast<double>(pw) * ph));
    return {std::max(1u, static_cast<unsigned>(pw * factor)), std::max(1u, static_cast<unsigned>(ph * factor))};
}

unsigned sampleCenter(unsigned index, unsigned source, unsigned dest) {
    return static_cast<unsigned>((static_cast<std::uint64_t>(index) * source + source / 2) / dest);
}

std::array<unsigned, 2> orientedSourcePixel(unsigned x, unsigned y, unsigned w, unsigned h, unsigned orientation) {
    switch (orientation) {
    case 2: return {w - 1 - x, y};
    case 3: return {w - 1 - x, h - 1 - y};
    case 4: return {x, h - 1 - y};
    case 5: return {y, x};
    case 6: return {y, h - 1 - x};
    case 7: return {w - 1 - y, h - 1 - x};
    case 8: return {w - 1 - y, x};
    default: return {x, y};
    }
}

std::shared_ptr<const LinearPixels> orientLinear(std::shared_ptr<const LinearPixels> pixels, unsigned orientation) {
    if (!pixels || orientation == 1) return pixels;
    try {
        auto out = std::make_shared<LinearPixels>();
        out->width = orientation >= 5 ? pixels->height : pixels->width;
        out->height = orientation >= 5 ? pixels->width : pixels->height;
        out->hdr = pixels->hdr;
        out->displayAdaptive = pixels->displayAdaptive;
        out->hdrTransfer = pixels->hdrTransfer;
        out->peakNits = pixels->peakNits;
        out->rgba.resize(pixels->rgba.size());
        for (unsigned y = 0; y < out->height; ++y) {
            for (unsigned x = 0; x < out->width; ++x) {
                const auto [sx, sy] = orientedSourcePixel(x, y, pixels->width, pixels->height, orientation);
                std::copy_n(pixels->rgba.data() + (static_cast<size_t>(sy) * pixels->width + sx) * 4, 4,
                            out->rgba.data() + (static_cast<size_t>(y) * out->width + x) * 4);
            }
        }
        return out;
    } catch (const std::bad_alloc&) {
        return {};
    }
}

} // namespace ippview
