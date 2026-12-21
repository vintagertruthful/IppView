#include "sdr_color.h"

#include <algorithm>
#include <cmath>

namespace ippview {

float srgbToLinear(float value) {
    return value <= 0.04045f ? value / 12.92f : std::pow((value + 0.055f) / 1.055f, 2.4f);
}

namespace {

using Rgb = std::array<float, 3>;

float inverseTransfer(float code, unsigned transfer) {
    switch (transfer) {
    case 8: return code;
    case 13: return srgbToLinear(code);
    case 16: {
        constexpr float m1 = 2610.0f / 16384, m2 = 2523.0f / 32;
        constexpr float c1 = 3424.0f / 4096, c2 = 2413.0f / 128, c3 = 2392.0f / 128;
        const float p = std::pow(code, 1 / m2);
        return (10000.0f / 203.0f) * std::pow(std::max(0.0f, p - c1) / (c2 - c3 * p), 1 / m1);
    }
    case 18:
        return code <= 0.5f ? code * code / 3 : (std::exp((code - 0.55991073f) / 0.17883277f) + 0.28466892f) / 12;
    default: return code < 0.081f ? code / 4.5f : std::pow((code + 0.099f) / 1.099f, 1 / 0.45f);
    }
}

struct SrgbEncoder {
    static constexpr unsigned steps = 16384;
    std::array<std::uint8_t, steps + 1> bins{};
    std::array<float, 256> next{};

    SrgbEncoder() {
        for (unsigned i = 0; i < 255; ++i) next[i] = inverseTransfer((static_cast<float>(i) + 0.5f) / 255, 13);
        next.back() = 2;
        unsigned bin = 0;
        for (unsigned i = 0; i <= steps; ++i) {
            const float value = static_cast<float>(i) / steps;
            while (value >= next[bin]) ++bin;
            bins[i] = static_cast<std::uint8_t>(bin);
        }
    }

    std::uint8_t encode(float channel) const {
        channel = std::clamp(channel, 0.0f, 1.0f);
        const auto code = bins[static_cast<unsigned>(channel * steps)];
        return static_cast<std::uint8_t>(code + (channel >= next[code]));
    }
};

const SrgbEncoder& srgbEncoder() {
    static const SrgbEncoder encoder;
    return encoder;
}

void writeSrgb(Rgb rgb, bool hdr, std::uint8_t* output) {
    if (hdr) {
        const float luminance = rgb[0] * 0.2126f + rgb[1] * 0.7152f + rgb[2] * 0.0722f;
        if (luminance <= 0) { output[0] = output[1] = output[2] = 0; return; }
        // Smooth shoulder above the SDR midtones. Compress chroma toward the
        // mapped luminance only when needed to fit the display gamut.
        constexpr float knee = 0.75f;
        float mapped = luminance;
        if (luminance > knee) {
            const float above = luminance - knee;
            mapped = knee + (1 - knee) * above / (above + 1 - knee);
        }
        const float exposure = mapped / luminance;
        for (auto& channel : rgb) channel *= exposure;
        const auto [low, high] = std::minmax_element(rgb.begin(), rgb.end());
        float saturation = 1;
        if (*low < 0) saturation = mapped / (mapped - *low);
        if (*high > 1) saturation = std::min(saturation, (1 - mapped) / (*high - mapped));
        for (auto& channel : rgb) channel = mapped + (channel - mapped) * saturation;
    }
    const auto& encoder = srgbEncoder();
    for (size_t i = 0; i < rgb.size(); ++i) output[i] = encoder.encode(rgb[i]);
}

} // namespace

bool SdrColorTransform::configure(unsigned primaries, unsigned transfer) {
    if (primaries != 1 && primaries != 9 && primaries != 12) return false;
    if (transfer != 1 && transfer != 6 && transfer != 8 && transfer != 13 && transfer != 14 && transfer != 15 &&
        transfer != 16 && transfer != 18) return false;
    primaries_ = primaries;
    transfer_ = transfer;
    for (size_t i = 0; i < linear_.size(); ++i) linear_[i] = inverseTransfer(static_cast<float>(i) / 4096, transfer);
    for (unsigned i = 0; i < linear8_.size(); ++i) linear8_[i] = decode(i, 255);
    return true;
}

float SdrColorTransform::decode(unsigned value, unsigned maxCode) const {
    const unsigned index = value * 4096 / maxCode;
    if (index >= 4096) return linear_.back();
    const unsigned remainder = value * 4096 % maxCode;
    return std::lerp(linear_[index], linear_[index + 1], static_cast<float>(remainder) / maxCode);
}

std::array<float, 3> SdrColorTransform::linearPixel(unsigned r, unsigned g, unsigned b, unsigned maxCode) const {
    const auto sample = [&](unsigned code) { return maxCode == 255 ? linear8_[code] : decode(code, maxCode); };
    float red = sample(r), green = sample(g), blue = sample(b);
    if (transfer_ == 18) {
        const float y = primaries_ == 9 ? 0.2627f * red + 0.6780f * green + 0.0593f * blue :
                        primaries_ == 12 ? 0.228975f * red + 0.691739f * green + 0.079287f * blue :
                        0.2126f * red + 0.7152f * green + 0.0722f * blue;
        const float gain = (1000.0f / 203.0f) * std::pow(y, 0.2f);
        red *= gain;
        green *= gain;
        blue *= gain;
    }
    return linearPrimariesToSrgb({red, green, blue}, primaries_);
}

std::array<float, 3> linearPrimariesToSrgb(std::array<float, 3> rgb, unsigned primaries) {
    const auto [red, green, blue] = rgb;
    if (primaries == 12) {
        return {1.224940f * red - 0.224940f * green,
                  -0.042057f * red + 1.042057f * green,
                  -0.019638f * red - 0.078636f * green + 1.098274f * blue};
    }
    if (primaries == 9) {
        return {1.660491f * red - 0.587641f * green - 0.072850f * blue,
                  -0.124550f * red + 1.132900f * green - 0.008349f * blue,
                  -0.018151f * red - 0.100579f * green + 1.118730f * blue};
    }
    return rgb;
}

void SdrColorTransform::pixel(unsigned r, unsigned g, unsigned b, unsigned maxCode, std::uint8_t* rgb) const {
    writeSrgb(linearPixel(r, g, b, maxCode), hdr(), rgb);
}

void SdrColorTransform::pngRow(std::uint8_t* rgba, unsigned count, unsigned bits) const {
    if (bits == 8 && primaries_ == 12 && transfer_ == 13) {
        const auto& encoder = srgbEncoder();
        for (unsigned x = 0; x < count; ++x, rgba += 4) {
            if (!rgba[3]) continue;
            const auto rgb = linearPrimariesToSrgb({linear8_[rgba[0]], linear8_[rgba[1]], linear8_[rgba[2]]}, 12);
            for (size_t channel = 0; channel < rgb.size(); ++channel) rgba[channel] = encoder.encode(rgb[channel]);
        }
        return;
    }
    for (unsigned x = 0; x < count; ++x) {
        auto* dest = rgba + static_cast<size_t>(x) * 4;
        if (bits == 8) {
            if (dest[3]) pixel(dest[0], dest[1], dest[2], 255, dest);
        } else {
            const auto* input = rgba + static_cast<size_t>(x) * 8;
            const auto word = [input](size_t i) { return unsigned(input[i]) * 256 + input[i + 1]; };
            const unsigned alpha = word(6);
            if (alpha >= 129) pixel(word(0), word(2), word(4), 65535, dest);
            dest[3] = static_cast<std::uint8_t>((alpha + 128) / 257);
        }
    }
}

void SdrColorTransform::sceneLinear(float r, float g, float b, std::uint8_t* rgb) {
    const auto finite = [](float v) { return std::isfinite(v) ? std::clamp(v, -1000.0f, 1000.0f) : 0.0f; };
    writeSrgb({finite(r), finite(g), finite(b)}, true, rgb);
}

} // namespace ippview
